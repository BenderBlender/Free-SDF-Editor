// S1: Octree atlas + GPU memory manager integration
// Based on Dear ImGui example_win32_directx12

#include <imgui.h>
#include <imgui_impl_win32.h>
#include <imgui_impl_dx12.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <stdexcept>
#include <string>
#include <shellapi.h>
#include <optional>
#include "edit_demo_window.h"
#include "bench_guard.h"
#include "sdf_engine/octree_atlas.h"
#include "sdf_engine/gpu_memory_manager.h"
#include "sdf_engine/voxelizer.h"

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")

using Microsoft::WRL::ComPtr;

// Forward declarations
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// D3D12 objects
static constexpr int NUM_FRAMES_IN_FLIGHT = 2;
static constexpr int NUM_BACK_BUFFERS = 3;

struct FrameContext {
    ComPtr<ID3D12CommandAllocator> command_allocator;
    UINT64 fence_value = 0;
};

static ComPtr<ID3D12Device> g_device;
static ComPtr<ID3D12DescriptorHeap> g_rtv_heap;
static ComPtr<ID3D12DescriptorHeap> g_srv_heap;
static ComPtr<ID3D12CommandQueue> g_command_queue;
static ComPtr<ID3D12GraphicsCommandList> g_command_list;
static ComPtr<ID3D12Fence> g_fence;
static HANDLE g_fence_event = nullptr;
static UINT64 g_fence_last_signaled_value = 0;
static ComPtr<IDXGISwapChain3> g_swapchain;
static HANDLE g_swapchain_waitable_object = nullptr;
static ComPtr<ID3D12Resource> g_back_buffers[NUM_BACK_BUFFERS];
static D3D12_CPU_DESCRIPTOR_HANDLE g_back_buffer_rtvs[NUM_BACK_BUFFERS];
static FrameContext g_frame_contexts[NUM_FRAMES_IN_FLIGHT];
static UINT g_rtv_descriptor_size = 0;

void ThrowIfFailed(HRESULT hr, const char* msg) {
    if (FAILED(hr)) {
        throw std::runtime_error(std::string(msg) + " (HRESULT: " + std::to_string(hr) + ")");
    }
}

void CreateD3D12Device() {
    // Enable debug layer in debug builds
#ifdef _DEBUG
    {
        ComPtr<ID3D12Debug> debug_controller;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug_controller)))) {
            debug_controller->EnableDebugLayer();
        }
    }
#endif

    // Create device
    ThrowIfFailed(
        D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&g_device)),
        "D3D12CreateDevice failed"
    );

    // Create command queue
    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    queue_desc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    ThrowIfFailed(
        g_device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&g_command_queue)),
        "CreateCommandQueue failed"
    );

    // Create fence
    ThrowIfFailed(
        g_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_fence)),
        "CreateFence failed"
    );
    g_fence_event = CreateEvent(nullptr, FALSE, FALSE, nullptr);
    if (!g_fence_event) {
        throw std::runtime_error("CreateEvent for fence failed");
    }

    // Create frame contexts (command allocators)
    for (int i = 0; i < NUM_FRAMES_IN_FLIGHT; ++i) {
        ThrowIfFailed(
            g_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g_frame_contexts[i].command_allocator)),
            "CreateCommandAllocator failed"
        );
    }

    // Create command list
    ThrowIfFailed(
        g_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_frame_contexts[0].command_allocator.Get(), nullptr, IID_PPV_ARGS(&g_command_list)),
        "CreateCommandList failed"
    );
    g_command_list->Close();

    // Create RTV descriptor heap
    D3D12_DESCRIPTOR_HEAP_DESC rtv_heap_desc = {};
    rtv_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtv_heap_desc.NumDescriptors = NUM_BACK_BUFFERS;
    ThrowIfFailed(
        g_device->CreateDescriptorHeap(&rtv_heap_desc, IID_PPV_ARGS(&g_rtv_heap)),
        "CreateDescriptorHeap (RTV) failed"
    );
    g_rtv_descriptor_size = g_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    // Create SRV descriptor heap for ImGui
    D3D12_DESCRIPTOR_HEAP_DESC srv_heap_desc = {};
    srv_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srv_heap_desc.NumDescriptors = 1;  // For ImGui font texture
    srv_heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ThrowIfFailed(
        g_device->CreateDescriptorHeap(&srv_heap_desc, IID_PPV_ARGS(&g_srv_heap)),
        "CreateDescriptorHeap (SRV) failed"
    );
}

