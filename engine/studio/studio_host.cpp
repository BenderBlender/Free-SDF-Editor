#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#if !defined(_WIN32_WINNT) || (_WIN32_WINNT < 0x0602)
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include "studio_host.h"
#include "studio_camera.h"
#include "studio_icons.h"
#include "../shaders/brick_cache_lod_common.hlsli"
#include "studio_viewport_overlay_bytecode.h"

#include <windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <wincodec.h>
#include <wrl/client.h>

#include "imgui_impl_dx12.h"
#include "imgui_impl_win32.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <stdexcept>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace sdf_studio {

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT kFrameCount = 2;
constexpr UINT kSrvHeapCap = 256;
constexpr UINT kReservedHostSlots = 12; // 0: vp_composite SRV, 1: frame_tex SRV, 2: diag SRV, 3..5: ref0..2 SRV, 6: vp_composite UAV, 7: icon_atlas SRV, 8..11: kitbash thumb atlas pages 0..3 SRV

struct alignas(256) StudioOverlayCB {
    sdf_lod::LodRenderConstants frame{};

    uint32_t overlayFlags = 0u;
    float gridMinorMm = 10.0f;
    float gridMajorMm = 100.0f;
    float gridRadiusMm = 400.0f;

    float mousePx = 0.0f;
    float mousePy = 0.0f;
    float brushRadiusMm = 2.8f;
    uint32_t brushColorRGBA = 0xffffffffu;

    float gizmoOriginAndScale[4]{};
    float gizmoAxisX[4]{};
    float gizmoAxisY[4]{};
    float gizmoAxisZ[4]{};

    struct RefPlaneCB {
        float centerAndHalfW[4]{};
        float rightAndHalfH[4]{};
        float upAndFrontA[4]{};
        uint32_t enabled = 0u;
        float backAlpha = 0.25f;
        uint32_t pad0 = 0u;
        uint32_t pad1 = 0u;
    } refPlanes[3]{};

    float mirrorOriginAndExtent[4]{};
    float mirrorAxisX[4]{};
    float mirrorAxisY[4]{};
    float mirrorAxisZ[4]{};
};

void check_hr(HRESULT hr, const char* op) {
    if (FAILED(hr)) {
        char buf[192];
        std::snprintf(buf, sizeof(buf), "%s failed: HRESULT 0x%08lX", op, static_cast<unsigned long>(hr));
        throw std::runtime_error(buf);
    }
}

void transition_res(ID3D12GraphicsCommandList* cmd, ID3D12Resource* res,
                    D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    if (before == after || !res) return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = res;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    cmd->ResourceBarrier(1, &b);
}

ComPtr<ID3D12Device> create_hw_device(bool enable_debug_layer, bool* out_debug_active) {
    if (out_debug_active) *out_debug_active = false;
    if (enable_debug_layer) {
        ComPtr<ID3D12Debug> debug;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
            debug->EnableDebugLayer();
            if (out_debug_active) *out_debug_active = true;
        }
    }

    ComPtr<IDXGIFactory6> factory;
    check_hr(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");

    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        HRESULT hr = factory->EnumAdapterByGpuPreference(
            i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter));
        if (hr == DXGI_ERROR_NOT_FOUND) break;
        check_hr(hr, "EnumAdapterByGpuPreference");

        DXGI_ADAPTER_DESC1 desc{};
        check_hr(adapter->GetDesc1(&desc), "GetDesc1");
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;

        ComPtr<ID3D12Device> dev;
        if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev)))) {
            return dev;
        }
    }
    throw std::runtime_error("StudioHost: no hardware D3D12 adapter found");
}

} // namespace

struct StudioHost::Impl {
    StudioHostOptions opt;
    HINSTANCE hinstance = nullptr;
    HWND hwnd = nullptr;
    const wchar_t* class_name = L"SDFStudioWindowClass";
    bool owns_window_class = false;

    bool debug_active = false;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12InfoQueue> info_queue;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGISwapChain3> swapchain;
    HANDLE swapchain_waitable = nullptr;

    ComPtr<ID3D12DescriptorHeap> rtv_heap;
    UINT rtv_stride = 0;
    ComPtr<ID3D12DescriptorHeap> srv_heap;
    UINT srv_stride = 0;
    std::vector<UINT> free_srv_slots;

    struct FrameSlot {
        ComPtr<ID3D12Resource> backbuffer;
        D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList> cmd_list;
        UINT64 fence_val = 0;
    };
    std::array<FrameSlot, kFrameCount> frames{};
    ComPtr<ID3D12Fence> fence;
    HANDLE fence_event = nullptr;
    UINT64 fence_value = 0;

    uint32_t win_w = 0;
    uint32_t win_h = 0;
    uint32_t pending_win_w = 0;
    uint32_t pending_win_h = 0;
    bool has_pending_win_resize = false;
    bool minimized = false;
    bool close_requested = false;
    bool vsync = true;

    std::unique_ptr<sdf_engine::Engine> engine;
    uint32_t active_vp_w = 0;
    uint32_t active_vp_h = 0;
    uint64_t bound_srv_gen = 0;
    uint64_t viewport_resize_count = 0;
    uint32_t idle_stream_frames = 0;
    uint32_t stalled_stream_polls = 0;
    uint32_t last_stream_free_slots = 0;
    bool ui_frame_open = false;
    bool use_test_mouse = false;
    float test_mouse_x = 0.0f;
    float test_mouse_y = 0.0f;
    bool use_test_mods = false;
    bool test_mod_ctrl = false;
    bool test_mod_shift = false;
    bool test_mod_alt = false;

    ComPtr<ID3D12Resource> capture_rb;
    size_t capture_rb_cap = 0;

    // GPU Z-Overlay Compositor (Grid, Reference Planes, 3D Brush Ring from diag_buf, Gizmo Guides)
    ComPtr<ID3D12RootSignature> overlay_root;
    ComPtr<ID3D12PipelineState> overlay_pso;
    ComPtr<ID3D12Resource> vp_composite_tex;
    D3D12_RESOURCE_STATES vp_comp_state = D3D12_RESOURCE_STATE_COMMON;
    uint32_t vp_comp_w = 0;
    uint32_t vp_comp_h = 0;
    std::array<ComPtr<ID3D12Resource>, kFrameCount> overlay_cbs;
    std::array<void*, kFrameCount> overlay_cb_mapped{};
    std::array<ComPtr<ID3D12Resource>, 3> ref_textures;
    ComPtr<ID3D12Resource> icon_atlas_tex;
    StudioOverlayParams overlay_params{};

    // P-036: 2D Атлас миниатюр китбаша (2048x2048, ячейки 128x128) + ленивый компактный ThumbnailEngine
    static constexpr uint32_t kThumbAtlasPages = 4u;
    static constexpr uint32_t kThumbAtlasDim = 2048u;
    static constexpr uint32_t kThumbCellDim = 128u;
    static constexpr uint32_t kThumbGridCols = 16u;
    static constexpr uint32_t kThumbPerPage = 256u;
    struct ThumbAtlasPage {
        ComPtr<ID3D12Resource> tex;
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
    };
    std::array<ThumbAtlasPage, kThumbAtlasPages> thumb_pages{};
    std::unique_ptr<sdf_engine::Engine> thumb_engine;
    ComPtr<ID3D12CommandAllocator> thumb_alloc;
    ComPtr<ID3D12GraphicsCommandList> thumb_cmd;
    UINT64 thumb_cmd_fence = 0;
    std::vector<ComPtr<ID3D12Resource>> retired_thumb_uploads;

