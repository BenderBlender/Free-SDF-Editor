#include "camera_frame_readback.h"
#include "bench_d3d12.h"
#include "../shaders/camera_render_layout.hlsli"
#include "../shaders/camera_event.hlsli"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <coroutine>
#include <cstdio>
#include <cstring>
#include <exception>
#include <limits>
#include <stdexcept>
#include <thread>
#include <utility>

using namespace bench_d3d12;

namespace {
using Clock = std::chrono::steady_clock;
constexpr uint32_t max_frame_groups = 8;
constexpr uint32_t matcap_size = 64;
static_assert(std::endian::native == std::endian::little);
static_assert(sizeof(CameraFrameRawRay) == camera_render_ray_bytes);

double elapsed(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

void phase(const char* name, Clock::time_point start) {
    // Flushed phase остаётся в журнале даже при TerminateProcess watchdog.
    std::fprintf(stderr, "CAMERA_FRAME_PHASE %s elapsed_ms=%.3f\n", name, elapsed(start));
    std::fflush(stderr);
}

struct CopyLayout {
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    size_t bytes = 0, row_bytes = 0, slice_pitch = 0;
};

CopyLayout copy_layout(ID3D12Device* device, const D3D12_RESOURCE_DESC& description,
                       uint32_t pixel_bytes, size_t cap) {
    CopyLayout result;
    UINT rows = 0;
    UINT64 row_bytes = 0, bytes = 0;
    device->GetCopyableFootprints(&description, 0, 1, 0, &result.footprint, &rows, &row_bytes, &bytes);
    const UINT64 row_pitch = result.footprint.Footprint.RowPitch;
    if (bytes == 0 || bytes > cap || rows != description.Height || rows == 0 ||
        row_bytes != description.Width * pixel_bytes || row_pitch < row_bytes ||
        result.footprint.Footprint.Depth != description.DepthOrArraySize)
        throw std::runtime_error("Invalid camera texture copy footprint");
    const UINT64 slice_pitch = row_pitch * rows;
    const UINT64 end = slice_pitch * (description.DepthOrArraySize - 1) + row_pitch * (rows - 1) + row_bytes;
    if (result.footprint.Offset > bytes || end > bytes - result.footprint.Offset)
        throw std::runtime_error("Camera copy footprint exceeds allocation");
    result.bytes = size_t(bytes); result.row_bytes = size_t(row_bytes); result.slice_pitch = size_t(slice_pitch);
    return result;
}

D3D12_TEXTURE_COPY_LOCATION placed(ID3D12Resource* buffer, const CopyLayout& layout) {
    D3D12_TEXTURE_COPY_LOCATION result{};
    result.pResource = buffer; result.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    result.PlacedFootprint = layout.footprint;
    return result;
}

D3D12_TEXTURE_COPY_LOCATION subresource(ID3D12Resource* texture) {
    D3D12_TEXTURE_COPY_LOCATION result{};
    result.pResource = texture; result.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    return result;
}

void upload_rows(ID3D12Resource* staging, const CopyLayout& layout, std::span<const std::byte> source,
                 uint32_t height, uint32_t depth) {
    if (source.size() != layout.row_bytes * height * depth)
        throw std::runtime_error("Camera texture source size mismatch");
    void* mapped = nullptr;
    const D3D12_RANGE no_read{0, 0};
    check(staging->Map(0, &no_read, &mapped), "Map(camera texture upload)");
    std::memset(mapped, 0, layout.bytes);
    auto* destination = static_cast<std::byte*>(mapped) + layout.footprint.Offset;
    for (size_t z = 0; z < depth; ++z)
        for (size_t y = 0; y < height; ++y)
            std::memcpy(destination + z * layout.slice_pitch + y * layout.footprint.Footprint.RowPitch,
                        source.data() + (z * height + y) * layout.row_bytes, layout.row_bytes);
    const D3D12_RANGE written{0, layout.bytes};
    staging->Unmap(0, &written);
}

void upload_tile_rays(ID3D12Resource* staging, std::span<const CameraFrameRawRay> rays,
                      std::span<const uint32_t, 13> display_words) {
    void* mapped = nullptr;
    const D3D12_RANGE no_read{0, 0};
    check(staging->Map(0, &no_read, &mapped), "Map(camera tile upload)");
    std::memcpy(mapped, rays.data(), rays.size_bytes());
    std::memcpy(static_cast<std::byte*>(mapped) + rays.size_bytes(),
                display_words.data(), display_words.size_bytes());
    const D3D12_RANGE written{0, rays.size_bytes() + display_words.size_bytes()};
    staging->Unmap(0, &written);
}

ComPtr<ID3D12RootSignature> frame_root(ID3D12Device* device, bool compact, bool continuation) {
    D3D12_DESCRIPTOR_RANGE textures{};
    textures.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    textures.NumDescriptors = 2; textures.BaseShaderRegister = 1;
    D3D12_ROOT_PARAMETER parameters[7]{};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[1].DescriptorTable = {1, &textures};
    parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    parameters[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[3].Constants.Num32BitValues = camera_render_constant_words;
    uint32_t count = 4;
    if (compact) {
        parameters[count].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        parameters[count++].Descriptor.ShaderRegister = 3;
    }
    if (continuation) {
        parameters[count].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        parameters[count++].Descriptor.ShaderRegister = 1;
        parameters[count].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        parameters[count].Constants.ShaderRegister = 1;
        parameters[count++].Constants.Num32BitValues = 1;
    }
    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxAnisotropy = 1;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    sampler.MinLOD = sampler.MaxLOD = 0;
    D3D12_ROOT_SIGNATURE_DESC description{};
    description.NumParameters = count; description.pParameters = parameters;
    description.NumStaticSamplers = 1; description.pStaticSamplers = &sampler;
    return create_root_signature(device, description);
}

ComPtr<ID3D12RootSignature> slab_root(ID3D12Device* device, bool classify) {
    D3D12_ROOT_PARAMETER parameters[4]{};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[2].Constants.Num32BitValues = classify ? 3 : 1;
    parameters[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    parameters[3].Descriptor.ShaderRegister = 1;
    D3D12_ROOT_SIGNATURE_DESC description{};
    description.NumParameters = classify ? 4 : 3;
    description.pParameters = parameters;
    return create_root_signature(device, description);
}

void format_support(ID3D12Device* device, DXGI_FORMAT format, uint32_t required) {
    D3D12_FEATURE_DATA_FORMAT_SUPPORT support{format};
    check(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support)),
          "CheckFeatureSupport(camera texture)");
    if ((support.Support1 & required) != required)
        throw std::runtime_error("Camera texture format lacks required shader support");
}

void validate_display(std::span<const uint32_t, 13> words, float spacing) {
    double value[13]{};
    for (size_t i = 0; i < 13; ++i) {
        const auto decoded = camera_event_decode(words[i]);
        if (!decoded.valid) throw std::runtime_error("Nonfinite camera display metadata");
        value[i] = decoded.value;
    }
    if (value[0] <= 0 || words[0] != std::bit_cast<uint32_t>(spacing))
        throw std::runtime_error("Camera display spacing differs from certified atlas");
    const double determinant = value[4] * (value[8] * value[12] - value[9] * value[11]) -
        value[5] * (value[7] * value[12] - value[9] * value[10]) +
        value[6] * (value[7] * value[11] - value[8] * value[10]);
    if (!std::isfinite(determinant) || determinant == 0)
        throw std::runtime_error("Degenerate camera display basis");
}
}

CameraFrameResult camera_frame_readback(BenchGpuBudget& budget,
    const sdf::PackedCameraScene& packed, std::span<const uint8_t> shader,
    std::span<const CameraFrameRawRay> rays, std::span<const uint32_t, 13> display_words,
    std::span<const uint8_t> matcap_rgba, uint32_t width, uint32_t height, uint32_t tau_power,
    CameraFrameFormat format, uint32_t tile_pixels, CameraSlabShaders slab) {
    return camera_frame_series(budget, packed, shader, rays, display_words, matcap_rgba,
        width, height, tau_power, format, tile_pixels, slab, 0);
}

namespace {
struct FrameRequest {
    BenchGpuBudget* budget = nullptr;
    std::span<const CameraFrameRawRay> rays;
    std::array<uint32_t, 13> display{};
};

// Suspend after a completed readback. The suspended stack owns the scene's
// D3D12 objects between user inputs, without a worker thread or an idle guard.
class FrameStream {
public:
    struct promise_type {
        CameraFrameResult* frame = nullptr;
        std::exception_ptr error;
        FrameStream get_return_object() {
            return FrameStream(std::coroutine_handle<promise_type>::from_promise(*this));
        }
        std::suspend_always initial_suspend() noexcept { return {}; }
        std::suspend_always final_suspend() noexcept { return {}; }
        std::suspend_always yield_value(CameraFrameResult& value) noexcept {
            frame = &value;
            return {};
        }
        void return_void() noexcept {}
        void unhandled_exception() noexcept { error = std::current_exception(); }
    };