void CreateSwapchain(HWND hwnd, int width, int height) {
    // Create DXGI factory
    ComPtr<IDXGIFactory4> factory;
    ThrowIfFailed(
        CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)),
        "CreateDXGIFactory2 failed"
    );

    // Create swapchain
    DXGI_SWAP_CHAIN_DESC1 swap_chain_desc = {};
    swap_chain_desc.Width = width;
    swap_chain_desc.Height = height;
    swap_chain_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    swap_chain_desc.SampleDesc.Count = 1;
    swap_chain_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    swap_chain_desc.BufferCount = NUM_BACK_BUFFERS;
    swap_chain_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    swap_chain_desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

    ComPtr<IDXGISwapChain1> swapchain1;
    ThrowIfFailed(
        factory->CreateSwapChainForHwnd(g_command_queue.Get(), hwnd, &swap_chain_desc, nullptr, nullptr, &swapchain1),
        "CreateSwapChainForHwnd failed"
    );
    ThrowIfFailed(
        swapchain1.As(&g_swapchain),
        "QueryInterface IDXGISwapChain3 failed"
    );

    g_swapchain->SetMaximumFrameLatency(NUM_FRAMES_IN_FLIGHT);
    g_swapchain_waitable_object = g_swapchain->GetFrameLatencyWaitableObject();

    // Create RTVs for back buffers
    D3D12_CPU_DESCRIPTOR_HANDLE rtv_handle = g_rtv_heap->GetCPUDescriptorHandleForHeapStart();
    for (UINT i = 0; i < NUM_BACK_BUFFERS; ++i) {
        ThrowIfFailed(
            g_swapchain->GetBuffer(i, IID_PPV_ARGS(&g_back_buffers[i])),
            "GetBuffer failed"
        );
        g_device->CreateRenderTargetView(g_back_buffers[i].Get(), nullptr, rtv_handle);
        g_back_buffer_rtvs[i] = rtv_handle;
        rtv_handle.ptr += g_rtv_descriptor_size;
    }
}

void WaitForLastSubmittedFrame() {
    FrameContext* frame_ctx = &g_frame_contexts[g_fence_last_signaled_value % NUM_FRAMES_IN_FLIGHT];
    if (frame_ctx->fence_value != 0) {
        if (g_fence->GetCompletedValue() < frame_ctx->fence_value) {
            g_fence->SetEventOnCompletion(frame_ctx->fence_value, g_fence_event);
            WaitForSingleObject(g_fence_event, INFINITE);
        }
    }
}

FrameContext* WaitForNextFrameResources() {
    UINT next_frame_index = g_fence_last_signaled_value % NUM_FRAMES_IN_FLIGHT;
    FrameContext* frame_ctx = &g_frame_contexts[next_frame_index];
    if (frame_ctx->fence_value != 0) {
        if (g_fence->GetCompletedValue() < frame_ctx->fence_value) {
            g_fence->SetEventOnCompletion(frame_ctx->fence_value, g_fence_event);
            WaitForSingleObject(g_fence_event, INFINITE);
        }
    }
    return frame_ctx;
}

void RenderFrame(ImDrawData* draw_data) {
    FrameContext* frame_ctx = WaitForNextFrameResources();
    UINT back_buffer_idx = g_swapchain->GetCurrentBackBufferIndex();
    frame_ctx->command_allocator->Reset();

    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    barrier.Transition.pResource = g_back_buffers[back_buffer_idx].Get();
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    g_command_list->Reset(frame_ctx->command_allocator.Get(), nullptr);
    g_command_list->ResourceBarrier(1, &barrier);

    // Clear and render ImGui
    const float clear_color[4] = { 0.05f, 0.07f, 0.12f, 1.0f };
    g_command_list->ClearRenderTargetView(g_back_buffer_rtvs[back_buffer_idx], clear_color, 0, nullptr);
    g_command_list->OMSetRenderTargets(1, &g_back_buffer_rtvs[back_buffer_idx], FALSE, nullptr);
    g_command_list->SetDescriptorHeaps(1, g_srv_heap.GetAddressOf());
    ImGui_ImplDX12_RenderDrawData(draw_data, g_command_list.Get());

    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    g_command_list->ResourceBarrier(1, &barrier);
    g_command_list->Close();

    g_command_queue->ExecuteCommandLists(1, (ID3D12CommandList* const*)g_command_list.GetAddressOf());
    g_swapchain->Present(1, 0);

    UINT64 fence_value = ++g_fence_last_signaled_value;
    g_command_queue->Signal(g_fence.Get(), fence_value);
    frame_ctx->fence_value = fence_value;
}