    void ensure_thumb_cmd() {
        if (thumb_alloc && thumb_cmd) return;
        check_hr(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&thumb_alloc)),
                 "ThumbAlloc::Create");
        check_hr(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, thumb_alloc.Get(), nullptr,
                                           IID_PPV_ARGS(&thumb_cmd)),
                 "ThumbCmd::Create");
        check_hr(thumb_cmd->Close(), "ThumbCmd::Close");
    }

    bool ensure_thumb_page(uint32_t page) {
        if (page >= kThumbAtlasPages) return false;
        auto& pg = thumb_pages[page];
        if (pg.tex) return true;

        D3D12_HEAP_PROPERTIES hp_def{};
        hp_def.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC td{};
        td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        td.Width = kThumbAtlasDim;
        td.Height = kThumbAtlasDim;
        td.DepthOrArraySize = 1;
        td.MipLevels = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        ComPtr<ID3D12Resource> tex;
        check_hr(device->CreateCommittedResource(&hp_def, D3D12_HEAP_FLAG_NONE, &td,
                                                 D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                 IID_PPV_ARGS(&tex)),
                 "CreateThumbAtlasPage");

        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
        UINT nrows = 0;
        UINT64 row_bytes = 0, total_bytes = 0;
        device->GetCopyableFootprints(&td, 0, 1, 0, &fp, &nrows, &row_bytes, &total_bytes);

        D3D12_HEAP_PROPERTIES hp_up{};
        hp_up.Type = D3D12_HEAP_TYPE_UPLOAD;
        D3D12_RESOURCE_DESC ubd{};
        ubd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        ubd.Width = total_bytes;
        ubd.Height = 1;
        ubd.DepthOrArraySize = 1;
        ubd.MipLevels = 1;
        ubd.SampleDesc.Count = 1;
        ubd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ComPtr<ID3D12Resource> up;
        check_hr(device->CreateCommittedResource(&hp_up, D3D12_HEAP_FLAG_NONE, &ubd,
                                                 D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                 IID_PPV_ARGS(&up)),
                 "CreateThumbInitUpload");
        void* mapped = nullptr;
        const D3D12_RANGE empty{0, 0};
        check_hr(up->Map(0, &empty, &mapped), "MapThumbInitUpload");
        auto* dst = static_cast<uint8_t*>(mapped) + fp.Offset;
        for (UINT y = 0; y < kThumbAtlasDim; ++y) {
            uint8_t* row = dst + size_t(y) * fp.Footprint.RowPitch;
            for (UINT x = 0; x < kThumbAtlasDim; ++x) {
                row[x * 4u + 0u] = 28u;
                row[x * 4u + 1u] = 31u;
                row[x * 4u + 2u] = 38u;
                row[x * 4u + 3u] = 255u;
            }
        }
        up->Unmap(0, nullptr);

        ensure_thumb_cmd();
        wait_slot_fence(thumb_cmd_fence);
        retired_thumb_uploads.clear();
        check_hr(thumb_alloc->Reset(), "ThumbInit::AllocReset");
        check_hr(thumb_cmd->Reset(thumb_alloc.Get(), nullptr), "ThumbInit::CmdReset");
        D3D12_TEXTURE_COPY_LOCATION dloc{tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {0}};
        D3D12_TEXTURE_COPY_LOCATION sloc{up.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, fp};
        thumb_cmd->CopyTextureRegion(&dloc, 0, 0, 0, &sloc, nullptr);
        constexpr D3D12_RESOURCE_STATES kReadState =
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        transition_res(thumb_cmd.Get(), tex.Get(), D3D12_RESOURCE_STATE_COPY_DEST, kReadState);
        check_hr(thumb_cmd->Close(), "ThumbInit::Close");
        ID3D12CommandList* lists[] = {thumb_cmd.Get()};
        queue->ExecuteCommandLists(1, lists);
        check_hr(queue->Signal(fence.Get(), ++fence_value), "ThumbInit::Signal");
        thumb_cmd_fence = fence_value;
        retired_thumb_uploads.push_back(std::move(up));

        pg.tex = std::move(tex);
        pg.state = kReadState;
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels = 1;
        device->CreateShaderResourceView(pg.tex.Get(), &srv, cpu_slot(8u + page));
        return true;
    }

    D3D12_CPU_DESCRIPTOR_HANDLE cpu_slot(UINT slot) const {
        auto h = srv_heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += SIZE_T(slot) * srv_stride;
        return h;
    }
    D3D12_GPU_DESCRIPTOR_HANDLE gpu_slot(UINT slot) const {
        auto h = srv_heap->GetGPUDescriptorHandleForHeapStart();
        h.ptr += UINT64(slot) * srv_stride;
        return h;
    }

    void init_overlay_pipeline() {
        D3D12_DESCRIPTOR_RANGE ranges[2]{};
        ranges[0] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 5, 0, 0, 0}; // t0..t4
        ranges[1] = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 0}; // u0
        D3D12_ROOT_PARAMETER rparams[3]{};
        rparams[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        rparams[0].DescriptorTable = {1, &ranges[0]};
        rparams[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        rparams[1].DescriptorTable = {1, &ranges[1]};
        rparams[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        rparams[2].Descriptor = {0, 0};

        D3D12_STATIC_SAMPLER_DESC samp{};
        samp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        samp.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp.MaxLOD = D3D12_FLOAT32_MAX;
        samp.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_ROOT_SIGNATURE_DESC rsd{};
        rsd.NumParameters = 3;
        rsd.pParameters = rparams;
        rsd.NumStaticSamplers = 1;
        rsd.pStaticSamplers = &samp;
        ComPtr<ID3DBlob> sig_blob, err_blob;
        check_hr(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sig_blob, &err_blob),
                 "SerializeOverlayRootSig");
        check_hr(device->CreateRootSignature(0, sig_blob->GetBufferPointer(), sig_blob->GetBufferSize(),
                                             IID_PPV_ARGS(&overlay_root)),
                 "CreateOverlayRootSig");

        D3D12_COMPUTE_PIPELINE_STATE_DESC cpd{};
        cpd.pRootSignature = overlay_root.Get();
        cpd.CS = {studio_viewport_overlay_bytecode, sizeof(studio_viewport_overlay_bytecode)};
        check_hr(device->CreateComputePipelineState(&cpd, IID_PPV_ARGS(&overlay_pso)), "CreateOverlayPSO");

        D3D12_HEAP_PROPERTIES hp_up{};
        hp_up.Type = D3D12_HEAP_TYPE_UPLOAD;
        D3D12_RESOURCE_DESC cbd{};
        cbd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        cbd.Width = sizeof(StudioOverlayCB);
        cbd.Height = 1;
        cbd.DepthOrArraySize = 1;
        cbd.MipLevels = 1;
        cbd.SampleDesc.Count = 1;
        cbd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        for (UINT fi = 0; fi < kFrameCount; ++fi) {
            check_hr(device->CreateCommittedResource(&hp_up, D3D12_HEAP_FLAG_NONE, &cbd,
                                                     D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                     IID_PPV_ARGS(&overlay_cbs[fi])),
                     "CreateOverlayCB");
            const D3D12_RANGE empty{0, 0};
            check_hr(overlay_cbs[fi]->Map(0, &empty, &overlay_cb_mapped[fi]), "MapOverlayCB");
        }

        // Seed 1x1 transparent textures for t2..t4 so slots 3..5 always hold valid SRVs
        const uint8_t px0[4]{0u, 0u, 0u, 0u};
        for (uint32_t si = 0; si < 3u; ++si) {
            upload_ref_texture(si, 1u, 1u, px0);
        }
        upload_icon_atlas();
    }

    void upload_icon_atlas() {
        const IconAtlasData atlas = generate_studio_icon_atlas();
        D3D12_HEAP_PROPERTIES hp_def{};
        hp_def.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC td{};
        td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        td.Width = atlas.width;
        td.Height = atlas.height;
        td.DepthOrArraySize = 1;
        td.MipLevels = static_cast<UINT16>(kIconMipLevels);
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        ComPtr<ID3D12Resource> new_tex;
        check_hr(device->CreateCommittedResource(&hp_def, D3D12_HEAP_FLAG_NONE, &td,
                                                 D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                 IID_PPV_ARGS(&new_tex)),
                 "CreateIconAtlasTex");

        std::array<D3D12_PLACED_SUBRESOURCE_FOOTPRINT, kIconMipLevels> fps{};
        std::array<UINT, kIconMipLevels> nrows{};
        std::array<UINT64, kIconMipLevels> row_bytes{};
        UINT64 total_bytes = 0;
        device->GetCopyableFootprints(&td, 0, kIconMipLevels, 0, fps.data(), nrows.data(), row_bytes.data(), &total_bytes);

        D3D12_HEAP_PROPERTIES hp_up{};
        hp_up.Type = D3D12_HEAP_TYPE_UPLOAD;
        D3D12_RESOURCE_DESC ubd{};
        ubd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        ubd.Width = total_bytes;
        ubd.Height = 1;
        ubd.DepthOrArraySize = 1;
        ubd.MipLevels = 1;
        ubd.SampleDesc.Count = 1;
        ubd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ComPtr<ID3D12Resource> up_buf;
        check_hr(device->CreateCommittedResource(&hp_up, D3D12_HEAP_FLAG_NONE, &ubd,
                                                 D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                 IID_PPV_ARGS(&up_buf)),
                 "CreateIconAtlasUpload");

        void* mapped = nullptr;
        const D3D12_RANGE empty{0, 0};
        check_hr(up_buf->Map(0, &empty, &mapped), "MapIconAtlasUpload");
        uint32_t mw = atlas.width;
        uint32_t mh = atlas.height;
        for (uint32_t m = 0u; m < kIconMipLevels; ++m) {
            auto* dst = static_cast<uint8_t*>(mapped) + fps[m].Offset;
            const auto& src = atlas.mips[m];
            const size_t copy_w = size_t(mw) * 4u;
            for (uint32_t y = 0u; y < mh; ++y) {
                std::memcpy(dst + size_t(y) * fps[m].Footprint.RowPitch, src.data() + size_t(y) * copy_w, copy_w);
            }
            mw = std::max(1u, mw / 2u);
            mh = std::max(1u, mh / 2u);
        }
        up_buf->Unmap(0, nullptr);

        auto& fslot = frames[0];
        wait_slot_fence(fslot.fence_val);
        check_hr(fslot.allocator->Reset(), "IconUpload::AllocReset");
        check_hr(fslot.cmd_list->Reset(fslot.allocator.Get(), nullptr), "IconUpload::ListReset");
        for (uint32_t m = 0u; m < kIconMipLevels; ++m) {
            D3D12_TEXTURE_COPY_LOCATION dst_loc{new_tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {m}};
            D3D12_TEXTURE_COPY_LOCATION src_loc{up_buf.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, fps[m]};
            fslot.cmd_list->CopyTextureRegion(&dst_loc, 0, 0, 0, &src_loc, nullptr);
        }
        transition_res(fslot.cmd_list.Get(), new_tex.Get(),
                       D3D12_RESOURCE_STATE_COPY_DEST,
                       D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        check_hr(fslot.cmd_list->Close(), "IconUpload::Close");
        ID3D12CommandList* lists[] = {fslot.cmd_list.Get()};
        queue->ExecuteCommandLists(1, lists);
        check_hr(queue->Signal(fence.Get(), ++fence_value), "IconUpload::Signal");
        fslot.fence_val = fence_value;
        wait_slot_fence(fslot.fence_val);

        icon_atlas_tex = std::move(new_tex);
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels = kIconMipLevels;
        device->CreateShaderResourceView(icon_atlas_tex.Get(), &srv, cpu_slot(7u));
    }

    void upload_ref_texture(uint32_t slot, uint32_t w, uint32_t h, const uint8_t* rgba) {
        if (slot >= 3u || w == 0u || h == 0u || !rgba) return;
        wait_app_gpu_idle();

        D3D12_HEAP_PROPERTIES hp_def{};
        hp_def.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC td{};
        td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        td.Width = w;
        td.Height = h;
        td.DepthOrArraySize = 1;
        td.MipLevels = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        ComPtr<ID3D12Resource> new_tex;
        check_hr(device->CreateCommittedResource(&hp_def, D3D12_HEAP_FLAG_NONE, &td,
                                                 D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                 IID_PPV_ARGS(&new_tex)),
                 "CreateRefTex");

        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
        UINT num_rows = 0;
        UINT64 row_bytes = 0;
        UINT64 total_bytes = 0;
        device->GetCopyableFootprints(&td, 0, 1, 0, &fp, &num_rows, &row_bytes, &total_bytes);

        D3D12_HEAP_PROPERTIES hp_up{};
        hp_up.Type = D3D12_HEAP_TYPE_UPLOAD;
        D3D12_RESOURCE_DESC ubd{};
        ubd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        ubd.Width = total_bytes;
        ubd.Height = 1;
        ubd.DepthOrArraySize = 1;
        ubd.MipLevels = 1;
        ubd.SampleDesc.Count = 1;
        ubd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ComPtr<ID3D12Resource> up_buf;
        check_hr(device->CreateCommittedResource(&hp_up, D3D12_HEAP_FLAG_NONE, &ubd,
                                                 D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                 IID_PPV_ARGS(&up_buf)),
                 "CreateRefUpload");
        void* mapped = nullptr;
        const D3D12_RANGE empty{0, 0};
        check_hr(up_buf->Map(0, &empty, &mapped), "MapRefUpload");
        auto* dst = static_cast<uint8_t*>(mapped) + fp.Offset;
        for (uint32_t y = 0; y < h; ++y) {
            std::memcpy(dst + size_t(y) * fp.Footprint.RowPitch, rgba + size_t(y) * w * 4u, size_t(w) * 4u);
        }
        up_buf->Unmap(0, nullptr);

        auto& fslot = frames[0];
        wait_slot_fence(fslot.fence_val);
        check_hr(fslot.allocator->Reset(), "RefUpload::AllocReset");
        check_hr(fslot.cmd_list->Reset(fslot.allocator.Get(), nullptr), "RefUpload::ListReset");
        D3D12_TEXTURE_COPY_LOCATION dst_loc{new_tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        D3D12_TEXTURE_COPY_LOCATION src_loc{up_buf.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, fp};
        fslot.cmd_list->CopyTextureRegion(&dst_loc, 0, 0, 0, &src_loc, nullptr);
        transition_res(fslot.cmd_list.Get(), new_tex.Get(),
                       D3D12_RESOURCE_STATE_COPY_DEST,
                       D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        check_hr(fslot.cmd_list->Close(), "RefUpload::Close");
        ID3D12CommandList* lists[] = {fslot.cmd_list.Get()};
        queue->ExecuteCommandLists(1, lists);
        check_hr(queue->Signal(fence.Get(), ++fence_value), "RefUpload::Signal");
        fslot.fence_val = fence_value;
        wait_slot_fence(fslot.fence_val);

        ref_textures[slot] = std::move(new_tex);
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels = 1;
        device->CreateShaderResourceView(ref_textures[slot].Get(), &srv, cpu_slot(3u + slot));
    }

    void ensure_composite_target(uint32_t w, uint32_t h) {
        if (vp_composite_tex && vp_comp_w == w && vp_comp_h == h) return;
        D3D12_HEAP_PROPERTIES hp_def{};
        hp_def.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC td{};
        td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        td.Width = w;
        td.Height = h;
        td.DepthOrArraySize = 1;
        td.MipLevels = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        check_hr(device->CreateCommittedResource(&hp_def, D3D12_HEAP_FLAG_NONE, &td,
                                                 D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
                                                 IID_PPV_ARGS(&vp_composite_tex)),
                 "CreateCompositeTex");
        vp_comp_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        vp_comp_w = w;
        vp_comp_h = h;

        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels = 1;
        device->CreateShaderResourceView(vp_composite_tex.Get(), &srv, cpu_slot(0));

        D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
        uav.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        device->CreateUnorderedAccessView(vp_composite_tex.Get(), nullptr, &uav, cpu_slot(6));
    }

    input::SpaceNavHid space_nav;
    std::function<bool(float, float)> pen_capture_pred;
    std::vector<input::PenPointerEvent> pen_events;
    uint32_t capturing_pen_id = 0u;
    bool window_focused = true;
    uint64_t qpc_freq = 1ull;
    uint64_t last_frame_qpc = 0ull;
    float last_dt_sec = 1.0f / 60.0f;

    input::PenPointerEvent to_pen_event(HWND hWnd, UINT32 pid, const POINTER_PEN_INFO& info,
                                         input::PenPointerEvent::Kind kind, uint64_t qpc_ts) const {
        POINT pt = info.pointerInfo.ptPixelLocation;
        ScreenToClient(hWnd, &pt);
        input::PenPointerEvent ev{};
        ev.kind = kind;
        ev.pointer_id = pid;
        ev.client_x = static_cast<float>(pt.x);
        ev.client_y = static_cast<float>(pt.y);
        ev.pressure = ((info.penMask & PEN_MASK_PRESSURE) != 0u)
                          ? std::clamp(static_cast<float>(info.pressure) / 1024.0f, 0.0f, 1.0f)
                          : 0.5f;
        ev.barrel_or_eraser = ((info.penFlags & (PEN_FLAG_ERASER | PEN_FLAG_BARREL)) != 0u);
        ev.alt_held = ((GetKeyState(VK_MENU) & 0x8000) != 0);
        ev.timestamp_qpc = qpc_ts;
        return ev;
    }

    static void srv_alloc_cb(ImGui_ImplDX12_InitInfo* info,
                             D3D12_CPU_DESCRIPTOR_HANDLE* out_cpu,
                             D3D12_GPU_DESCRIPTOR_HANDLE* out_gpu) {
        auto* self = static_cast<Impl*>(info->UserData);
        if (!self || self->free_srv_slots.empty()) {
            throw std::runtime_error("StudioHost: ImGui SRV descriptor pool exhausted");
        }
        const UINT slot = self->free_srv_slots.back();
        self->free_srv_slots.pop_back();
        auto cpu = self->srv_heap->GetCPUDescriptorHandleForHeapStart();
        cpu.ptr += SIZE_T(slot) * self->srv_stride;
        auto gpu = self->srv_heap->GetGPUDescriptorHandleForHeapStart();
        gpu.ptr += UINT64(slot) * self->srv_stride;
        *out_cpu = cpu;
        *out_gpu = gpu;
    }

    static void srv_free_cb(ImGui_ImplDX12_InitInfo* info,
                            D3D12_CPU_DESCRIPTOR_HANDLE cpu_handle,
                            D3D12_GPU_DESCRIPTOR_HANDLE /*gpu_handle*/) {
        auto* self = static_cast<Impl*>(info->UserData);
        if (!self || !self->srv_heap || cpu_handle.ptr == 0) return;
        const auto base = self->srv_heap->GetCPUDescriptorHandleForHeapStart().ptr;
        if (cpu_handle.ptr < base) return;
        const UINT slot = static_cast<UINT>((cpu_handle.ptr - base) / self->srv_stride);
        if (slot >= kReservedHostSlots && slot < kSrvHeapCap) {
            self->free_srv_slots.push_back(slot);
        }
    }

    D3D12_CPU_DESCRIPTOR_HANDLE viewport_srv_cpu() const {
        return srv_heap->GetCPUDescriptorHandleForHeapStart();
    }

    D3D12_GPU_DESCRIPTOR_HANDLE viewport_srv_gpu() const {
        return srv_heap->GetGPUDescriptorHandleForHeapStart();
    }

    void wait_slot_fence(UINT64 val) {
        if (val == 0) return;
        const UINT64 completed = fence->GetCompletedValue();
        if (completed == UINT64_MAX) {
            throw std::runtime_error("StudioHost: D3D12 device removed while waiting on slot fence");
        }
        if (completed < val) {
            check_hr(fence->SetEventOnCompletion(val, fence_event), "Fence::SetEventOnCompletion");
            WaitForSingleObject(fence_event, INFINITE);
        }
    }

    void wait_app_gpu_idle() {
        if (!queue || !fence) return;
        check_hr(queue->Signal(fence.Get(), ++fence_value), "Queue::Signal(idle)");
        wait_slot_fence(fence_value);
    }

    void release_swapchain_targets() {
        for (auto& f : frames) {
            f.backbuffer.Reset();
        }
    }

    void create_swapchain_targets() {
        D3D12_CPU_DESCRIPTOR_HANDLE h = rtv_heap->GetCPUDescriptorHandleForHeapStart();
        for (UINT i = 0; i < kFrameCount; ++i) {
            check_hr(swapchain->GetBuffer(i, IID_PPV_ARGS(&frames[i].backbuffer)), "SwapChain::GetBuffer");
            device->CreateRenderTargetView(frames[i].backbuffer.Get(), nullptr, h);
            frames[i].rtv = h;
            h.ptr += rtv_stride;
        }
    }

    void apply_swapchain_resize(uint32_t new_w, uint32_t new_h) {
        if (new_w == 0u || new_h == 0u) {
            minimized = true;
            win_w = 0u;
            win_h = 0u;
            return;
        }
        minimized = false;
        if (new_w == win_w && new_h == win_h) return;

        wait_app_gpu_idle();
        if (engine) engine->wait_idle();
        release_swapchain_targets();
        check_hr(swapchain->ResizeBuffers(
                     kFrameCount, new_w, new_h, DXGI_FORMAT_R8G8B8A8_UNORM,
                     DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT),
                 "SwapChain::ResizeBuffers");
        create_swapchain_targets();
        win_w = new_w;
        win_h = new_h;
    }

    static LRESULT CALLBACK WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYUP) &&
            wParam == VK_PROCESSKEY && ImGui::GetCurrentContext() != nullptr) {
            const uint32_t sc = static_cast<uint32_t>((lParam >> 16) & 0xFF);
            const uint32_t mapped_vk = StudioHost::map_scancode_to_win32_vk(sc);
            if (mapped_vk != 0u &&
                ((GetKeyState(VK_CONTROL) & 0x8000) != 0 || msg == WM_KEYUP || msg == WM_SYSKEYUP)) {
                if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, static_cast<WPARAM>(mapped_vk), lParam)) {
                    return 1;
                }
            }
        }
        if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) {
            return 1;
        }

        auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(hWnd, GWLP_USERDATA));
        switch (msg) {
        case WM_NCCREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            SetWindowLongPtrW(hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return DefWindowProcW(hWnd, msg, wParam, lParam);
        }
        case WM_SETFOCUS:
            if (self) self->window_focused = true;
            return 0;
        case WM_ACTIVATE:
            if (self) {
                const bool active_win = (LOWORD(wParam) != WA_INACTIVE);
                self->window_focused = active_win;
                if (!active_win) {
                    self->space_nav.clear_state();
                    if (self->capturing_pen_id != 0u) {
                        input::PenPointerEvent ev{};
                        ev.kind = input::PenPointerEvent::Kind::Cancel;
                        ev.pointer_id = self->capturing_pen_id;
                        self->pen_events.push_back(ev);
                        self->capturing_pen_id = 0u;
                    }
                }
            }
            return DefWindowProcW(hWnd, msg, wParam, lParam);
        case WM_KILLFOCUS:
        case WM_CANCELMODE:
            if (self) {
                if (msg == WM_KILLFOCUS) self->window_focused = false;
                self->space_nav.clear_state();
                if (self->capturing_pen_id != 0u) {
                    input::PenPointerEvent ev{};
                    ev.kind = input::PenPointerEvent::Kind::Cancel;
                    ev.pointer_id = self->capturing_pen_id;
                    self->pen_events.push_back(ev);
                    self->capturing_pen_id = 0u;
                }
            }
            return DefWindowProcW(hWnd, msg, wParam, lParam);
        case WM_INPUT:
            if (self && self->window_focused) {
                LARGE_INTEGER qpc{};
                QueryPerformanceCounter(&qpc);
                self->space_nav.process_wm_input(static_cast<uintptr_t>(lParam), static_cast<uint64_t>(qpc.QuadPart));
            }
            return DefWindowProcW(hWnd, msg, wParam, lParam);
        case WM_POINTERDOWN:
        case WM_POINTERUPDATE:
        case WM_POINTERUP: {
            if (self) {
                const UINT32 pid = GET_POINTERID_WPARAM(wParam);
                POINTER_INPUT_TYPE ptype = PT_POINTER;
                if (GetPointerType(pid, &ptype) && ptype == PT_PEN) {
                    LARGE_INTEGER qpc{};
                    QueryPerformanceCounter(&qpc);
                    const uint64_t qts = static_cast<uint64_t>(qpc.QuadPart);
                    POINTER_PEN_INFO info{};
                    if (GetPointerPenInfo(pid, &info)) {
                        const auto ev = self->to_pen_event(hWnd, pid, info, input::PenPointerEvent::Kind::Down, qts);
                        if (msg == WM_POINTERDOWN) {
                            if (self->pen_capture_pred && self->pen_capture_pred(ev.client_x, ev.client_y)) {
                                self->capturing_pen_id = pid;
                                self->pen_events.push_back(ev);
                                return 0;
                            }
                        } else if (self->capturing_pen_id == pid) {
                            UINT32 hist_cnt = 0u;
                            GetPointerPenInfoHistory(pid, &hist_cnt, nullptr);
                            std::vector<POINTER_PEN_INFO> hist(std::min<UINT32>(hist_cnt, 256u));
                            if (!hist.empty()) {
                                UINT32 got = static_cast<UINT32>(hist.size());
                                if (GetPointerPenInfoHistory(pid, &got, hist.data()) && got > 0u) {
                                    // GetPointerPenInfoHistory returns newest->oldest; push reverse chronologically.
                                    for (int hi = static_cast<int>(got) - 1; hi >= 0; --hi) {
                                        const bool is_last_up = (msg == WM_POINTERUP && hi == 0);
                                        const auto k = is_last_up
                                            ? input::PenPointerEvent::Kind::Up
                                            : input::PenPointerEvent::Kind::Move;
                                        self->pen_events.push_back(self->to_pen_event(hWnd, pid, hist[size_t(hi)], k, qts));
                                    }
                                    if (msg == WM_POINTERUP) self->capturing_pen_id = 0u;
                                    return 0;
                                }
                            }
                            const auto k = (msg == WM_POINTERUP)
                                ? input::PenPointerEvent::Kind::Up
                                : input::PenPointerEvent::Kind::Move;
                            self->pen_events.push_back(self->to_pen_event(hWnd, pid, info, k, qts));
                            if (msg == WM_POINTERUP) self->capturing_pen_id = 0u;
                            return 0;
                        }
                    }
                }
            }
            return DefWindowProcW(hWnd, msg, wParam, lParam);
        }
        case WM_POINTERCAPTURECHANGED:
        case WM_POINTERLEAVE:
            if (self && self->capturing_pen_id != 0u) {
                const UINT32 pid = GET_POINTERID_WPARAM(wParam);
                if (msg == WM_POINTERCAPTURECHANGED || pid == self->capturing_pen_id) {
                    input::PenPointerEvent ev{};
                    ev.kind = input::PenPointerEvent::Kind::Cancel;
                    ev.pointer_id = self->capturing_pen_id;
                    self->pen_events.push_back(ev);
                    self->capturing_pen_id = 0u;
                }
            }
            return DefWindowProcW(hWnd, msg, wParam, lParam);
        case WM_SIZE:
            if (self) {
                const uint32_t w = LOWORD(lParam);
                const uint32_t h = HIWORD(lParam);
                if (wParam == SIZE_MINIMIZED || w == 0u || h == 0u) {
                    self->minimized = true;
                    self->has_pending_win_resize = false;
                } else {
                    self->minimized = false;
                    self->pending_win_w = w;
                    self->pending_win_h = h;
                    self->has_pending_win_resize = true;
                }
            }
            return 0;
        case WM_CLOSE:
            if (self) {
                self->close_requested = true;
            }
            PostQuitMessage(0);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hWnd, msg, wParam, lParam);
        }
    }

    explicit Impl(const StudioHostOptions& options)
        : opt(options), vsync(options.vsync) {
        ImGui_ImplWin32_EnableDpiAwareness();

        hinstance = GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = &Impl::WndProc;
        wc.hInstance = hinstance;
        wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
        wc.lpszClassName = class_name;
        if (!RegisterClassExW(&wc)) {
            const DWORD err = GetLastError();
            if (err != ERROR_CLASS_ALREADY_EXISTS) {
                throw std::runtime_error("StudioHost: RegisterClassExW failed");
            }
        } else {
            owns_window_class = true;
        }

        const uint32_t init_w = std::max(1u, options.width);
        const uint32_t init_h = std::max(1u, options.height);
        RECT rc{0, 0, static_cast<LONG>(init_w), static_cast<LONG>(init_h)};
        AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);

        const DWORD style = WS_OVERLAPPEDWINDOW;
        hwnd = CreateWindowExW(
            0,
            class_name,
            options.title.c_str(),
            style,
            CW_USEDEFAULT,
            CW_USEDEFAULT,
            rc.right - rc.left,
            rc.bottom - rc.top,
            nullptr,
            nullptr,
            hinstance,
            this);
        if (!hwnd) {
            throw std::runtime_error("StudioHost: CreateWindowExW failed");
        }

        if (options.visible) {
            ShowWindow(hwnd, SW_SHOWDEFAULT);
            UpdateWindow(hwnd);
        }

        LARGE_INTEGER freq{}, now_qpc{};
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&now_qpc);
        qpc_freq = std::max<uint64_t>(1ull, static_cast<uint64_t>(freq.QuadPart));
        last_frame_qpc = static_cast<uint64_t>(now_qpc.QuadPart);
        space_nav.register_raw_input(hwnd);

        device = create_hw_device(options.enable_debug_layer, &debug_active);
        if (debug_active) {
            if (SUCCEEDED(device.As(&info_queue))) {
                info_queue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_CORRUPTION, FALSE);
                info_queue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR, FALSE);
            }
        }

        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        check_hr(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)), "CreateCommandQueue");

        check_hr(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");

        DXGI_SWAP_CHAIN_DESC1 sc_desc{};
        sc_desc.BufferCount = kFrameCount;
        sc_desc.Width = init_w;
        sc_desc.Height = init_h;
        sc_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sc_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sc_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        sc_desc.SampleDesc.Count = 1;
        sc_desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

        ComPtr<IDXGISwapChain1> sc1;
        check_hr(factory->CreateSwapChainForHwnd(queue.Get(), hwnd, &sc_desc, nullptr, nullptr, &sc1),
                 "CreateSwapChainForHwnd");
        factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
        check_hr(sc1.As(&swapchain), "SwapChain1->SwapChain3");
        check_hr(swapchain->SetMaximumFrameLatency(1), "SetMaximumFrameLatency");
        swapchain_waitable = swapchain->GetFrameLatencyWaitableObject();

        win_w = init_w;
        win_h = init_h;

        D3D12_DESCRIPTOR_HEAP_DESC rtv_desc{};
        rtv_desc.NumDescriptors = kFrameCount;
        rtv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        check_hr(device->CreateDescriptorHeap(&rtv_desc, IID_PPV_ARGS(&rtv_heap)), "CreateRTVHeap");
        rtv_stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        create_swapchain_targets();

        D3D12_DESCRIPTOR_HEAP_DESC srv_desc{};
        srv_desc.NumDescriptors = kSrvHeapCap;
        srv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        srv_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        check_hr(device->CreateDescriptorHeap(&srv_desc, IID_PPV_ARGS(&srv_heap)), "CreateImGuiSRVHeap");
        srv_stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

        // Slots 0..7 reserved for GPU viewport overlay compositor; slots 8..63 managed for ImGui.
        free_srv_slots.reserve(kSrvHeapCap - kReservedHostSlots);
        for (UINT s = kSrvHeapCap - 1; s >= kReservedHostSlots; --s) {
            free_srv_slots.push_back(s);
        }

        for (UINT i = 0; i < kFrameCount; ++i) {
            check_hr(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&frames[i].allocator)),
                     "CreateFrameAllocator");
            check_hr(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                               frames[i].allocator.Get(), nullptr,
                                               IID_PPV_ARGS(&frames[i].cmd_list)),
                     "CreateFrameCmdList");
            check_hr(frames[i].cmd_list->Close(), "Close(FrameCmdList init)");
        }

        check_hr(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "CreateFence");
        fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!fence_event) {
            throw std::runtime_error("StudioHost: CreateEventW failed");
        }

        init_overlay_pipeline();

        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.IniFilename = nullptr; // Avoid stray imgui.ini writes into working root.
        std::error_code f_ec;
        static std::vector<ImWchar> s_studio_glyph_ranges;
        if (s_studio_glyph_ranges.empty()) {
            ImVector<ImWchar> tmp_ranges;
            ImFontGlyphRangesBuilder gb;
            gb.AddRanges(io.Fonts->GetGlyphRangesCyrillic());
            gb.AddText(
                "\xE2\x80\x94\xE2\x80\x93\xE2\x80\xA6\xE2\x80\xA2"
                "\xE2\x86\x90\xE2\x86\x91\xE2\x86\x92\xE2\x86\x93"
                "\xC2\xB0\xC2\xB7\xC3\x97\xC2\xB1\xE2\x84\x96");
            gb.BuildRanges(&tmp_ranges);
            s_studio_glyph_ranges.assign(tmp_ranges.Data, tmp_ranges.Data + tmp_ranges.Size);
        }
        const ImWchar* glyph_ptr = s_studio_glyph_ranges.empty()
                                       ? io.Fonts->GetGlyphRangesCyrillic()
                                       : s_studio_glyph_ranges.data();
        if (std::filesystem::exists("C:\\Windows\\Fonts\\segoeui.ttf", f_ec)) {
            io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 15.5f, nullptr, glyph_ptr);
        } else if (std::filesystem::exists("C:\\Windows\\Fonts\\arial.ttf", f_ec)) {
            io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\arial.ttf", 15.0f, nullptr, glyph_ptr);
        } else {
            io.Fonts->AddFontDefault();
        }
        ImGui::StyleColorsDark();

        if (!ImGui_ImplWin32_Init(hwnd)) {
            throw std::runtime_error("StudioHost: ImGui_ImplWin32_Init failed");
        }

        ImGui_ImplDX12_InitInfo dx12_info{};
        dx12_info.Device = device.Get();
        dx12_info.CommandQueue = queue.Get();
        dx12_info.NumFramesInFlight = static_cast<int>(kFrameCount);
        dx12_info.RTVFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
        dx12_info.DSVFormat = DXGI_FORMAT_UNKNOWN;
        dx12_info.UserData = this;
        dx12_info.SrvDescriptorHeap = srv_heap.Get();
        dx12_info.SrvDescriptorAllocFn = &Impl::srv_alloc_cb;
        dx12_info.SrvDescriptorFreeFn = &Impl::srv_free_cb;
        if (!ImGui_ImplDX12_Init(&dx12_info)) {
            throw std::runtime_error("StudioHost: ImGui_ImplDX12_Init failed");
        }

        sdf_engine::Engine::CreateParams ep{};
        ep.initial_width = std::max(64u, init_w / 2u);
        ep.initial_height = std::max(64u, init_h / 2u);
        ep.d3d12_device = device.Get();
        ep.d3d12_queue = queue.Get();
        ep.dxgi_swapchain = nullptr;
        ep.non_blocking_frames = true;
        ep.wait_on_edit_sync = false;
        ep.max_bake_per_frame = 1536u;
        ep.evict_target_free_slots = 4096u;
        ep.coarse_domain_pad_mm = 96.0f;
        ep.max_object_size = 4000.0f;
        ep.max_groups = 2048u;
        engine = std::make_unique<sdf_engine::Engine>(ep);
    }

    ~Impl() {
        try {
            if (engine) engine->wait_idle();
            if (thumb_engine) thumb_engine->wait_idle();
            wait_app_gpu_idle();
        } catch (...) {
        }

        thumb_engine.reset();
        retired_thumb_uploads.clear();
        for (auto& tp : thumb_pages) tp.tex.Reset();
        thumb_cmd.Reset();
        thumb_alloc.Reset();
        engine.reset();
        ImGui_ImplDX12_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();

        if (swapchain_waitable) {
            CloseHandle(swapchain_waitable);
            swapchain_waitable = nullptr;
        }
        if (fence_event) {
            CloseHandle(fence_event);
            fence_event = nullptr;
        }
        capture_rb.Reset();
        vp_composite_tex.Reset();
        for (UINT fi = 0; fi < kFrameCount; ++fi) {
            if (overlay_cbs[fi] && overlay_cb_mapped[fi]) {
                overlay_cbs[fi]->Unmap(0, nullptr);
                overlay_cb_mapped[fi] = nullptr;
            }
            overlay_cbs[fi].Reset();
        }
        for (auto& rt : ref_textures) rt.Reset();
        icon_atlas_tex.Reset();
        overlay_pso.Reset();
        overlay_root.Reset();
        release_swapchain_targets();
        for (auto& f : frames) {
            f.cmd_list.Reset();
            f.allocator.Reset();
        }
        fence.Reset();
        srv_heap.Reset();
        rtv_heap.Reset();
        swapchain.Reset();
        factory.Reset();
        queue.Reset();
        info_queue.Reset();
        device.Reset();

        if (hwnd) {
            DestroyWindow(hwnd);
            hwnd = nullptr;
        }
        if (owns_window_class) {
            UnregisterClassW(class_name, hinstance);
        }
    }
};