    explicit FrameStream(std::coroutine_handle<promise_type> handle) : handle_(handle) {}
    FrameStream(const FrameStream&) = delete;
    FrameStream& operator=(FrameStream&& other) noexcept {
        std::swap(handle_, other.handle_);
        return *this;
    }
    ~FrameStream() { handle_.destroy(); }

    CameraFrameResult render() {
        if (handle_.done()) throw std::logic_error("Camera session has ended");
        handle_.resume();
        if (handle_.promise().error) std::rethrow_exception(handle_.promise().error);
        return std::move(*handle_.promise().frame);
    }
private:
    std::coroutine_handle<promise_type> handle_;
};

struct CameraPipelines {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pipeline, resume_pipeline;
    ComPtr<ID3D12RootSignature> classify_root, append_root;
    ComPtr<ID3D12PipelineState> classify_pipeline, append_pipeline;
};

CameraPipelines create_frame_pipelines(std::span<const uint8_t> shader, CameraSlabShaders slab,
                                       bool compact, bool continuation, Clock::time_point started) {
    phase("device_begin", started);
    auto device = hardware_device();
    require_double_precision(device.Get());
    format_support(device.Get(), DXGI_FORMAT_R16_SNORM,
        D3D12_FORMAT_SUPPORT1_TEXTURE3D | D3D12_FORMAT_SUPPORT1_SHADER_LOAD);
    format_support(device.Get(), DXGI_FORMAT_R8G8B8A8_UNORM,
        D3D12_FORMAT_SUPPORT1_TEXTURE2D | D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE);
    auto root = frame_root(device.Get(), compact, continuation);
    phase("pipeline_begin", started);
    auto pipeline = compute_pipeline(device.Get(), root.Get(), shader);
    ComPtr<ID3D12PipelineState> resume_pipeline;
    if (continuation) {
        phase("resume_pipeline_begin", started);
        resume_pipeline = compute_pipeline(device.Get(), root.Get(), slab.resume);
    }
    ComPtr<ID3D12RootSignature> classify_root, append_root;
    ComPtr<ID3D12PipelineState> classify_pipeline, append_pipeline;
    if (compact) {
        classify_root = slab_root(device.Get(), true);
        append_root = slab_root(device.Get(), false);
        classify_pipeline = compute_pipeline(device.Get(), classify_root.Get(), slab.classify);
        append_pipeline = compute_pipeline(device.Get(), append_root.Get(), slab.append);
    }
    phase("pipeline_ready", started);
    return {std::move(device), std::move(root), std::move(pipeline), std::move(resume_pipeline),
        std::move(classify_root), std::move(append_root), std::move(classify_pipeline),
        std::move(append_pipeline)};
}

FrameStream render_camera_frames(FrameRequest& request, CameraPipelines& pipelines,
    const sdf::PackedCameraScene& packed,
    std::span<const uint8_t> shader, std::span<const uint8_t> matcap_rgba,
    uint32_t width, uint32_t height, uint32_t tau_power, CameraFrameFormat format,
    uint32_t tile_pixels, CameraSlabShaders slab) {
    const auto& rays = request.rays;
    const std::span<const uint32_t, 13> display_words(request.display);
    const auto started = Clock::now();
    uint32_t frame_index = 0;
    auto announce_frame = [&] {
        std::fprintf(stderr, "CAMERA_FRAME_BEGIN index=%u phase_ms=%.3f\n", frame_index, elapsed(started));
        std::fflush(stderr);
    };
    announce_frame();
    const auto& snapshot = packed.snapshot();
    const auto scene = snapshot.scene();
    const auto metadata = packed.bytes();
    const auto extent = scene.atlas_extent();
    const auto raw = snapshot.raw_atlas();
    const uint64_t lanes = uint64_t(width) * height;
    const uint32_t stride = format == CameraFrameFormat::Viewport ? camera_viewport_words : camera_frame_words;
    const bool tiled = tile_pixels != 0;
    const bool compact = !slab.classify.empty();
    const bool continuation = !slab.resume.empty();
    if (compact != !slab.append.empty() || (compact && !tiled) ||
        (slab.wide_trace && !compact && !continuation) || (continuation && !slab.wide_trace))
        throw std::runtime_error("Incomplete slab pipeline or missing tile size");
    const size_t packet_bytes = stride * sizeof(uint32_t);
    const size_t frame_output_cap = tiled ? camera_viewport_resident_output_cap : camera_render_output_cap;
    if (tiled && (format != CameraFrameFormat::Viewport || tile_pixels > camera_viewport_tile_pixel_limit))
        throw std::runtime_error("Invalid camera viewport tile size or format");
    if (shader.empty() || width == 0 || height == 0 || width > 65535 || height > 65535 || lanes != rays.size() ||
        lanes > frame_output_cap / packet_bytes ||
        metadata.size() < camera_render_scene_bytes || metadata.size() > camera_render_input_cap ||
        tau_power < 12 || tau_power > 24 || matcap_rgba.size() != matcap_size * matcap_size * 4)
        throw std::runtime_error("Invalid camera frame dimensions");
    validate_display(display_words, scene.bake().constants.spacing);
    size_t texels = 1;
    for (uint32_t n : extent) {
        if (n == 0 || n > D3D12_REQ_TEXTURE3D_U_V_OR_W_DIMENSION ||
            n > camera_render_atlas_cap / sizeof(int16_t) / texels)
            throw std::runtime_error("Camera atlas exceeds transfer cap");
        texels *= n;
    }
    if (raw.size() != texels) throw std::runtime_error("Certified camera atlas size mismatch");

    const uint32_t ray_count = uint32_t(lanes);
    const uint32_t staged_rays = tiled ? std::min(ray_count, tile_pixels) : ray_count;
    const size_t staged_ray_bytes = size_t(staged_rays) * sizeof(CameraFrameRawRay);
    const size_t staged_input_bytes = metadata.size() + staged_ray_bytes + display_words.size_bytes();
    const size_t staged_output_bytes = size_t(staged_rays) * packet_bytes;
    const size_t output_bytes = size_t(ray_count) * packet_bytes;
    // Читаем резидентную цель тем же размером плитки, включая неполный хвост.
    const size_t readback_bytes = staged_output_bytes;
    if (staged_input_bytes > camera_render_input_cap || staged_output_bytes > camera_render_output_cap)
        throw std::runtime_error("Camera staging exceeds transfer cap");

    CameraFrameResult result;
    const size_t input_bytes = metadata.size() + rays.size_bytes() + display_words.size_bytes();
    // Большой плиточный дамп собирает канонический вход потоком из тех же источников.
    if (input_bytes <= camera_render_input_cap) {
        result.input_bytes.reserve(input_bytes);
        const auto ray_bytes = std::as_bytes(rays);
        const auto display_bytes = std::as_bytes(display_words);
        result.input_bytes.assign(metadata.begin(), metadata.end());
        result.input_bytes.insert(result.input_bytes.end(), ray_bytes.begin(), ray_bytes.end());
        result.input_bytes.insert(result.input_bytes.end(), display_bytes.begin(), display_bytes.end());
    }
    result.packets.resize(size_t(ray_count) * stride);
    result.uploaded_atlas.resize(texels);
    const uint32_t scene_bytes = uint32_t(metadata.size());
    auto frame_constants = [&](uint32_t count, uint32_t columns, uint32_t rows, uint32_t origin) {
        const uint32_t display_offset = scene_bytes + count * camera_render_ray_bytes;
        return CameraRenderConstants{
            .first_ray = 0, .ray_count = count,
            .input_bytes = display_offset + uint32_t(display_words.size_bytes()), .scene_bytes = scene_bytes,
            .ray_offset = scene_bytes, .display_offset = display_offset,
            .width = columns, .height = rows, .tau_power = tau_power,
            .output_words = count * stride, .output_ray_origin = origin,
        };
    };

    if (!pipelines.device) {
        pipelines = create_frame_pipelines(shader, slab, compact, continuation, started);
        result.pipeline_setup_ms = elapsed(started);
    } else {
        phase("pipeline_reused", started);
    }
    const auto& [device, root, pipeline, resume_pipeline, classify_root, append_root,
                 classify_pipeline, append_pipeline] = pipelines;
    const auto resources_started = Clock::now();

    D3D12_RESOURCE_DESC atlas_description{};
    atlas_description.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    atlas_description.Width = extent[0]; atlas_description.Height = extent[1];
    atlas_description.DepthOrArraySize = UINT16(extent[2]);
    atlas_description.MipLevels = atlas_description.SampleDesc.Count = 1;
    atlas_description.Format = DXGI_FORMAT_R16_SNORM;
    D3D12_RESOURCE_DESC matcap_description{};
    matcap_description.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    matcap_description.Width = matcap_description.Height = matcap_size;
    matcap_description.DepthOrArraySize = matcap_description.MipLevels = matcap_description.SampleDesc.Count = 1;
    matcap_description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    const auto atlas_layout = copy_layout(device.Get(), atlas_description, 2, camera_render_atlas_cap);
    const auto matcap_layout = copy_layout(device.Get(), matcap_description, 4, matcap_size * matcap_size * 4);
    auto atlas = resource(device.Get(), atlas_description, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
    auto matcap = resource(device.Get(), matcap_description, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
    auto atlas_upload = buffer(device.Get(), atlas_layout.bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    auto atlas_readback = buffer(device.Get(), atlas_layout.bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    auto matcap_upload = buffer(device.Get(), matcap_layout.bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    const size_t input_upload_bytes = tiled ?
        std::max(metadata.size(), staged_ray_bytes + display_words.size_bytes()) : staged_input_bytes;
    auto input_upload = buffer(device.Get(), input_upload_bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    auto input = buffer(device.Get(), staged_input_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
    auto output_seed = buffer(device.Get(), staged_output_bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    auto output = buffer(device.Get(), staged_output_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST,
                         D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    auto output_readback = buffer(device.Get(), readback_bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    constexpr size_t queue_header_bytes = 2 * sizeof(uint32_t);
    ComPtr<ID3D12Resource> continuations, diagnostic_readback;
    const size_t continuation_bytes = size_t(staged_rays) * camera_continuation_words * sizeof(uint32_t);
    // Обе фазы получают один токен и одни SRV неизменяемой PackedCameraScene.
    // UAV локален этому кадру; между плитками записи также привязаны к исходному пикселю.
    static std::atomic<uint32_t> next_generation{1};
    const uint32_t generation = continuation ? next_generation.fetch_add(1, std::memory_order_relaxed) : 0;
    if (continuation) {
        continuations = buffer(device.Get(), continuation_bytes, D3D12_HEAP_TYPE_DEFAULT,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        if (format == CameraFrameFormat::Diagnostic)
            diagnostic_readback = buffer(device.Get(), continuation_bytes, D3D12_HEAP_TYPE_READBACK,
                D3D12_RESOURCE_STATE_COPY_DEST);
    }
    ComPtr<ID3D12Resource> mask, ids, counter;
    if (compact) {
        // Очередь хранит локальные индексы одной плитки, даже если весь кадр больше staging cap.
        const size_t mask_bytes = size_t(staged_rays) * sizeof(uint32_t);
        mask = buffer(device.Get(), mask_bytes, D3D12_HEAP_TYPE_DEFAULT,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        ids = buffer(device.Get(), queue_header_bytes + mask_bytes, D3D12_HEAP_TYPE_DEFAULT,
            D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        counter = buffer(device.Get(), queue_header_bytes, D3D12_HEAP_TYPE_READBACK,
            D3D12_RESOURCE_STATE_COPY_DEST);
    }
    ComPtr<ID3D12Resource> resident;
    if (tiled)
        resident = buffer(device.Get(), output_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
    upload_rows(atlas_upload.Get(), atlas_layout, std::as_bytes(raw), extent[1], extent[2]);
    upload_rows(matcap_upload.Get(), matcap_layout, std::as_bytes(matcap_rgba), matcap_size, 1);
    if (tiled) upload(input_upload.Get(), metadata.data(), metadata.size());
    else upload(input_upload.Get(), result.input_bytes.data(), input_bytes);
    // Все flags Written изначально0: пропущенный shader pixel не станет фоном.
    upload(output_seed.Get(), result.packets.data(), staged_output_bytes);

    D3D12_DESCRIPTOR_HEAP_DESC heap_description{};
    heap_description.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_description.NumDescriptors = 2; heap_description.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ComPtr<ID3D12DescriptorHeap> heap;
    check(device->CreateDescriptorHeap(&heap_description, IID_PPV_ARGS(&heap)), "CreateDescriptorHeap(camera)");
    const auto cpu = heap->GetCPUDescriptorHandleForHeapStart();
    const UINT descriptor_bytes = device->GetDescriptorHandleIncrementSize(heap_description.Type);
    D3D12_SHADER_RESOURCE_VIEW_DESC atlas_srv{};
    atlas_srv.Format = DXGI_FORMAT_R16_SNORM; atlas_srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
    atlas_srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    atlas_srv.Texture3D.MipLevels = 1;
    device->CreateShaderResourceView(atlas.Get(), &atlas_srv, cpu);
    D3D12_SHADER_RESOURCE_VIEW_DESC matcap_srv{};
    matcap_srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM; matcap_srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    matcap_srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    matcap_srv.Texture2D.MipLevels = 1;
    const D3D12_CPU_DESCRIPTOR_HANDLE matcap_handle{cpu.ptr + descriptor_bytes};
    device->CreateShaderResourceView(matcap.Get(), &matcap_srv, matcap_handle);

    GuardedComputeQueue queue(device.Get());
    auto* list = queue.list();
    const auto atlas_destination = subresource(atlas.Get());
    const auto atlas_source = placed(atlas_upload.Get(), atlas_layout);
    const auto atlas_copy_back = placed(atlas_readback.Get(), atlas_layout);
    const auto matcap_destination = subresource(matcap.Get());
    const auto matcap_source = placed(matcap_upload.Get(), matcap_layout);
    result.resource_setup_ms = elapsed(resources_started);
    auto submit = [&] {
        const auto start = Clock::now();
        const auto timing = queue.submit(*request.budget);
        // Пауза после каждого пакета, включая последнюю copy-операцию.
        std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(timing.rest_ms));
        result.submit_wall_ms += elapsed(start);
        return timing.gpu_ms;
    };

    queue.begin_timing();
    list->CopyTextureRegion(&atlas_destination, 0, 0, 0, &atlas_source, nullptr);
    transition(list, atlas.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyTextureRegion(&atlas_copy_back, 0, 0, 0, &atlas_destination, nullptr);
    transition(list, atlas.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    list->CopyTextureRegion(&matcap_destination, 0, 0, 0, &matcap_source, nullptr);
    transition(list, matcap.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    if (tiled) {
        list->CopyBufferRegion(input.Get(), 0, input_upload.Get(), 0, scene_bytes);
    } else {
        list->CopyResource(input.Get(), input_upload.Get());
        transition(list, input.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        list->CopyResource(output.Get(), output_seed.Get());
        transition(list, output.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }
    queue.end_timing();
    result.upload_gpu_ms = submit();
    const auto atlas_cpu_started = Clock::now();
    void* mapped = nullptr;
    const D3D12_RANGE atlas_range{0, atlas_layout.bytes}, no_write{0, 0};
    check(atlas_readback->Map(0, &atlas_range, &mapped), "Map(camera raw equality)");
    const auto* source = static_cast<const std::byte*>(mapped) + atlas_layout.footprint.Offset;
    for (size_t z = 0; z < extent[2]; ++z)
        for (size_t y = 0; y < extent[1]; ++y)
            std::memcpy(result.uploaded_atlas.data() + (z * extent[1] + y) * extent[0],
                source + z * atlas_layout.slice_pitch + y * atlas_layout.footprint.Footprint.RowPitch,
                atlas_layout.row_bytes);
    atlas_readback->Unmap(0, &no_write);
    result.raw_upload_equal = std::equal(raw.begin(), raw.end(), result.uploaded_atlas.begin());
    result.readback_cpu_ms += elapsed(atlas_cpu_started);
    if (!result.raw_upload_equal) throw std::runtime_error("Camera upload changed certified raw atlas");
    phase("raw_upload_equal", started);

    ID3D12DescriptorHeap* heaps[]{heap.Get()};
    const bool viewport = format == CameraFrameFormat::Viewport;
    uint32_t batch_groups = max_frame_groups;
    uint32_t resume_batch_groups = max_frame_groups;
    const uint32_t frame_threads = slab.wide_trace ? camera_wide_trace_threads : camera_trace_threads;
    result.trace_group_threads = frame_threads;
    auto dispatch_frame = [&](CameraRenderConstants constants, uint32_t work_count, bool resume) {
        uint32_t& group_limit = resume ? resume_batch_groups : batch_groups;
        for (uint32_t first = 0; first < work_count; ) {
            // Несколько групп используют одну отправку и одну обязательную паузу.
            // Хвостовые потоки проверяют ray_count в CSMain.
            const uint32_t batch_rays = std::min(work_count - first, frame_threads * group_limit);
            const uint32_t groups = (batch_rays + frame_threads - 1) / frame_threads;
            queue.reset();
            constants.first_ray = first;
            list->SetPipelineState(resume ? resume_pipeline.Get() : pipeline.Get());
            list->SetDescriptorHeaps(1, heaps);
            list->SetComputeRootSignature(root.Get());
            list->SetComputeRootShaderResourceView(0, input->GetGPUVirtualAddress());
            list->SetComputeRootDescriptorTable(1, heap->GetGPUDescriptorHandleForHeapStart());
            list->SetComputeRootUnorderedAccessView(2, output->GetGPUVirtualAddress());
            list->SetComputeRoot32BitConstants(3, camera_render_constant_words, &constants, 0);
            if (compact) list->SetComputeRootShaderResourceView(4, ids->GetGPUVirtualAddress());
            if (continuation) {
                const uint32_t slot = compact ? 5 : 4;
                list->SetComputeRootUnorderedAccessView(slot, continuations->GetGPUVirtualAddress());
                list->SetComputeRoot32BitConstant(slot + 1, generation, 0);
            }
            queue.begin_timing();
            // Первая порция потребителя видит все записи producer. При повторном
            // использовании плитки тот же барьер отделяет её от предыдущего consumer.
            if (continuation && first == 0 && (resume || constants.output_ray_origin > 0 || frame_index > 0)) {
                D3D12_RESOURCE_BARRIER barrier{};
                barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
                barrier.UAV.pResource = continuations.Get();
                list->ResourceBarrier(1, &barrier);
            }
            list->Dispatch(groups, 1, 1);
            queue.end_timing();
            const double gpu_ms = submit();
            result.render_gpu_ms += gpu_ms;
            if (continuation) {
                if (resume) {
                    ++result.resume_batches;
                    result.resume_gpu_ms += gpu_ms;
                    result.resume_max_groups = std::max(result.resume_max_groups, groups);
                } else {
                    ++result.prefix_batches;
                    result.prefix_gpu_ms += gpu_ms;
                    result.prefix_max_groups = std::max(result.prefix_max_groups, groups);
                }
            }
            result.max_render_batch_ms = std::max(result.max_render_batch_ms, gpu_ms);
            result.max_dispatched_groups = std::max(result.max_dispatched_groups, groups);
            ++result.render_batches;
            // Короткий хвост плитки не даёт оценки стоимости полной порции.
            // На тяжёлых лучах слишком раннее дробление оставляет GPU недогруженным.
            // Половина предела в 50 мс сохраняет запас до срабатывания ограничителя.
            if (viewport && gpu_ms > 25.0)
                group_limit = std::max(1u, group_limit / 2);
            else if (viewport && batch_rays == frame_threads * group_limit && gpu_ms < 4.0)
                group_limit = std::min(camera_viewport_group_cap, group_limit * 2);
            first += batch_rays;
        }
    };
    auto dispatch_tile = [&](CameraRenderConstants constants, uint32_t work_count) {
        dispatch_frame(constants, work_count, false);
        if (continuation) dispatch_frame(constants, work_count, true);
    };
    auto compact_tile = [&](const CameraRenderConstants& tile) {
        const uint32_t groups = (tile.ray_count + 63) / 64;
        const uint32_t classify_args[]{tile.ray_count, tile.ray_offset, tile.output_ray_origin};
        queue.reset();
        list->SetPipelineState(classify_pipeline.Get());
        list->SetComputeRootSignature(classify_root.Get());
        list->SetComputeRootShaderResourceView(0, input->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(1, output->GetGPUVirtualAddress());
        list->SetComputeRoot32BitConstants(2, 3, classify_args, 0);
        list->SetComputeRootUnorderedAccessView(3, mask->GetGPUVirtualAddress());
        queue.begin_timing();
        list->Dispatch(groups, 1, 1);
        transition(list, mask.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        queue.end_timing();
        const double classify_ms = submit();
        result.slab_classify_gpu_ms += classify_ms;
        ++result.slab_classify_batches;

        queue.reset();
        list->SetPipelineState(append_pipeline.Get());
        list->SetComputeRootSignature(append_root.Get());
        list->SetComputeRootShaderResourceView(0, mask->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(1, ids->GetGPUVirtualAddress());
        list->SetComputeRoot32BitConstants(2, 1, &tile.ray_count, 0);
        queue.dispatch(groups);
        const double append_ms = submit();
        result.slab_append_gpu_ms += append_ms;
        ++result.slab_append_batches;
        result.render_gpu_ms += classify_ms + append_ms;

        queue.reset();
        queue.begin_timing();
        transition(list, ids.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list->CopyBufferRegion(counter.Get(), 0, ids.Get(), 0, queue_header_bytes);
        transition(list, ids.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        queue.end_timing();
        const double counter_ms = submit();
        result.slab_counter_gpu_ms += counter_ms;
        result.readback_gpu_ms += counter_ms;
        const auto read_start = Clock::now();
        const D3D12_RANGE range{0, queue_header_bytes};
        uint32_t header[2];
        check(counter->Map(0, &range, &mapped), "Map(slab tile counter)");
        std::memcpy(header, mapped, sizeof(header));
        counter->Unmap(0, &no_write);
        result.readback_cpu_ms += elapsed(read_start);
        if (header[1] || header[0] > tile.ray_count)
            throw std::runtime_error("Invalid slab tile queue");
        result.slab_survivors += header[0];
        result.slab_empty_tiles += header[0] == 0;
        result.slab_full_tiles += header[0] == tile.ray_count;
        return header[0];
    };
    auto read_packets = [&](size_t destination, size_t bytes) {
        const auto output_cpu_started = Clock::now();
        const D3D12_RANGE output_range{0, bytes};
        check(output_readback->Map(0, &output_range, &mapped), "Map(camera frame packets)");
        std::memcpy(reinterpret_cast<std::byte*>(result.packets.data()) + destination, mapped, bytes);
        output_readback->Unmap(0, &no_write);
        result.readback_cpu_ms += elapsed(output_cpu_started);
    };
    auto frame_started = started;
    for (;;) {
        if (frame_index > 0) {
            frame_started = Clock::now();
            announce_frame();
            if (rays.size() != ray_count) throw std::invalid_argument("Changed viewport ray count");
            validate_display(display_words, scene.bake().constants.spacing);
            result = {};
            result.packets.resize(size_t(ray_count) * stride);
            result.trace_group_threads = frame_threads;
            batch_groups = max_frame_groups;
            resume_batch_groups = max_frame_groups;
        }
        if (tiled) {
            for (uint32_t origin = 0; origin < ray_count; ) {
                const uint32_t count = std::min(staged_rays, ray_count - origin);
                const auto tile_rays = rays.subspan(origin, count);
                const size_t tile_input_tail = tile_rays.size_bytes() + display_words.size_bytes();
                const size_t tile_output_bytes = size_t(count) * packet_bytes;
                upload_tile_rays(input_upload.Get(), tile_rays, display_words);
                queue.reset();
                queue.begin_timing();
                // Метаданные уже в input. Меняется только суффикс из лучей и параметров камеры.
                if (frame_index && origin == 0)
                    transition(list, resident.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
                list->CopyBufferRegion(input.Get(), scene_bytes, input_upload.Get(), 0, tile_input_tail);
                transition(list, input.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                list->CopyBufferRegion(output.Get(), 0, output_seed.Get(), 0, tile_output_bytes);
                transition(list, output.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                if (compact) {
                    list->CopyBufferRegion(ids.Get(), 0, output_seed.Get(), 0, queue_header_bytes);
                    transition(list, ids.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                }
                queue.end_timing();
                result.upload_gpu_ms += submit();

                const auto tile = frame_constants(count, count, 1, origin);
                dispatch_tile(tile, compact ? compact_tile(tile) : count);

                queue.reset();
                queue.begin_timing();
                transition(list, output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
                list->CopyBufferRegion(resident.Get(), size_t(origin) * packet_bytes, output.Get(), 0, tile_output_bytes);
                transition(list, output.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
                transition(list, input.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
                if (compact) {
                    transition(list, ids.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
                    transition(list, mask.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                }
                queue.end_timing();
                result.readback_gpu_ms += submit();
                ++result.viewport_tile_count;
                result.viewport_max_tile_pixels = std::max(result.viewport_max_tile_pixels, count);
                origin += count;
                if (ray_count > 65535 && (result.viewport_tile_count == 1 ||
                        result.viewport_tile_count % 8 == 0 || origin == ray_count)) {
                    std::fprintf(stderr, "CAMERA_TILE_PROGRESS pixels=%u/%u tiles=%u dispatches=%u "
                        "next_groups=%u render_gpu_ms=%.3f max_batch_ms=%.3f submit_wall_ms=%.3f phase_ms=%.3f frame_index=%u\n",
                        origin, ray_count, result.viewport_tile_count, result.render_batches, batch_groups,
                        result.render_gpu_ms, result.max_render_batch_ms, result.submit_wall_ms, elapsed(started), frame_index);
                    std::fflush(stderr);
                }
            }
            for (size_t offset = 0; offset < output_bytes; ) {
                const size_t bytes = std::min(readback_bytes, output_bytes - offset);
                queue.reset();
                queue.begin_timing();
                if (offset == 0)
                    transition(list, resident.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
                list->CopyBufferRegion(output_readback.Get(), 0, resident.Get(), offset, bytes);
                queue.end_timing();
                result.readback_gpu_ms += submit();
                read_packets(offset, bytes);
                ++result.viewport_readback_chunks;
                offset += bytes;
            }
        } else {
            dispatch_tile(frame_constants(ray_count, width, height, 0), ray_count);
            queue.reset();
            queue.begin_timing();
            transition(list, output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
            list->CopyResource(output_readback.Get(), output.Get());
            if (diagnostic_readback) {
                transition(list, continuations.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
                list->CopyResource(diagnostic_readback.Get(), continuations.Get());
            }
            queue.end_timing();
            result.readback_gpu_ms = submit();
            read_packets(0, output_bytes);
            if (diagnostic_readback) {
                const auto state_started = Clock::now();
                const D3D12_RANGE range{0, continuation_bytes};
                check(diagnostic_readback->Map(0, &range, &mapped), "Map(camera continuation states)");
                const auto* words = static_cast<const uint32_t*>(mapped);
                result.continuation_states.resize(ray_count);
                for (uint32_t i = 0; i < ray_count; ++i)
                    result.continuation_states[i] = words[size_t(i) * camera_continuation_words];
                diagnostic_readback->Unmap(0, &no_write);
                result.readback_cpu_ms += elapsed(state_started);
            }
        }
        for (uint32_t i = 0; i < ray_count; ++i) {
            const uint32_t* packet = result.packets.data() + size_t(i) * stride;
            if (format == CameraFrameFormat::Viewport) {
                if (packet[3] != i + 1 || !(packet[2] & camera_render_flag_written) ||
                    (packet[2] >> 16) > camera_render_invalid || (packet[2] & 0xfe00u))
                    throw std::runtime_error("Invalid compact viewport pixel");
                continue;
            }
            if (packet[camera_frame_off_magic] != camera_frame_magic ||
                packet[camera_frame_off_version] != camera_frame_version || packet[camera_frame_off_ray] != i ||
                !(packet[camera_frame_off_flags] & camera_render_flag_written))
                throw std::runtime_error("Camera shader left an incomplete or wrongly addressed pixel");
        }
        if (tiled) {
            std::fprintf(stderr, "CAMERA_FRAME_TILES count=%u max_pixels=%u resident_bytes=%zu "
                         "input_stage_bytes=%zu output_stage_bytes=%zu readback_chunk_bytes=%zu\n",
                result.viewport_tile_count, result.viewport_max_tile_pixels, output_bytes,
                staged_input_bytes, staged_output_bytes, readback_bytes);
            std::fflush(stderr);
        }
        result.frame_wall_ms = elapsed(frame_started);
        phase("frame_complete", started);
        std::fprintf(stderr, "CAMERA_FRAME_COMPLETE index=%u frame_wall_ms=%.3f phase_ms=%.3f\n",
            frame_index, result.frame_wall_ms, elapsed(started));
        std::fflush(stderr);
        co_yield result;
        ++frame_index;
    }
}
}

CameraFrameResult camera_frame_series(BenchGpuBudget& budget,
    const sdf::PackedCameraScene& packed, std::span<const uint8_t> shader,
    std::span<const CameraFrameRawRay> rays, std::span<const uint32_t, 13> display_words,
    std::span<const uint8_t> matcap_rgba, uint32_t width, uint32_t height, uint32_t tau_power,
    CameraFrameFormat format, uint32_t tile_pixels, CameraSlabShaders slab, uint32_t repeat_frames) {
    if (repeat_frames && !tile_pixels)
        throw std::invalid_argument("Repeated frames require the tiled viewport");
    FrameRequest request{&budget, rays};
    std::copy(display_words.begin(), display_words.end(), request.display.begin());
    CameraPipelines pipelines;
    auto frames = render_camera_frames(request, pipelines, packed, shader, matcap_rgba, width, height,
        tau_power, format, tile_pixels, slab);
    CameraFrameResult first_result;
    for (uint32_t frame_index = 0; ; ++frame_index) {
        CameraFrameResult result = frames.render();
        const bool equal = frame_index == 0 || result.packets == first_result.packets;
        if (!equal) throw std::runtime_error("Repeated viewport differs from the first frame");
        const CameraFrameSample sample{
            .frame_wall_ms = result.frame_wall_ms,
            .upload_gpu_ms = result.upload_gpu_ms,
            .render_gpu_ms = result.render_gpu_ms,
            .readback_gpu_ms = result.readback_gpu_ms,
            .slab_classify_gpu_ms = result.slab_classify_gpu_ms,
            .slab_append_gpu_ms = result.slab_append_gpu_ms,
            .prefix_gpu_ms = result.prefix_gpu_ms,
            .resume_gpu_ms = result.resume_gpu_ms,
            .pipeline_setup_ms = result.pipeline_setup_ms,
            .resource_setup_ms = result.resource_setup_ms,
            .readback_cpu_ms = result.readback_cpu_ms,
            .submit_wall_ms = result.submit_wall_ms,
            .packets_equal = equal,
        };
        if (frame_index == 0) first_result = std::move(result);
        first_result.samples.push_back(sample);
        if (frame_index == repeat_frames) break;
    }
    return first_result;
}

struct CameraViewportSession::State {
    FrameRequest request;
    CameraPipelines pipelines;
    std::span<const uint8_t> shader, matcap;
    uint32_t width, height, tau_power, tile_pixels;
    CameraSlabShaders slab;
    FrameStream frames;

    FrameStream bind(const sdf::PackedCameraScene& scene) {
        return render_camera_frames(request, pipelines, scene, shader, matcap, width, height,
            tau_power, CameraFrameFormat::Viewport, tile_pixels, slab);
    }

    State(const sdf::PackedCameraScene& scene, std::span<const uint8_t> shader_code,
          std::span<const uint8_t> matcap_rgba, uint32_t columns, uint32_t rows,
          uint32_t tau, uint32_t tile_size, CameraSlabShaders shaders)
        : shader(shader_code), matcap(matcap_rgba), width(columns), height(rows),
          tau_power(tau), tile_pixels(tile_size), slab(shaders), frames(bind(scene)) {}
};

CameraViewportSession::CameraViewportSession(const sdf::PackedCameraScene& scene,
    std::span<const uint8_t> shader, std::span<const uint8_t> matcap_rgba,
    uint32_t width, uint32_t height, uint32_t tau_power, uint32_t tile_pixels, CameraSlabShaders slab) {
    if (!tile_pixels) throw std::invalid_argument("Viewport session requires tiles");
    state_ = std::make_unique<State>(scene, shader, matcap_rgba, width, height, tau_power, tile_pixels, slab);
}
CameraViewportSession::~CameraViewportSession() = default;

void CameraViewportSession::set_scene(const sdf::PackedCameraScene& scene) {
    state_->frames = state_->bind(scene);
}


CameraFrameResult CameraViewportSession::render(BenchGpuBudget& budget,
    std::span<const CameraFrameRawRay> rays, std::span<const uint32_t, 13> display_words) {
    state_->request.budget = &budget;
    state_->request.rays = rays;
    std::copy(display_words.begin(), display_words.end(), state_->request.display.begin());
    return state_->frames.render();
}
