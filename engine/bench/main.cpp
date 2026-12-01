// S0-S3: Window + D3D12 + brick cache + voxelizer + raymarcher
// Based on ENGINE_DESIGN.md §10 frame timing and §11 build requirements

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <imgui.h>
#include <imgui_impl_win32.h>
#include <imgui_impl_dx12.h>
#include <cstdio>

#include "sdf_engine/brick_cache.h"
#include "sdf_engine/voxelizer.h"

using Microsoft::WRL::ComPtr;

// Forward declarations
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
LRESULT CALLBACK WndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam);

// D3D12 globals
static const UINT FRAME_COUNT = 2;
static UINT g_frame_index = 0;
static UINT64 g_fence_value = 0;

static ComPtr<ID3D12Device> g_device;
static ComPtr<ID3D12CommandQueue> g_command_queue;
static ComPtr<IDXGISwapChain3> g_swapchain;
static ComPtr<ID3D12DescriptorHeap> g_rtv_heap;
static ComPtr<ID3D12Resource> g_render_targets[FRAME_COUNT];
static ComPtr<ID3D12CommandAllocator> g_command_allocators[FRAME_COUNT];
static ComPtr<ID3D12GraphicsCommandList> g_command_list;
static ComPtr<ID3D12Fence> g_fence;
static HANDLE g_fence_event = nullptr;
static HANDLE g_swapchain_waitable = nullptr;

static UINT g_rtv_descriptor_size = 0;

// ImGui descriptor heap
static ComPtr<ID3D12DescriptorHeap> g_imgui_srv_heap;

// S3: Brick cache + voxelizer
static std::unique_ptr<sdf_engine::BrickCache> g_brick_cache;
static std::unique_ptr<sdf_engine::Voxelizer> g_voxelizer;
static bool g_scene_voxelized = false;

// S3: Raymarcher resources
static ComPtr<ID3D12RootSignature> g_raymarch_root_sig;
static ComPtr<ID3D12PipelineState>  g_raymarch_pso;
static ComPtr<ID3D12DescriptorHeap> g_raymarch_srv_heap;

bool InitD3D12(HWND hwnd, UINT width, UINT height) {
    HRESULT hr;

    // Enable debug layer in debug builds
#ifdef _DEBUG
    ComPtr<ID3D12Debug> debug_controller;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug_controller)))) {
        debug_controller->EnableDebugLayer();
        printf("[D3D12] Debug layer enabled\n");
    }