StudioHost::StudioHost(const StudioHostOptions& options)
    : impl_(std::make_unique<Impl>(options)) {}

StudioHost::~StudioHost() = default;

bool StudioHost::poll_events() {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) {
            impl_->close_requested = true;
            return false;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return !impl_->close_requested;
}

void StudioHost::request_close() {
    impl_->close_requested = true;
}

bool StudioHost::begin_ui_frame() {
    LARGE_INTEGER now_qpc{};
    QueryPerformanceCounter(&now_qpc);
    const uint64_t cur = static_cast<uint64_t>(now_qpc.QuadPart);
    if (impl_->last_frame_qpc != 0ull && cur >= impl_->last_frame_qpc) {
        const double raw_dt = static_cast<double>(cur - impl_->last_frame_qpc) / static_cast<double>(impl_->qpc_freq);
        impl_->last_dt_sec = std::clamp(static_cast<float>(raw_dt), 0.0005f, 0.1f);
    }
    impl_->last_frame_qpc = cur;

    if (impl_->has_pending_win_resize) {
        const uint32_t w = impl_->pending_win_w;
        const uint32_t h = impl_->pending_win_h;
        impl_->has_pending_win_resize = false;
        impl_->apply_swapchain_resize(w, h);
    }

    if (impl_->minimized || impl_->win_w == 0u || impl_->win_h == 0u) {
        return false;
    }

    ImGui_ImplDX12_NewFrame();
    ImGui_ImplWin32_NewFrame();
    if (impl_->use_test_mouse) {
        ImGui::GetIO().AddMousePosEvent(impl_->test_mouse_x, impl_->test_mouse_y);
    }
    if (impl_->use_test_mods) {
        auto& mio = ImGui::GetIO();
        mio.AddKeyEvent(ImGuiMod_Ctrl, impl_->test_mod_ctrl);
        mio.AddKeyEvent(ImGuiMod_Shift, impl_->test_mod_shift);
        mio.AddKeyEvent(ImGuiMod_Alt, impl_->test_mod_alt);
    }
    ImGui::NewFrame();
    impl_->ui_frame_open = true;
    return true;
}