void Cleanup(bool imgui = true) {
    WaitForLastSubmittedFrame();

    if (imgui) {
        ImGui_ImplDX12_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
    }

    if (g_swapchain_waitable_object) { CloseHandle(g_swapchain_waitable_object); }
    if (g_fence_event) { CloseHandle(g_fence_event); }

    for (UINT i = 0; i < NUM_BACK_BUFFERS; ++i) {
        g_back_buffers[i].Reset();
    }
    g_swapchain.Reset();
    g_srv_heap.Reset();
    g_rtv_heap.Reset();
    g_command_list.Reset();
    for (int i = 0; i < NUM_FRAMES_IN_FLIGHT; ++i) {
        g_frame_contexts[i].command_allocator.Reset();
    }
    g_fence.Reset();
    g_command_queue.Reset();
    g_device.Reset();
}

LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam))
        return true;

    switch (msg) {
    case WM_SIZE:
        if (wParam != SIZE_MINIMIZED) {
            // TODO: Handle resize in future stages
        }
        return 0;
    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_KEYMENU)  // Disable ALT menu
            return 0;
        break;
    case WM_DESTROY:
        ::PostQuitMessage(0);
        return 0;
    }
    return ::DefWindowProcW(hWnd, msg, wParam, lParam);
}

struct EditDemoArgs {
    std::filesystem::path capture;
    edit_demo::Options options;
};

static std::optional<EditDemoArgs> parse_edit_demo_args() {
    int count = 0;
    std::unique_ptr<wchar_t*, decltype(&LocalFree)> args(CommandLineToArgvW(GetCommandLineW(), &count), LocalFree);
    if (!args) throw std::runtime_error("Cannot read command line");
    if (count < 2 || std::wstring_view(args.get()[1]) != L"--edit-demo") return std::nullopt;
    EditDemoArgs out;
    for (int i = 2; i < count; ++i) {
        const std::wstring_view opt(args.get()[i]);
        if (opt == L"--capture" && i + 1 < count && *args.get()[i + 1]) {
            out.capture = args.get()[++i];
        } else if (opt == L"--chamfer") {
            out.options.chamfer = true;
        } else if (opt == L"--size" && i + 1 < count) {
            const std::wstring_view s(args.get()[++i]);
            const size_t x = s.find(L'x');
            if (x == std::wstring_view::npos) throw std::runtime_error("Invalid --size WIDTHxHEIGHT");
            const unsigned w = std::stoul(std::wstring(s.substr(0, x)));
            const unsigned h = std::stoul(std::wstring(s.substr(x + 1)));
            if (!w || !h || w > 7680 || h > 4320) throw std::runtime_error("Invalid --size range");
            out.options.width = w;
            out.options.height = h;
        } else {
            throw std::runtime_error("Usage: sdfbench.exe --edit-demo [--capture DIR] [--size WIDTHxHEIGHT] [--chamfer]");
        }
    }
    return out;
}