#endif

    // Create DXGI factory
    ComPtr<IDXGIFactory4> factory;
    hr = CreateDXGIFactory2(0, IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        printf("[D3D12] Failed to create DXGI factory: 0x%08X\n", hr);
        return false;
    }

    // Create device
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 desc;
        adapter->GetDesc1(&desc);

        // Skip software adapter
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) {
            continue;
        }

        // Try to create device
        hr = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&g_device));
        if (SUCCEEDED(hr)) {
            wprintf(L"[D3D12] Using adapter: %s\n", desc.Description);
            break;
        }
    }

    if (!g_device) {
        printf("[D3D12] Failed to create D3D12 device\n");
        return false;
    }

    // Create command queue
    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    queue_desc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    hr = g_device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&g_command_queue));
    if (FAILED(hr)) {
        printf("[D3D12] Failed to create command queue: 0x%08X\n", hr);
        return false;
    }

    // Create swapchain (waitable, 2 frames in flight per ENGINE_DESIGN.md §10)
    DXGI_SWAP_CHAIN_DESC1 swapchain_desc = {};
    swapchain_desc.BufferCount = FRAME_COUNT;
    swapchain_desc.Width = width;
    swapchain_desc.Height = height;
    swapchain_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    swapchain_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    swapchain_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    swapchain_desc.SampleDesc.Count = 1;
    swapchain_desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

    ComPtr<IDXGISwapChain1> swapchain1;
    hr = factory->CreateSwapChainForHwnd(g_command_queue.Get(), hwnd, &swapchain_desc, nullptr, nullptr, &swapchain1);
    if (FAILED(hr)) {
        printf("[D3D12] Failed to create swapchain: 0x%08X\n", hr);
        return false;
    }

    hr = swapchain1.As(&g_swapchain);
    if (FAILED(hr)) {
        printf("[D3D12] Failed to query IDXGISwapChain3: 0x%08X\n", hr);
        return false;
    }

    // Set frame latency to 1 (waitable swapchain per ENGINE_DESIGN.md §10)
    g_swapchain->SetMaximumFrameLatency(1);
    g_swapchain_waitable = g_swapchain->GetFrameLatencyWaitableObject();

    g_frame_index = g_swapchain->GetCurrentBackBufferIndex();

    // Create RTV descriptor heap
    D3D12_DESCRIPTOR_HEAP_DESC rtv_heap_desc = {};
    rtv_heap_desc.NumDescriptors = FRAME_COUNT;
    rtv_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtv_heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    hr = g_device->CreateDescriptorHeap(&rtv_heap_desc, IID_PPV_ARGS(&g_rtv_heap));
    if (FAILED(hr)) {
        printf("[D3D12] Failed to create RTV heap: 0x%08X\n", hr);
        return false;
    }

    g_rtv_descriptor_size = g_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    // Create RTVs for swapchain buffers
    D3D12_CPU_DESCRIPTOR_HANDLE rtv_handle = g_rtv_heap->GetCPUDescriptorHandleForHeapStart();
    for (UINT i = 0; i < FRAME_COUNT; i++) {
        hr = g_swapchain->GetBuffer(i, IID_PPV_ARGS(&g_render_targets[i]));
        if (FAILED(hr)) {
            printf("[D3D12] Failed to get swapchain buffer %u: 0x%08X\n", i, hr);
            return false;
        }
        g_device->CreateRenderTargetView(g_render_targets[i].Get(), nullptr, rtv_handle);
        rtv_handle.ptr += g_rtv_descriptor_size;
    }

    // Create command allocators
    for (UINT i = 0; i < FRAME_COUNT; i++) {
        hr = g_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g_command_allocators[i]));
        if (FAILED(hr)) {
            printf("[D3D12] Failed to create command allocator %u: 0x%08X\n", i, hr);
            return false;
        }
    }

    // Create command list
    hr = g_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_command_allocators[0].Get(), nullptr, IID_PPV_ARGS(&g_command_list));
    if (FAILED(hr)) {
        printf("[D3D12] Failed to create command list: 0x%08X\n", hr);
        return false;
    }
    g_command_list->Close();

    // Create fence
    hr = g_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_fence));
    if (FAILED(hr)) {
        printf("[D3D12] Failed to create fence: 0x%08X\n", hr);
        return false;
    }

    g_fence_event = CreateEvent(nullptr, FALSE, FALSE, nullptr);
    if (!g_fence_event) {
        printf("[D3D12] Failed to create fence event\n");
        return false;
    }

    // Create ImGui SRV descriptor heap
    D3D12_DESCRIPTOR_HEAP_DESC srv_heap_desc = {};
    srv_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srv_heap_desc.NumDescriptors = 1;
    srv_heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    hr = g_device->CreateDescriptorHeap(&srv_heap_desc, IID_PPV_ARGS(&g_imgui_srv_heap));
    if (FAILED(hr)) {
        printf("[D3D12] Failed to create ImGui SRV heap: 0x%08X\n", hr);
        return false;
    }

    // S3: Initialize brick cache
    g_brick_cache = std::make_unique<sdf_engine::BrickCache>();
    if (!g_brick_cache->init(g_device.Get(), 65536, 8)) { // 64K bricks, 8 pyramid levels
        printf("[BrickCache] Failed to initialize\n");
        return false;
    }

    // S3: Initialize voxelizer
    g_voxelizer = std::make_unique<sdf_engine::Voxelizer>();
    if (!g_voxelizer->init(g_device.Get())) {
        printf("[Voxelizer] Failed to initialize\n");
        return false;
    }

    printf("[D3D12] Initialization complete (2 frames in flight, waitable swapchain)\n");
    return true;
}