ImTextureID StudioHost::ensure_viewport_rendered(uint32_t viewport_w, uint32_t viewport_h,
                                                 bool allow_resize_now, bool force_render) {
    if (viewport_w == 0u || viewport_h == 0u || impl_->engine->edit_count() == 0u) {
        return 0;
    }

    const uint32_t req_w = std::clamp(viewport_w, 16u, 4096u);
    const uint32_t req_h = std::clamp(viewport_h, 16u, 4096u);
    const bool size_differs = (req_w != impl_->active_vp_w || req_h != impl_->active_vp_h);
    const auto st = impl_->engine->stats();

    const bool active_trigger = force_render || (impl_->bound_srv_gen == 0ull) ||
                                impl_->engine->has_pending_edits() ||
                                (size_differs && (allow_resize_now || impl_->active_vp_w == 0u));
    bool need_render = active_trigger;
    if (active_trigger) {
        impl_->idle_stream_frames = 0u;
        impl_->stalled_stream_polls = 0u;
        impl_->last_stream_free_slots = st.free_slots;
    } else if (impl_->idle_stream_frames < 96u && impl_->stalled_stream_polls < 12u) {
        if (st.accepted_bakes > 0u || st.free_slots != impl_->last_stream_free_slots) {
            impl_->stalled_stream_polls = 0u;
            impl_->last_stream_free_slots = st.free_slots;
        }
        if ((st.has_pending != 0u || st.accepted_bakes != 0u) && st.in_flight_renders < 2u) {
            need_render = true;
            ++impl_->idle_stream_frames;
            if (st.accepted_bakes == 0u && st.raw_requests == 0u && st.in_flight_renders == 0u) {
                ++impl_->stalled_stream_polls;
            }
        }
    }

    uint32_t target_w = (impl_->active_vp_w > 0u) ? impl_->active_vp_w : req_w;
    uint32_t target_h = (impl_->active_vp_h > 0u) ? impl_->active_vp_h : req_h;

    if (size_differs && (allow_resize_now || impl_->active_vp_w == 0u)) {
        // Ensure no previous ImGui draw list is still sampling old frame_tex before resize().
        impl_->wait_app_gpu_idle();
        impl_->engine->wait_idle();
        target_w = req_w;
        target_h = req_h;
        impl_->active_vp_w = target_w;
        impl_->active_vp_h = target_h;
        ++impl_->viewport_resize_count;
        need_render = true;
    }

    if (need_render && target_w > 0u && target_h > 0u) {
        impl_->engine->render(target_w, target_h);
    }

    ID3D12Resource* out_tex = static_cast<ID3D12Resource*>(impl_->engine->d3d12_output_texture());
    ID3D12Resource* diag_res = static_cast<ID3D12Resource*>(impl_->engine->d3d12_diag_buffer());
    const uint64_t cur_gen = impl_->engine->output_generation();
    if (!out_tex) return 0;

    if (cur_gen != impl_->bound_srv_gen || impl_->vp_comp_w != target_w || impl_->vp_comp_h != target_h) {
        impl_->wait_app_gpu_idle();
        impl_->ensure_composite_target(target_w, target_h);

        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels = 1;
        impl_->device->CreateShaderResourceView(out_tex, &srv, impl_->cpu_slot(1));

        if (diag_res) {
            D3D12_SHADER_RESOURCE_VIEW_DESC dsrv{};
            dsrv.Format = DXGI_FORMAT_R32_TYPELESS;
            dsrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            dsrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            dsrv.Buffer.FirstElement = 0;
            dsrv.Buffer.NumElements = std::max(1u, target_w * target_h * 4u);
            dsrv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
            impl_->device->CreateShaderResourceView(diag_res, &dsrv, impl_->cpu_slot(2));
        }
        impl_->bound_srv_gen = cur_gen;
    }

    return static_cast<ImTextureID>(impl_->viewport_srv_gpu().ptr);
}