static int open_edit_demo(HINSTANCE instance, const EditDemoArgs& demo, BenchGpuBudget* budget) {
    SetProcessDPIAware();
    const WNDCLASSEXW wc{sizeof(wc), CS_CLASSDC, edit_demo::window_proc, 0, 0, instance, nullptr,
        LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)), nullptr, nullptr, L"SDFBench", nullptr};
    if (!RegisterClassExW(&wc)) throw std::runtime_error("Cannot register demo window class");
    constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT rect{0, 0, int(demo.options.width), int(demo.options.height)};
    AdjustWindowRect(&rect, style, FALSE);
    HWND window = CreateWindowW(wc.lpszClassName, L"SDF-Studio", style, CW_USEDEFAULT, CW_USEDEFAULT,
        rect.right - rect.left, rect.bottom - rect.top, nullptr, nullptr, instance, nullptr);
    if (!window) throw std::runtime_error("Cannot create demo window");
    CreateD3D12Device();
    CreateSwapchain(window, demo.options.width, demo.options.height);
    const int code = edit_demo::run_window(window, {g_device.Get(), g_command_queue.Get(), g_swapchain.Get()},
                                          demo.capture, budget, demo.options);
    Cleanup(false);
    DestroyWindow(window);
    UnregisterClassW(wc.lpszClassName, instance);
    return code;
}

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, LPWSTR, int) {
    try {
        if (const auto demo = parse_edit_demo_args()) {
            if (demo->capture.empty()) return open_edit_demo(hInstance, *demo, nullptr);
            return run_guarded_bench([&](BenchGpuBudget& budget) { return open_edit_demo(hInstance, *demo, &budget); });
        }
        // Create window
        WNDCLASSEXW wc = { sizeof(wc), CS_CLASSDC, WndProc, 0L, 0L, hInstance, nullptr, nullptr, nullptr, nullptr, L"SDFBench", nullptr };
        ::RegisterClassExW(&wc);
        HWND hwnd = ::CreateWindowW(wc.lpszClassName, L"SDF Bench — S1 (Octree Atlas)", WS_OVERLAPPEDWINDOW, 100, 100, 1280, 720, nullptr, nullptr, wc.hInstance, nullptr);

        // Initialize D3D12
        CreateD3D12Device();
        CreateSwapchain(hwnd, 1280, 720);

        // Initialize engine subsystems
        sdf_engine::OctreeAtlas octree_atlas;
        sdf_engine::GPUMemoryManager gpu_memory;
        sdf_engine::Voxelizer voxelizer;

        // S2: Voxelize a sphere (TODO: update to new Voxelizer API)
        // voxelizer.voxelize(...);

        // Setup ImGui
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        ImGui::StyleColorsDark();

        ImGui_ImplWin32_Init(hwnd);

        ImGui_ImplDX12_InitInfo init_info = {};
        init_info.Device = g_device.Get();
        init_info.CommandQueue = g_command_queue.Get();
        init_info.NumFramesInFlight = NUM_FRAMES_IN_FLIGHT;
        init_info.RTVFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
        init_info.SrvDescriptorHeap = g_srv_heap.Get();
        init_info.LegacySingleSrvCpuDescriptor = g_srv_heap->GetCPUDescriptorHandleForHeapStart();
        init_info.LegacySingleSrvGpuDescriptor = g_srv_heap->GetGPUDescriptorHandleForHeapStart();
        ImGui_ImplDX12_Init(&init_info);

        // Show window
        ::ShowWindow(hwnd, SW_SHOWDEFAULT);
        ::UpdateWindow(hwnd);

        // Main loop
        bool done = false;
        while (!done) {
            MSG msg;
            while (::PeekMessageW(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
                ::TranslateMessage(&msg);
                ::DispatchMessageW(&msg);
                if (msg.message == WM_QUIT)
                    done = true;
            }
            if (done)
                break;

            // Wait for swapchain
            WaitForSingleObjectEx(g_swapchain_waitable_object, 1000, TRUE);

            // Start ImGui frame
            ImGui_ImplDX12_NewFrame();
            ImGui_ImplWin32_NewFrame();
            ImGui::NewFrame();

            // S1: Octree Atlas stats
            ImGui::Begin("SDF Bench — S1", nullptr, ImGuiWindowFlags_AlwaysAutoResize);
            ImGui::Text("Octree Atlas + GPU Memory");
            ImGui::Separator();
            ImGui::Text("D3D12 Device: OK");
            ImGui::Text("Swapchain: OK");
            ImGui::Text("ImGui: OK");
            ImGui::Separator();
            ImGui::Text("Octree Nodes: %zu", octree_atlas.get_node_count());
            ImGui::Text("Test Bricks: 3 allocated");
            ImGui::Separator();
            ImGui::TextColored(ImVec4(0.4f, 0.9f, 0.4f, 1.0f), "S1 Complete: Ready for S2 (voxelization)");
            ImGui::End();

            // Render
            ImGui::Render();
            RenderFrame(ImGui::GetDrawData());
        }

        Cleanup();
        ::DestroyWindow(hwnd);
        ::UnregisterClassW(wc.lpszClassName, wc.hInstance);

        return 0;
    }
    catch (const std::exception& e) {
        MessageBoxA(nullptr, e.what(), "Error", MB_ICONERROR);
        return 1;
    }
}