void WaitForGPU() {
    HRESULT hr = g_command_queue->Signal(g_fence.Get(), ++g_fence_value);
    if (FAILED(hr)) {
        printf("[D3D12] Failed to signal fence: 0x%08X\n", hr);
        return;
    }

    if (g_fence->GetCompletedValue() < g_fence_value) {
        hr = g_fence->SetEventOnCompletion(g_fence_value, g_fence_event);
        if (FAILED(hr)) {
            printf("[D3D12] Failed to set fence event: 0x%08X\n", hr);
            return;
        }
        WaitForSingleObject(g_fence_event, INFINITE);
    }
}

void CleanupD3D12() {
    WaitForGPU();

    if (g_fence_event) {
        CloseHandle(g_fence_event);
        g_fence_event = nullptr;
    }

    g_fence.Reset();
    g_command_list.Reset();
    for (UINT i = 0; i < FRAME_COUNT; i++) {
        g_command_allocators[i].Reset();
        g_render_targets[i].Reset();
    }
    g_rtv_heap.Reset();
    g_imgui_srv_heap.Reset();
    g_swapchain.Reset();
    g_command_queue.Reset();
    g_device.Reset();

    printf("[D3D12] Cleanup complete\n");
}

void RenderFrame() {
    // Wait for swapchain (ENGINE_DESIGN.md §10: waitable swapchain for 1-frame latency)
    WaitForSingleObject(g_swapchain_waitable, INFINITE);

    // Wait for previous frame to finish
    UINT frame_slot = g_frame_index % FRAME_COUNT;
    if (g_fence->GetCompletedValue() < g_fence_value) {
        g_fence->SetEventOnCompletion(g_fence_value, g_fence_event);
        WaitForSingleObject(g_fence_event, INFINITE);
    }

    // Reset command allocator and list
    g_command_allocators[frame_slot]->Reset();
    g_command_list->Reset(g_command_allocators[frame_slot].Get(), nullptr);

    // Transition to render target
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    barrier.Transition.pResource = g_render_targets[frame_slot].Get();
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    g_command_list->ResourceBarrier(1, &barrier);

    // Clear render target
    D3D12_CPU_DESCRIPTOR_HANDLE rtv_handle = g_rtv_heap->GetCPUDescriptorHandleForHeapStart();
    rtv_handle.ptr += frame_slot * g_rtv_descriptor_size;
    const float clear_color[4] = { 0.1f, 0.1f, 0.15f, 1.0f };
    g_command_list->ClearRenderTargetView(rtv_handle, clear_color, 0, nullptr);

    // Set render target
    g_command_list->OMSetRenderTargets(1, &rtv_handle, FALSE, nullptr);

    // S3: Raymarch pass (fullscreen quad)
    g_command_list->SetPipelineState(g_raymarch_pso.Get());
    g_command_list->SetGraphicsRootSignature(g_raymarch_root_sig.Get());
    ID3D12DescriptorHeap* heaps[] = { g_raymarch_srv_heap.Get() };
    g_command_list->SetDescriptorHeaps(1, heaps);
    g_command_list->SetGraphicsRootDescriptorTable(0, g_raymarch_srv_heap->GetGPUDescriptorHandleForHeapStart());

    D3D12_VIEWPORT viewport = { 0.0f, 0.0f, 1280.0f, 720.0f, 0.0f, 1.0f };
    D3D12_RECT scissor = { 0, 0, 1280, 720 };
    g_command_list->RSSetViewports(1, &viewport);
    g_command_list->RSSetScissorRects(1, &scissor);
    g_command_list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g_command_list->DrawInstanced(3, 1, 0, 0); // fullscreen triangle

    // Render ImGui
    g_command_list->SetDescriptorHeaps(1, g_imgui_srv_heap.GetAddressOf());
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), g_command_list.Get());

    // Transition to present
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    g_command_list->ResourceBarrier(1, &barrier);

    // Close and execute
    g_command_list->Close();
    ID3D12CommandList* cmd_lists[] = { g_command_list.Get() };
    g_command_queue->ExecuteCommandLists(1, cmd_lists);

    // Present
    g_swapchain->Present(1, 0);

    // Signal fence
    g_fence_value++;
    g_command_queue->Signal(g_fence.Get(), g_fence_value);

    g_frame_index = g_swapchain->GetCurrentBackBufferIndex();
}