ImTextureID StudioHost::icon_atlas_texture_id() const noexcept {
    if (!impl_ || !impl_->icon_atlas_tex) return 0;
    return static_cast<ImTextureID>(impl_->gpu_slot(7u).ptr);
}

void StudioHost::end_ui_frame_and_present(
    const std::function<void(const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h)>& capture_cb) {
    if (!impl_->ui_frame_open) return;
    impl_->ui_frame_open = false;

    ImGui::Render();

    if (impl_->minimized || impl_->win_w == 0u || impl_->win_h == 0u) {
        return;
    }

    WaitForSingleObject(impl_->swapchain_waitable, INFINITE);
    const UINT back_idx = impl_->swapchain->GetCurrentBackBufferIndex();
    auto& slot = impl_->frames[back_idx];
    impl_->wait_slot_fence(slot.fence_val);

    check_hr(slot.allocator->Reset(), "FrameAllocator::Reset");
    check_hr(slot.cmd_list->Reset(slot.allocator.Get(), nullptr), "FrameCmdList::Reset");

    auto* cmd = slot.cmd_list.Get();
    const uint32_t ren_w = impl_->engine->last_rendered_width();
    const uint32_t ren_h = impl_->engine->last_rendered_height();
    const bool can_compose = impl_->overlay_pso && impl_->vp_composite_tex &&
                             impl_->engine->d3d12_output_texture() != nullptr &&
                             impl_->engine->d3d12_diag_buffer() != nullptr &&
                             ren_w > 0u && ren_h > 0u &&
                             ren_w == impl_->vp_comp_w && ren_h == impl_->vp_comp_h &&
                             impl_->overlay_cb_mapped[back_idx] != nullptr;

    ID3D12DescriptorHeap* heaps[] = {impl_->srv_heap.Get()};
    if (can_compose) {
        impl_->engine->transition_output_for_ui_read(cmd);
        impl_->engine->transition_diag_for_ui_read(cmd);
        transition_res(cmd, impl_->vp_composite_tex.Get(), impl_->vp_comp_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        impl_->vp_comp_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

        const auto rc = impl_->engine->last_rendered_camera();
        const auto& op = impl_->overlay_params;
        StudioOverlayCB cb{};
        cb.frame.width = ren_w;
        cb.frame.height = ren_h;
        cb.frame.orthoMode = rc.ortho ? 1u : 0u;
        cb.frame.eyeX = rc.eye[0]; cb.frame.eyeY = rc.eye[1]; cb.frame.eyeZ = rc.eye[2];
        cb.frame.nearT = rc.near_t;
        cb.frame.rightX = rc.right[0]; cb.frame.rightY = rc.right[1]; cb.frame.rightZ = rc.right[2];
        cb.frame.farT = rc.far_t;
        cb.frame.upX = rc.up[0]; cb.frame.upY = rc.up[1]; cb.frame.upZ = rc.up[2];
        cb.frame.projScaleX = rc.proj_scale_x;
        cb.frame.forwardX = rc.forward[0]; cb.frame.forwardY = rc.forward[1]; cb.frame.forwardZ = rc.forward[2];
        cb.frame.projScaleY = rc.proj_scale_y;

        cb.overlayFlags = (op.show_grid ? 1u : 0u) |
                          (op.show_brush_ring ? 2u : 0u) |
                          (op.show_gizmo_guides ? 4u : 0u) |
                          (op.show_wireframe ? 8u : 0u) |
                          ((op.show_mirror_planes && op.mirror_mask != 0u) ? 16u : 0u) |
                          (op.pen_sub_mode ? 32u : 0u) |
                          (op.pen_paint_mode ? 64u : 0u) |
                          (op.pen_allow_air ? 128u : 0u);
        cb.gridMinorMm = op.grid_minor_mm;
        cb.gridMajorMm = op.grid_major_mm;
        cb.gridRadiusMm = op.grid_radius_mm;
        cb.mousePx = op.mouse_px;
        cb.mousePy = op.mouse_py;
        cb.brushRadiusMm = op.brush_radius_mm;
        cb.brushColorRGBA = uint32_t(op.brush_rgba[0]) | (uint32_t(op.brush_rgba[1]) << 8) |
                            (uint32_t(op.brush_rgba[2]) << 16) | (uint32_t(op.brush_rgba[3]) << 24);
        cb.gizmoOriginAndScale[0] = op.gizmo_origin_world[0];
        cb.gizmoOriginAndScale[1] = op.gizmo_origin_world[1];
        cb.gizmoOriginAndScale[2] = op.gizmo_origin_world[2];
        cb.gizmoOriginAndScale[3] = op.gizmo_scale_mm;
        cb.gizmoAxisX[0] = op.gizmo_axis_x[0]; cb.gizmoAxisX[1] = op.gizmo_axis_x[1]; cb.gizmoAxisX[2] = op.gizmo_axis_x[2];
        cb.gizmoAxisY[0] = op.gizmo_axis_y[0]; cb.gizmoAxisY[1] = op.gizmo_axis_y[1]; cb.gizmoAxisY[2] = op.gizmo_axis_y[2];
        cb.gizmoAxisZ[0] = op.gizmo_axis_z[0]; cb.gizmoAxisZ[1] = op.gizmo_axis_z[1]; cb.gizmoAxisZ[2] = op.gizmo_axis_z[2];
        for (size_t pi = 0; pi < 3u; ++pi) {
            const auto& rp = op.ref_planes[pi];
            auto& dst_rp = cb.refPlanes[pi];
            dst_rp.enabled = rp.enabled ? 1u : 0u;
            dst_rp.centerAndHalfW[0] = rp.center_world[0];
            dst_rp.centerAndHalfW[1] = rp.center_world[1];
            dst_rp.centerAndHalfW[2] = rp.center_world[2];
            dst_rp.centerAndHalfW[3] = rp.half_w_mm;
            dst_rp.rightAndHalfH[0] = rp.right_world[0];
            dst_rp.rightAndHalfH[1] = rp.right_world[1];
            dst_rp.rightAndHalfH[2] = rp.right_world[2];
            dst_rp.rightAndHalfH[3] = rp.half_h_mm;
            dst_rp.upAndFrontA[0] = rp.up_world[0];
            dst_rp.upAndFrontA[1] = rp.up_world[1];
            dst_rp.upAndFrontA[2] = rp.up_world[2];
            dst_rp.upAndFrontA[3] = rp.front_alpha;
            dst_rp.backAlpha = rp.back_alpha;
        }
        cb.mirrorOriginAndExtent[0] = op.mirror_origin_world[0];
        cb.mirrorOriginAndExtent[1] = op.mirror_origin_world[1];
        cb.mirrorOriginAndExtent[2] = op.mirror_origin_world[2];
        cb.mirrorOriginAndExtent[3] = op.mirror_extent_mm;
        cb.mirrorAxisX[0] = op.mirror_axis_x[0];
        cb.mirrorAxisX[1] = op.mirror_axis_x[1];
        cb.mirrorAxisX[2] = op.mirror_axis_x[2];
        cb.mirrorAxisX[3] = ((op.mirror_mask & 1u) != 0u) ? 1.0f : 0.0f;
        cb.mirrorAxisY[0] = op.mirror_axis_y[0];
        cb.mirrorAxisY[1] = op.mirror_axis_y[1];
        cb.mirrorAxisY[2] = op.mirror_axis_y[2];
        cb.mirrorAxisY[3] = ((op.mirror_mask & 2u) != 0u) ? 1.0f : 0.0f;
        cb.mirrorAxisZ[0] = op.mirror_axis_z[0];
        cb.mirrorAxisZ[1] = op.mirror_axis_z[1];
        cb.mirrorAxisZ[2] = op.mirror_axis_z[2];
        cb.mirrorAxisZ[3] = ((op.mirror_mask & 4u) != 0u) ? 1.0f : 0.0f;
        std::memcpy(impl_->overlay_cb_mapped[back_idx], &cb, sizeof(cb));

        cmd->SetDescriptorHeaps(1, heaps);
        cmd->SetComputeRootSignature(impl_->overlay_root.Get());
        cmd->SetPipelineState(impl_->overlay_pso.Get());
        cmd->SetComputeRootDescriptorTable(0, impl_->gpu_slot(1));
        cmd->SetComputeRootDescriptorTable(1, impl_->gpu_slot(6));
        cmd->SetComputeRootConstantBufferView(2, impl_->overlay_cbs[back_idx]->GetGPUVirtualAddress());
        cmd->Dispatch((ren_w + 7u) / 8u, (ren_h + 7u) / 8u, 1u);

        D3D12_RESOURCE_BARRIER ub{};
        ub.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        ub.UAV.pResource = impl_->vp_composite_tex.Get();
        cmd->ResourceBarrier(1, &ub);
        transition_res(cmd, impl_->vp_composite_tex.Get(),
                       D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        impl_->vp_comp_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    } else if (impl_->engine->d3d12_output_texture() != nullptr) {
        impl_->engine->transition_output_for_ui_read(cmd);
    }

    transition_res(cmd, slot.backbuffer.Get(),
                   D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const float clear_col[4]{0.08f, 0.09f, 0.11f, 1.0f};
    cmd->ClearRenderTargetView(slot.rtv, clear_col, 0, nullptr);
    cmd->OMSetRenderTargets(1, &slot.rtv, FALSE, nullptr);

    cmd->SetDescriptorHeaps(1, heaps);
    cmd->SetDescriptorHeaps(1, heaps);
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), cmd);

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT num_rows = 0;
    UINT64 row_bytes = 0;
    UINT64 total_bytes = 0;
    if (capture_cb) {
        const auto bb_desc = slot.backbuffer->GetDesc();
        impl_->device->GetCopyableFootprints(&bb_desc, 0, 1, 0, &fp, &num_rows, &row_bytes, &total_bytes);
        if (!impl_->capture_rb || impl_->capture_rb_cap < total_bytes) {
            impl_->wait_app_gpu_idle();
            D3D12_HEAP_PROPERTIES hp{};
            hp.Type = D3D12_HEAP_TYPE_READBACK;
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            rd.Width = total_bytes;
            rd.Height = 1;
            rd.DepthOrArraySize = 1;
            rd.MipLevels = 1;
            rd.SampleDesc.Count = 1;
            rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            check_hr(impl_->device->CreateCommittedResource(
                         &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST,
                         nullptr, IID_PPV_ARGS(&impl_->capture_rb)),
                     "CreateCaptureReadback");
            impl_->capture_rb_cap = static_cast<size_t>(total_bytes);
        }
        transition_res(cmd, slot.backbuffer.Get(),
                       D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION src{slot.backbuffer.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        D3D12_TEXTURE_COPY_LOCATION dst{impl_->capture_rb.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, fp};
        cmd->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        transition_res(cmd, slot.backbuffer.Get(),
                       D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
    } else {
        transition_res(cmd, slot.backbuffer.Get(),
                       D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
    }

    check_hr(cmd->Close(), "FrameCmdList::Close");
    ID3D12CommandList* lists[] = {cmd};
    impl_->queue->ExecuteCommandLists(1, lists);
    check_hr(impl_->swapchain->Present(impl_->vsync ? 1u : 0u, 0u), "SwapChain::Present");

    check_hr(impl_->queue->Signal(impl_->fence.Get(), ++impl_->fence_value), "Queue::Signal(frame)");
    slot.fence_val = impl_->fence_value;

    if (capture_cb && impl_->capture_rb) {
        impl_->wait_slot_fence(slot.fence_val);
        void* mapped = nullptr;
        const D3D12_RANGE range{0, static_cast<SIZE_T>(total_bytes)};
        check_hr(impl_->capture_rb->Map(0, &range, &mapped), "Map(capture_rb)");
        const uint32_t w = impl_->win_w;
        const uint32_t h = impl_->win_h;
        std::vector<uint8_t> rgba(size_t(w) * h * 4u);
        const auto* src_bytes = static_cast<const uint8_t*>(mapped);
        for (uint32_t y = 0; y < h; ++y) {
            std::memcpy(rgba.data() + size_t(y) * w * 4u,
                        src_bytes + size_t(y) * fp.Footprint.RowPitch,
                        size_t(w) * 4u);
        }
        const D3D12_RANGE empty{0, 0};
        impl_->capture_rb->Unmap(0, &empty);
        capture_cb(rgba, w, h);
    }
}

void StudioHost::wait_gpu_idle() {
    if (impl_->engine) impl_->engine->wait_idle();
    impl_->wait_app_gpu_idle();
}

void StudioHost::handle_window_resize(uint32_t new_w, uint32_t new_h) {
    impl_->apply_swapchain_resize(new_w, new_h);
}

sdf_engine::Engine& StudioHost::engine() noexcept { return *impl_->engine; }
const sdf_engine::Engine& StudioHost::engine() const noexcept { return *impl_->engine; }

uint32_t StudioHost::window_width() const noexcept { return impl_->win_w; }
uint32_t StudioHost::window_height() const noexcept { return impl_->win_h; }
bool StudioHost::is_minimized() const noexcept { return impl_->minimized; }
bool StudioHost::vsync() const noexcept { return impl_->vsync; }
void StudioHost::set_vsync(bool enabled) noexcept { impl_->vsync = enabled; }

uint32_t StudioHost::active_viewport_width() const noexcept { return impl_->active_vp_w; }
uint32_t StudioHost::active_viewport_height() const noexcept { return impl_->active_vp_h; }
uint32_t StudioHost::srv_heap_capacity() const noexcept { return kSrvHeapCap; }
uint64_t StudioHost::bound_srv_generation() const noexcept { return impl_->bound_srv_gen; }
uint64_t StudioHost::viewport_resize_count() const noexcept { return impl_->viewport_resize_count; }

bool StudioHost::debug_layer_active() const noexcept { return impl_->debug_active; }

uint64_t StudioHost::debug_error_and_warning_count() const {
    if (!impl_->info_queue) return 0ull;
    uint64_t bad = 0ull;
    const UINT64 n = impl_->info_queue->GetNumStoredMessagesAllowedByRetrievalFilter();
    for (UINT64 i = 0; i < n; ++i) {
        SIZE_T msg_len = 0;
        impl_->info_queue->GetMessage(i, nullptr, &msg_len);
        if (msg_len == 0) continue;
        std::vector<uint8_t> mem(msg_len);
        auto* m = reinterpret_cast<D3D12_MESSAGE*>(mem.data());
        if (SUCCEEDED(impl_->info_queue->GetMessage(i, m, &msg_len))) {
            if (m->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION ||
                m->Severity == D3D12_MESSAGE_SEVERITY_ERROR ||
                m->Severity == D3D12_MESSAGE_SEVERITY_WARNING) {
                ++bad;
            }
        }
    }
    return bad;
}

std::vector<std::string> StudioHost::drain_debug_messages() {
    std::vector<std::string> out;
    if (!impl_->info_queue) return out;
    const UINT64 n = impl_->info_queue->GetNumStoredMessagesAllowedByRetrievalFilter();
    for (UINT64 i = 0; i < n; ++i) {
        SIZE_T msg_len = 0;
        impl_->info_queue->GetMessage(i, nullptr, &msg_len);
        if (msg_len == 0) continue;
        std::vector<uint8_t> mem(msg_len);
        auto* m = reinterpret_cast<D3D12_MESSAGE*>(mem.data());
        if (SUCCEEDED(impl_->info_queue->GetMessage(i, m, &msg_len))) {
            out.emplace_back(m->pDescription ? m->pDescription : "(null)");
        }
    }
    impl_->info_queue->ClearStoredMessages();
    return out;
}

void* StudioHost::hwnd() const noexcept { return impl_->hwnd; }

bool StudioHost::readback_viewport_rgba(std::vector<uint8_t>* out_rgba, uint32_t* out_w, uint32_t* out_h) {
    if (!out_rgba || !impl_->engine || impl_->active_vp_w == 0u || impl_->active_vp_h == 0u) return false;
    impl_->wait_app_gpu_idle();
    impl_->engine->readback_frame(out_rgba);
    if (out_w) *out_w = impl_->engine->output_width();
    if (out_h) *out_h = impl_->engine->output_height();
    return !out_rgba->empty();
}

input::SpaceNavHid& StudioHost::space_nav() noexcept { return impl_->space_nav; }

void StudioHost::set_pen_capture_predicate(std::function<bool(float client_x, float client_y)> pred) {
    impl_->pen_capture_pred = std::move(pred);
}

std::vector<input::PenPointerEvent> StudioHost::drain_pen_events() {
    std::vector<input::PenPointerEvent> out;
    out.swap(impl_->pen_events);
    return out;
}

bool StudioHost::window_focused() const noexcept { return impl_->window_focused; }
float StudioHost::last_delta_time_sec() const noexcept { return impl_->last_dt_sec; }

uint64_t StudioHost::qpc_now() const noexcept {
    LARGE_INTEGER qpc{};
    QueryPerformanceCounter(&qpc);
    return static_cast<uint64_t>(qpc.QuadPart);
}

uint64_t StudioHost::qpc_freq() const noexcept { return impl_->qpc_freq; }

void StudioHost::set_overlay_params(const StudioOverlayParams& params) noexcept {
    impl_->overlay_params = params;
}

const StudioOverlayParams& StudioHost::overlay_params() const noexcept {
    return impl_->overlay_params;
}

bool StudioHost::set_reference_plane_rgba(uint32_t slot_idx,
                                          uint32_t img_w,
                                          uint32_t img_h,
                                          std::span<const uint8_t> rgba,
                                          std::string* out_error) {
    if (slot_idx >= 3u) {
        if (out_error) *out_error = "Reference plane slot out of range [0..2]";
        return false;
    }
    if (img_w == 0u || img_h == 0u || rgba.size() < size_t(img_w) * img_h * 4u) {
        if (out_error) *out_error = "Invalid reference plane RGBA buffer size";
        return false;
    }
    impl_->upload_ref_texture(slot_idx, img_w, img_h, rgba.data());
    return true;
}

bool StudioHost::load_reference_plane_image(uint32_t slot_idx,
                                            const std::filesystem::path& path,
                                            uint32_t* out_img_w,
                                            uint32_t* out_img_h,
                                            std::string* out_error) {
    if (slot_idx >= 3u) {
        if (out_error) *out_error = "Reference plane slot out of range [0..2]";
        return false;
    }
    uint32_t w = 0u, h = 0u;
    std::vector<uint8_t> rgba;
    if (!load_png_rgba(path, w, h, rgba, out_error)) {
        return false;
    }
    if (out_img_w) *out_img_w = w;
    if (out_img_h) *out_img_h = h;
    return set_reference_plane_rgba(slot_idx, w, h, rgba, out_error);
}

bool StudioHost::load_png_rgba(const std::filesystem::path& path,
                               uint32_t& out_w,
                               uint32_t& out_h,
                               std::vector<uint8_t>& out_rgba,
                               std::string* out_error) {
    const HRESULT co_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool did_co_init = SUCCEEDED(co_hr);
    struct CoGuard {
        bool active = false;
        ~CoGuard() { if (active) CoUninitialize(); }
    } co_guard{did_co_init};

    ComPtr<IWICImagingFactory> wic;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
    if (FAILED(hr)) {
        if (out_error) *out_error = "CoCreateInstance(WICImagingFactory) failed";
        return false;
    }
    ComPtr<IWICBitmapDecoder> decoder;
    hr = wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder);
    if (FAILED(hr)) {
        if (out_error) *out_error = "WIC failed to open image: " + path.string();
        return false;
    }
    ComPtr<IWICBitmapFrameDecode> frame;
    hr = decoder->GetFrame(0, &frame);
    if (FAILED(hr)) {
        if (out_error) *out_error = "WIC failed to read image frame 0";
        return false;
    }
    UINT w = 0, h = 0;
    frame->GetSize(&w, &h);
    if (w == 0u || h == 0u || w > 8192u || h > 8192u) {
        if (out_error) *out_error = "Unsupported image dimensions";
        return false;
    }
    ComPtr<IWICFormatConverter> conv;
    hr = wic->CreateFormatConverter(&conv);
    if (FAILED(hr) || FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA,
                                              WICBitmapDitherTypeNone, nullptr, 0.0,
                                              WICBitmapPaletteTypeCustom))) {
        if (out_error) *out_error = "WIC failed to convert pixel format to 32bppRGBA";
        return false;
    }
    out_rgba.resize(size_t(w) * h * 4u);
    hr = conv->CopyPixels(nullptr, w * 4u, static_cast<UINT>(out_rgba.size()), out_rgba.data());
    if (FAILED(hr)) {
        if (out_error) *out_error = "WIC CopyPixels failed";
        return false;
    }
    out_w = w;
    out_h = h;
    return true;
}

bool StudioHost::save_png_rgba(const std::filesystem::path& path,
                               uint32_t w,
                               uint32_t h,
                               std::span<const uint8_t> rgba,
                               std::string* out_error) {
    if (w == 0u || h == 0u || rgba.size() < size_t(w) * h * 4u) {
        if (out_error) *out_error = "Invalid PNG image buffer";
        return false;
    }
    std::error_code ec;
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);

    const HRESULT co_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool did_co_init = SUCCEEDED(co_hr);
    struct CoGuard {
        bool active = false;
        ~CoGuard() { if (active) CoUninitialize(); }
    } co_guard{did_co_init};

    ComPtr<IWICImagingFactory> wic;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
    if (FAILED(hr)) {
        if (out_error) *out_error = "CoCreateInstance(WICImagingFactory) failed";
        return false;
    }
    ComPtr<IWICStream> stream;
    hr = wic->CreateStream(&stream);
    if (FAILED(hr) || FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) {
        if (out_error) *out_error = "WIC failed to open PNG for writing: " + path.string();
        return false;
    }
    ComPtr<IWICBitmapEncoder> enc;
    hr = wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc);
    if (FAILED(hr) || FAILED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache))) {
        if (out_error) *out_error = "WIC CreateEncoder(PNG) failed";
        return false;
    }
    ComPtr<IWICBitmapFrameEncode> frame;
    hr = enc->CreateNewFrame(&frame, nullptr);
    if (FAILED(hr) || FAILED(frame->Initialize(nullptr)) || FAILED(frame->SetSize(w, h))) {
        if (out_error) *out_error = "WIC PNG CreateNewFrame failed";
        return false;
    }
    WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA;
    hr = frame->SetPixelFormat(&pf);
    if (FAILED(hr)) {
        if (out_error) *out_error = "WIC PNG SetPixelFormat failed";
        return false;
    }
    std::vector<uint8_t> bgra(size_t(w) * h * 4u);
    for (size_t i = 0; i < size_t(w) * h; ++i) {
        bgra[i * 4u + 0u] = rgba[i * 4u + 2u];
        bgra[i * 4u + 1u] = rgba[i * 4u + 1u];
        bgra[i * 4u + 2u] = rgba[i * 4u + 0u];
        bgra[i * 4u + 3u] = rgba[i * 4u + 3u];
    }
    hr = frame->WritePixels(h, w * 4u, static_cast<UINT>(bgra.size()), bgra.data());
    if (FAILED(hr) || FAILED(frame->Commit()) || FAILED(enc->Commit())) {
        if (out_error) *out_error = "WIC PNG Commit failed";
        return false;
    }
    return true;
}

bool StudioHost::acquire_kitbash_thumb_slot(uint32_t cell_index,
                                            ImTextureID* out_tex_id,
                                            std::array<float, 4>* out_uv01) {
    const uint32_t page = cell_index / Impl::kThumbPerPage;
    if (!impl_->ensure_thumb_page(page)) return false;
    const uint32_t local = cell_index % Impl::kThumbPerPage;
    const uint32_t cx = local % Impl::kThumbGridCols;
    const uint32_t cy = local / Impl::kThumbGridCols;
    const float inv = 1.0f / float(Impl::kThumbAtlasDim);
    const float x0 = float(cx * Impl::kThumbCellDim) + 1.0f;
    const float y0 = float(cy * Impl::kThumbCellDim) + 1.0f;
    const float x1 = float((cx + 1u) * Impl::kThumbCellDim) - 1.0f;
    const float y1 = float((cy + 1u) * Impl::kThumbCellDim) - 1.0f;
    if (out_tex_id) *out_tex_id = static_cast<ImTextureID>(impl_->gpu_slot(8u + page).ptr);
    if (out_uv01) *out_uv01 = {x0 * inv, y0 * inv, x1 * inv, y1 * inv};
    return true;
}

bool StudioHost::upload_kitbash_thumb_rgba(uint32_t cell_index,
                                           uint32_t w,
                                           uint32_t h,
                                           const uint8_t* rgba) {
    if (!rgba || w == 0u || h == 0u) return false;
    const uint32_t page = cell_index / Impl::kThumbPerPage;
    if (!impl_->ensure_thumb_page(page)) return false;
    auto& pg = impl_->thumb_pages[page];
    const uint32_t local = cell_index % Impl::kThumbPerPage;
    const uint32_t cx = local % Impl::kThumbGridCols;
    const uint32_t cy = local / Impl::kThumbGridCols;
    const uint32_t cw = std::min(w, Impl::kThumbCellDim);
    const uint32_t ch = std::min(h, Impl::kThumbCellDim);

    D3D12_RESOURCE_DESC cdesc{};
    cdesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    cdesc.Width = cw;
    cdesc.Height = ch;
    cdesc.DepthOrArraySize = 1;
    cdesc.MipLevels = 1;
    cdesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    cdesc.SampleDesc.Count = 1;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT nrows = 0;
    UINT64 row_bytes = 0, total_bytes = 0;
    impl_->device->GetCopyableFootprints(&cdesc, 0, 1, 0, &fp, &nrows, &row_bytes, &total_bytes);

    D3D12_HEAP_PROPERTIES hp_up{};
    hp_up.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC ubd{};
    ubd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    ubd.Width = total_bytes;
    ubd.Height = 1;
    ubd.DepthOrArraySize = 1;
    ubd.MipLevels = 1;
    ubd.SampleDesc.Count = 1;
    ubd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> up;
    check_hr(impl_->device->CreateCommittedResource(&hp_up, D3D12_HEAP_FLAG_NONE, &ubd,
                                                    D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                    IID_PPV_ARGS(&up)),
             "ThumbCell::CreateUpload");

    void* mapped = nullptr;
    const D3D12_RANGE empty{0, 0};
    check_hr(up->Map(0, &empty, &mapped), "ThumbCell::Map");
    auto* dst = static_cast<uint8_t*>(mapped) + fp.Offset;
    for (uint32_t y = 0; y < ch; ++y) {
        std::memcpy(dst + size_t(y) * fp.Footprint.RowPitch, rgba + size_t(y) * w * 4u, size_t(cw) * 4u);
    }
    up->Unmap(0, nullptr);

    impl_->ensure_thumb_cmd();
    impl_->wait_slot_fence(impl_->thumb_cmd_fence);
    impl_->retired_thumb_uploads.clear();
    check_hr(impl_->thumb_alloc->Reset(), "ThumbCell::AllocReset");
    check_hr(impl_->thumb_cmd->Reset(impl_->thumb_alloc.Get(), nullptr), "ThumbCell::CmdReset");

    constexpr D3D12_RESOURCE_STATES kReadState =
        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    if (pg.state != D3D12_RESOURCE_STATE_COPY_DEST) {
        transition_res(impl_->thumb_cmd.Get(), pg.tex.Get(), pg.state, D3D12_RESOURCE_STATE_COPY_DEST);
        pg.state = D3D12_RESOURCE_STATE_COPY_DEST;
    }
    D3D12_TEXTURE_COPY_LOCATION dloc{pg.tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {0}};
    D3D12_TEXTURE_COPY_LOCATION sloc{up.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, fp};
    D3D12_BOX box{0, 0, 0, cw, ch, 1};
    impl_->thumb_cmd->CopyTextureRegion(&dloc, cx * Impl::kThumbCellDim, cy * Impl::kThumbCellDim, 0, &sloc, &box);
    transition_res(impl_->thumb_cmd.Get(), pg.tex.Get(), D3D12_RESOURCE_STATE_COPY_DEST, kReadState);
    pg.state = kReadState;
    check_hr(impl_->thumb_cmd->Close(), "ThumbCell::Close");
    ID3D12CommandList* lists[] = {impl_->thumb_cmd.Get()};
    impl_->queue->ExecuteCommandLists(1, lists);
    check_hr(impl_->queue->Signal(impl_->fence.Get(), ++impl_->fence_value), "ThumbCell::Signal");
    impl_->thumb_cmd_fence = impl_->fence_value;
    impl_->retired_thumb_uploads.push_back(std::move(up));
    return true;
}