LRESULT CALLBACK WndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hWnd, message, wParam, lParam)) {
        return true;
    }

    switch (message) {
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProc(hWnd, message, wParam, lParam);
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR, int nCmdShow) {
    // Register window class
    WNDCLASSEX wc = {};
    wc.cbSize = sizeof(WNDCLASSEX);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = TEXT("SDFBenchWindow");
    RegisterClassEx(&wc);

    // Create window
    const UINT width = 1280;
    const UINT height = 720;
    RECT rect = { 0, 0, (LONG)width, (LONG)height };
    AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);

    HWND hwnd = CreateWindowEx(
        0,
        wc.lpszClassName,
        TEXT("SDF Engine Benchmark - S0"),
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT,
        rect.right - rect.left,
        rect.bottom - rect.top,
        nullptr,
        nullptr,
        hInstance,
        nullptr
    );

    if (!hwnd) {
        printf("Failed to create window\n");
        return 1;
    }

    // Initialize D3D12
    if (!InitD3D12(hwnd, width, height)) {
        printf("Failed to initialize D3D12\n");
        return 1;
    }

    // Initialize ImGui
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    ImGui::StyleColorsDark();

    ImGui_ImplWin32_Init(hwnd);

    // ImGui_ImplDX12_Init now takes InitInfo struct (ImGui 1.93.0+)
    ImGui_ImplDX12_InitInfo init_info = {};
    init_info.Device = g_device.Get();
    init_info.CommandQueue = g_command_queue.Get();
    init_info.NumFramesInFlight = FRAME_COUNT;
    init_info.RTVFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    init_info.SrvDescriptorHeap = g_imgui_srv_heap.Get();
    init_info.LegacySingleSrvCpuDescriptor = g_imgui_srv_heap->GetCPUDescriptorHandleForHeapStart();
    init_info.LegacySingleSrvGpuDescriptor = g_imgui_srv_heap->GetGPUDescriptorHandleForHeapStart();

    ImGui_ImplDX12_Init(&init_info);

    // S3: Voxelize test sphere (1m radius) once during init
    if (!g_scene_voxelized) {
        g_command_allocators[0]->Reset();
        g_command_list->Reset(g_command_allocators[0].Get(), nullptr);

        sdf_engine::BrickCacheResources cache_res;
        cache_res.uav_heap = g_brick_cache->get_uav_heap();

        sdf_engine::float3 vol_min = {-1.0f, -1.0f, -1.0f};
        sdf_engine::float3 vol_max = {1.0f, 1.0f, 1.0f};
        g_voxelizer->voxelize(g_command_list.Get(), cache_res, vol_min, vol_max, 3);

        g_command_list->Close();
        ID3D12CommandList* lists[] = { g_command_list.Get() };
        g_command_queue->ExecuteCommandLists(1, lists);
        WaitForGPU();

        g_scene_voxelized = true;
        printf("[S3] Sphere voxelized\n");
    }

    // S3: Create raymarcher PSO
    ComPtr<ID3DBlob> vs_blob, ps_blob;
    HRESULT hr = D3DReadFileToBlob(L"vertex_passthrough.cso", &vs_blob);
    if (FAILED(hr)) {
        printf("[Raymarcher] Failed to load vertex_passthrough.cso: 0x%08X\n", hr);
        return 1;
    }
    hr = D3DReadFileToBlob(L"raymarch_ps.cso", &ps_blob);
    if (FAILED(hr)) {
        printf("[Raymarcher] Failed to load raymarch_ps.cso: 0x%08X\n", hr);
        return 1;
    }


    // Root signature: one descriptor table (t0=brick data, t1=hash table)
    D3D12_DESCRIPTOR_RANGE ranges[1] = {};
    ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[0].NumDescriptors = 2;
    ranges[0].BaseShaderRegister = 0;

    D3D12_ROOT_PARAMETER root_params[1] = {};
    root_params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    root_params[0].DescriptorTable.NumDescriptorRanges = 1;
    root_params[0].DescriptorTable.pDescriptorRanges = ranges;
    root_params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    D3D12_ROOT_SIGNATURE_DESC root_sig_desc = {};
    root_sig_desc.NumParameters = 1;
    root_sig_desc.pParameters = root_params;
    root_sig_desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

    ComPtr<ID3DBlob> root_sig_blob, error_blob;
    hr = D3D12SerializeRootSignature(&root_sig_desc, D3D_ROOT_SIGNATURE_VERSION_1, &root_sig_blob, &error_blob);
    if (FAILED(hr)) {
        if (error_blob) printf("[Raymarcher] Root signature error: %s\n", (char*)error_blob->GetBufferPointer());
        return 1;
    }

    hr = g_device->CreateRootSignature(0, root_sig_blob->GetBufferPointer(), root_sig_blob->GetBufferSize(), IID_PPV_ARGS(&g_raymarch_root_sig));
    if (FAILED(hr)) {
        printf("[Raymarcher] Failed to create root signature: 0x%08X\n", hr);
        return 1;
    }

    // PSO
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso_desc = {};
    pso_desc.pRootSignature = g_raymarch_root_sig.Get();
    pso_desc.VS = { vs_blob->GetBufferPointer(), vs_blob->GetBufferSize() };
    pso_desc.PS = { ps_blob->GetBufferPointer(), ps_blob->GetBufferSize() };
    pso_desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pso_desc.SampleMask = UINT_MAX;
    pso_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso_desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso_desc.NumRenderTargets = 1;
    pso_desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    pso_desc.SampleDesc.Count = 1;

    hr = g_device->CreateGraphicsPipelineState(&pso_desc, IID_PPV_ARGS(&g_raymarch_pso));
    if (FAILED(hr)) {
        printf("[Raymarcher] Failed to create PSO: 0x%08X\n", hr);
        return 1;
    }

    // TODO S4: Create SRV heap and bind brick cache resources when raymarcher shaders are ready
    printf("[S3] Raymarcher PSO created (shaders not loaded yet)\n");

    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    printf("S0: Window and D3D12 initialized successfully\n");
    printf("Press ESC or close window to exit\n");

    // Main loop
    MSG msg = {};
    while (msg.message != WM_QUIT) {
        if (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
            continue;
        }

        // Check ESC key
        if (GetAsyncKeyState(VK_ESCAPE) & 0x8000) {
            break;
        }

        // Start ImGui frame
        ImGui_ImplDX12_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        // Simple UI for S0
        ImGui::Begin("SDF Engine - S0 Benchmark", nullptr, ImGuiWindowFlags_AlwaysAutoResize);
        ImGui::Text("S0: Basic window + D3D12 initialization");
        ImGui::Separator();
        ImGui::Text("Status: Running");
        ImGui::Text("Frame: %u", g_frame_index);
        ImGui::Text("Application average %.3f ms/frame (%.1f FPS)", 1000.0f / io.Framerate, io.Framerate);
        ImGui::Separator();
        ImGui::TextColored(ImVec4(0.5f, 1.0f, 0.5f, 1.0f), "D3D12 device and swapchain OK");
        ImGui::TextColored(ImVec4(0.5f, 1.0f, 0.5f, 1.0f), "2 frames in flight (waitable swapchain)");
        ImGui::Separator();
        ImGui::Text("Press ESC to exit");
        ImGui::End();

        // Render
        ImGui::Render();
        RenderFrame();
    }

    // Cleanup
    WaitForGPU();
    ImGui_ImplDX12_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    CleanupD3D12();

    DestroyWindow(hwnd);
    UnregisterClass(wc.lpszClassName, hInstance);

    printf("S0 test complete\n");
    return 0;
}