bool StudioHost::render_scene_thumbnail_rgba(const sdf_engine::Engine::CompiledSceneInput& compiled_scene,
                                             const std::array<float, 3>& bounds_min,
                                             const std::array<float, 3>& bounds_max,
                                             std::vector<uint8_t>& out_rgba) {
    if (compiled_scene.world_edits.empty()) return false;
    if (!impl_->thumb_engine) {
        sdf_engine::Engine::CreateParams tp{};
        tp.initial_width = Impl::kThumbCellDim;
        tp.initial_height = Impl::kThumbCellDim;
        tp.max_bake_per_frame = 2048u;
        tp.evict_target_free_slots = 64u;
        tp.atlas_slot_shift_x = 4u;
        tp.atlas_slot_shift_y = 4u;
        tp.atlas_slot_count_z = 32u;
        tp.meta_pool_cap = 32768u;
        tp.hash_table_pow2 = 16u;
        tp.token_arena_words = 1048576u;
        tp.non_blocking_frames = true;
        tp.wait_on_edit_sync = false;
        tp.coarse_domain_pad_mm = 64.0f;
        tp.max_object_size = 2000.0f;
        tp.max_groups = 512u;
        tp.d3d12_device = impl_->device.Get();
        tp.d3d12_queue = impl_->queue.Get();
        impl_->thumb_engine = std::make_unique<sdf_engine::Engine>(tp);
    }

    auto res = impl_->thumb_engine->apply_compiled_scene(compiled_scene);
    if (!res.ok()) return false;
    impl_->thumb_engine->set_debug_view(sdf_engine::DebugView::Shaded);

    StudioCamera tcam;
    tcam.set_fov_deg(34.0f);
    tcam.focus_bounds(bounds_min, bounds_max);
    tcam.set_pose(tcam.target(), 0.72f, 0.42f, std::max(4.0f, tcam.distance_mm() * 0.86f));
    tcam.set_lod_scale(1.0f);
    impl_->thumb_engine->set_camera(tcam.to_camera_view(Impl::kThumbCellDim, Impl::kThumbCellDim));
    impl_->thumb_engine->converge(Impl::kThumbCellDim, Impl::kThumbCellDim, 18u);
    impl_->thumb_engine->wait_idle();
    impl_->thumb_engine->readback_frame(&out_rgba);
    return out_rgba.size() >= size_t(Impl::kThumbCellDim) * Impl::kThumbCellDim * 4u;
}

void StudioHost::set_test_mouse_pos(float client_x, float client_y) noexcept {
    impl_->use_test_mouse = true;
    impl_->test_mouse_x = client_x;
    impl_->test_mouse_y = client_y;
}

void StudioHost::clear_test_mouse_pos() noexcept {
    impl_->use_test_mouse = false;
}

void StudioHost::set_test_key_modifiers(bool ctrl, bool shift, bool alt) noexcept {
    impl_->use_test_mods = true;
    impl_->test_mod_ctrl = ctrl;
    impl_->test_mod_shift = shift;
    impl_->test_mod_alt = alt;
}

void StudioHost::clear_test_key_modifiers() noexcept {
    impl_->use_test_mods = false;
    impl_->test_mod_ctrl = false;
    impl_->test_mod_shift = false;
    impl_->test_mod_alt = false;
    if (ImGui::GetCurrentContext() != nullptr) {
        auto& mio = ImGui::GetIO();
        mio.AddKeyEvent(ImGuiMod_Ctrl, false);
        mio.AddKeyEvent(ImGuiMod_Shift, false);
        mio.AddKeyEvent(ImGuiMod_Alt, false);
        mio.KeyCtrl = false;
        mio.KeyShift = false;
        mio.KeyAlt = false;
    }
}

uint32_t StudioHost::map_scancode_to_win32_vk(uint32_t scancode) noexcept {
    switch (scancode & 0xFFu) {
    case 0x10u: return 'Q';
    case 0x11u: return 'W';
    case 0x12u: return 'E';
    case 0x13u: return 'R';
    case 0x15u: return 'Y';
    case 0x1Eu: return 'A';
    case 0x1Fu: return 'S';
    case 0x20u: return 'D';
    case 0x2Cu: return 'Z';
    case 0x2Du: return 'X';
    case 0x2Eu: return 'C';
    case 0x2Fu: return 'V';
    case 0x30u: return 'B';
    case 0x32u: return 'M';
    case 0x16u: return 'U';
    default: return 0u;
    }
}

} // namespace sdf_studio
