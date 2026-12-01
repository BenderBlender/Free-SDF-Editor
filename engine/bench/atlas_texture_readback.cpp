#include "atlas_texture_readback.h"
#include "bench_d3d12.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <cstdio>
#include <limits>
#include <thread>

using namespace bench_d3d12;

namespace {

constexpr DXGI_FORMAT atlas_format = DXGI_FORMAT_R16_SNORM;
// 1000 слотов 8³ требуют 80³ текселей и 1.64 МБ с выравниванием строк readback.
// Сцена S2 занимает 1456 слотов в 104×112×64; её readback 1 835 008 байт также помещается.
// Предел размера ограничивает память; нагрузку каждого Dispatch по-прежнему контролирует bench_guard.
constexpr size_t max_transfer_bytes = 2 * 1024 * 1024;
constexpr uint32_t max_frame_lanes = 2560 * 1440;
constexpr size_t max_frame_output_bytes = 64 * 1024 * 1024;

void check_atlas_format(ID3D12Device* device) {
    D3D12_FEATURE_DATA_FORMAT_SUPPORT support{atlas_format};
    check(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support)),
          "CheckFeatureSupport(R16_SNORM)");
    constexpr auto required = D3D12_FORMAT_SUPPORT1_TEXTURE3D | D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE |
                              D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW;
    if ((support.Support1 & required) != required || !(support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE))
        throw std::runtime_error("R16_SNORM 3D texture requires shader sampling and typed UAV store");
}

ComPtr<ID3D12RootSignature> atlas_root_signature(ID3D12Device* device, UINT constant_count, bool sample) {
    D3D12_DESCRIPTOR_RANGE texture{};
    texture.RangeType = sample ? D3D12_DESCRIPTOR_RANGE_TYPE_SRV : D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    texture.NumDescriptors = 1;
    texture.BaseShaderRegister = sample ? 1 : 0;

    D3D12_ROOT_PARAMETER params[4]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable = {1, &texture};
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    params[2].Descriptor.ShaderRegister = 1;
    params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[3].Constants.Num32BitValues = constant_count;

    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxAnisotropy = 1;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    D3D12_ROOT_SIGNATURE_DESC desc{};
    desc.NumParameters = 4;
    desc.pParameters = params;
    if (sample) {
        desc.NumStaticSamplers = 1;
        desc.pStaticSamplers = &sampler;
    }
    return create_root_signature(device, desc);
}

struct TextureCopyLayout {
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint;
    size_t bytes;
    size_t row_bytes;
    size_t slice_pitch;
};

TextureCopyLayout texture_copy_layout(ID3D12Device* device, const D3D12_RESOURCE_DESC& desc) {
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT rows = 0;
    UINT64 row_bytes = 0, bytes = 0;
    device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, &rows, &row_bytes, &bytes);
    const UINT64 row_pitch = footprint.Footprint.RowPitch;
    if (bytes == 0 || bytes > max_transfer_bytes || rows != desc.Height ||
        row_bytes != desc.Width * sizeof(int16_t) || row_pitch < row_bytes ||
        footprint.Footprint.Depth != desc.DepthOrArraySize)
        throw std::runtime_error("Invalid or oversized R16_SNORM copy footprint");
    const UINT64 slice_pitch = row_pitch * rows;
    const UINT64 end = slice_pitch * (desc.DepthOrArraySize - 1) + row_pitch * (rows - 1) + row_bytes;
    if (footprint.Offset > bytes || end > bytes - footprint.Offset)
        throw std::runtime_error("R16_SNORM copy footprint exceeds buffer");
    return {footprint, static_cast<size_t>(bytes), static_cast<size_t>(row_bytes), static_cast<size_t>(slice_pitch)};
}

D3D12_TEXTURE_COPY_LOCATION placed_copy(ID3D12Resource* buffer, const TextureCopyLayout& layout) {
    D3D12_TEXTURE_COPY_LOCATION location{};
    location.pResource = buffer;
    location.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    location.PlacedFootprint = layout.footprint;
    return location;
}

} // namespace

struct AtlasTextureContext::State {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12RootSignature> bake_root, sample_root;
    ComPtr<ID3D12PipelineState> bake_pipeline, sample_pipeline;
    std::vector<uint8_t> bake_code, sample_code;
    uint32_t constant_count = 0;
    bool fp64_checked = false;
};

AtlasTextureContext::AtlasTextureContext() : state_(std::make_unique<State>()) {}
AtlasTextureContext::~AtlasTextureContext() = default;

AtlasTextureResult atlas_texture_readback(BenchGpuBudget& budget, std::span<const uint8_t> bake_shader,
                                          std::span<const uint8_t> sample_shader, std::span<const std::byte> input,
                                          std::span<const uint32_t> constants, std::array<uint32_t, 3> extent,
                                          uint32_t jobs, uint32_t probes,
                                          const AtlasSampleDispatch* sample_dispatch, AtlasTextureContext* context) {
    if (bake_shader.empty() || sample_shader.empty() || input.empty() || input.size() > atlas_bench_max_input_bytes ||
        constants.empty() || constants.size() > 59 || jobs == 0 || jobs > 2048 || probes == 0)
        throw std::runtime_error("Invalid atlas benchmark dimensions");
    uint32_t lanes = probes, batch_lanes = probes;
    if (sample_dispatch) {
        lanes = sample_dispatch->lanes;
        if (lanes == 0 || lanes > max_frame_lanes || probes < lanes || probes > 8 * lanes ||
            sample_dispatch->groups_per_batch == 0 || sample_dispatch->groups_per_batch > 128 ||
            sample_dispatch->first_lane_constant < 8 || sample_dispatch->first_lane_constant >= constants.size() ||
            constants.size() < 8 || constants[2] != jobs || constants[4] != probes ||
            (static_cast<size_t>(probes) + jobs) * sizeof(float) > max_frame_output_bytes)
            throw std::runtime_error("Invalid batched atlas sample layout");
        batch_lanes = 64 * sample_dispatch->groups_per_batch;
    } else if (probes > 512) {
        throw std::runtime_error("Unbatched atlas sampling is limited to 512 probes");
    }
    size_t texel_count = 1;
    for (uint32_t dimension : extent) {
        if (dimension == 0 || dimension > D3D12_REQ_TEXTURE3D_U_V_OR_W_DIMENSION ||
            dimension > max_transfer_bytes / sizeof(int16_t) / texel_count)
            throw std::runtime_error("Invalid or oversized atlas texture extent");
        texel_count *= dimension;
    }

    const auto setup_start = std::chrono::steady_clock::now();
    if (context) { std::printf("ATLAS_CONTEXT_PHASE setup_begin\n"); std::fflush(stdout); }
    AtlasTextureContext local_context;
    auto& cached = *(context ? context->state_ : local_context.state_);
    if (!cached.device) {
        auto next_device = hardware_device();
        check_atlas_format(next_device.Get());
        cached.device = std::move(next_device);
    }
    auto device = cached.device;
    if (sample_dispatch && sample_dispatch->require_fp64 && !cached.fp64_checked) {
        require_double_precision(device.Get());
        cached.fp64_checked = true;
    }
    const UINT constant_count = static_cast<UINT>(constants.size());
    const bool cache_hit = cached.constant_count == constant_count &&
        cached.bake_code.size() == bake_shader.size() && cached.sample_code.size() == sample_shader.size() &&
        std::equal(cached.bake_code.begin(), cached.bake_code.end(), bake_shader.begin()) &&
        std::equal(cached.sample_code.begin(), cached.sample_code.end(), sample_shader.begin());
    if (!cache_hit) {
        // Сначала все потенциально бросающие операции. Нельзя публиковать
        // новые PSO со старым ключом, если копирование bytecode не удалось.
        std::vector<uint8_t> next_bake_code(bake_shader.begin(), bake_shader.end());
        std::vector<uint8_t> next_sample_code(sample_shader.begin(), sample_shader.end());
        auto next_bake_root = atlas_root_signature(device.Get(), constant_count, false);
        auto next_sample_root = atlas_root_signature(device.Get(), constant_count, true);
        auto next_bake_pipeline = compute_pipeline(device.Get(), next_bake_root.Get(), bake_shader);
        auto next_sample_pipeline = compute_pipeline(device.Get(), next_sample_root.Get(), sample_shader);
        // Замена и освобождение предыдущей пары также остаются внутри guard.
        cached.bake_root = std::move(next_bake_root); cached.sample_root = std::move(next_sample_root);
        cached.bake_pipeline = std::move(next_bake_pipeline); cached.sample_pipeline = std::move(next_sample_pipeline);
        cached.bake_code = std::move(next_bake_code);
        cached.sample_code = std::move(next_sample_code);
        cached.constant_count = constant_count;
    }
    const double setup_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - setup_start).count();
    if (context) {
        std::printf("ATLAS_CONTEXT_PHASE setup_done cache_hit=%u ms=%.6f\n", cache_hit, setup_ms);
        std::fflush(stdout);
    }
    const auto resource_start = std::chrono::steady_clock::now();
    D3D12_RESOURCE_DESC atlas_desc{};
    atlas_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    atlas_desc.Width = extent[0];
    atlas_desc.Height = extent[1];
    atlas_desc.DepthOrArraySize = static_cast<UINT16>(extent[2]);
    atlas_desc.MipLevels = 1;
    atlas_desc.Format = atlas_format;
    atlas_desc.SampleDesc.Count = 1;
    atlas_desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    atlas_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    const auto layout = texture_copy_layout(device.Get(), atlas_desc);
    auto atlas = resource(device.Get(), atlas_desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
    auto atlas_seed = buffer(device.Get(), layout.bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    auto atlas_readback = buffer(device.Get(), layout.bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    auto input_upload = buffer(device.Get(), input.size(), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    auto inputs = buffer(device.Get(), input.size(), D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
    const size_t result_count = probes + jobs;
    const size_t result_bytes = result_count * sizeof(uint32_t);
    auto sample_seed = buffer(device.Get(), result_bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    auto samples = buffer(device.Get(), result_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST,
                          D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    auto sample_readback = buffer(device.Get(), result_bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);

    upload(input_upload.Get(), input.data(), input.size());
    seed_output(sample_seed.Get(), result_count);
    void* atlas_seed_data = nullptr;
    const D3D12_RANGE no_cpu_read{0, 0};
    check(atlas_seed->Map(0, &no_cpu_read, &atlas_seed_data), "Map(atlas seed)");
    // Копируем сырой -32768, чтобы отличать пропуск записи от записанного шейдером нуля.
    std::fill_n(static_cast<int16_t*>(atlas_seed_data), layout.bytes / sizeof(int16_t),
                std::numeric_limits<int16_t>::min());
    atlas_seed->Unmap(0, nullptr);

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 2;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ComPtr<ID3D12DescriptorHeap> descriptors;
    check(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&descriptors)), "CreateDescriptorHeap(atlas)");
    const UINT descriptor_size = device->GetDescriptorHandleIncrementSize(heap_desc.Type);
    const auto uav_cpu = descriptors->GetCPUDescriptorHandleForHeapStart();
    const auto uav_gpu = descriptors->GetGPUDescriptorHandleForHeapStart();
    const D3D12_CPU_DESCRIPTOR_HANDLE srv_cpu{uav_cpu.ptr + descriptor_size};
    const D3D12_GPU_DESCRIPTOR_HANDLE srv_gpu{uav_gpu.ptr + descriptor_size};
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
    uav.Format = atlas_format;
    uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
    uav.Texture3D.WSize = extent[2];
    device->CreateUnorderedAccessView(atlas.Get(), nullptr, &uav, uav_cpu);
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = atlas_format;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture3D.MipLevels = 1;
    device->CreateShaderResourceView(atlas.Get(), &srv, srv_cpu);

    auto bake_root = cached.bake_root;
    auto sample_root = cached.sample_root;
    auto bake_pipeline = cached.bake_pipeline;
    auto sample_pipeline = cached.sample_pipeline;
    ID3D12DescriptorHeap* heaps[] = {descriptors.Get()};
    D3D12_TEXTURE_COPY_LOCATION texture{};
    texture.pResource = atlas.Get();
    texture.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    const auto atlas_seed_copy = placed_copy(atlas_seed.Get(), layout);
    const auto atlas_readback_copy = placed_copy(atlas_readback.Get(), layout);
    AtlasTextureResult result{std::vector<int16_t>(texel_count), std::vector<float>(probes)};
    result.pipeline_setup_ms = setup_ms;
    result.pipeline_cache_hit = cache_hit;

    GuardedComputeQueue gpu(device.Get());
    auto* list = gpu.list();
    gpu.begin_timing();
    list->CopyResource(inputs.Get(), input_upload.Get());
    transition(list, inputs.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    list->CopyTextureRegion(&texture, 0, 0, 0, &atlas_seed_copy, nullptr);
    transition(list, atlas.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list->CopyResource(samples.Get(), sample_seed.Get());
    transition(list, samples.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    gpu.end_timing();
    result.resource_setup_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - resource_start).count();
    const auto upload_submit_start = std::chrono::steady_clock::now();
    const auto upload_timing = gpu.submit(budget);
    result.upload_gpu_ms = upload_timing.gpu_ms;
    // Copy тоже занимает видеокарту: общий budget и отдых применяются до BAKE.
    std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(upload_timing.rest_ms));
    result.submit_wall_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - upload_submit_start).count();
    gpu.reset();
    list->SetPipelineState(bake_pipeline.Get());
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(bake_root.Get());
    list->SetComputeRootShaderResourceView(0, inputs->GetGPUVirtualAddress());
    list->SetComputeRootDescriptorTable(1, uav_gpu);
    list->SetComputeRootUnorderedAccessView(2, samples->GetGPUVirtualAddress());
    list->SetComputeRoot32BitConstants(3, constant_count, constants.data(), 0);
    gpu.dispatch(jobs);
    // S5 читает status того же BAKE через отдельный UAV. Переход texture
    // не задаёт видимость записей другого ресурса; барьер нужен и для него.
    D3D12_RESOURCE_BARRIER status_barrier{};
    status_barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    status_barrier.UAV.pResource = samples.Get();
    list->ResourceBarrier(1, &status_barrier);
    // Барьер сохраняет записи UAV до того, как второй шейдер прочитает тот же атлас как SRV.
    transition(list, atlas.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    if (context) {
        std::printf("ATLAS_CONTEXT_PHASE resources_done ms=%.6f bake_begin\n", result.resource_setup_ms);
        std::fflush(stdout);
    }
    const auto bake_submit_start = std::chrono::steady_clock::now();
    const auto bake_timing = gpu.submit(budget);
    result.bake_gpu_ms = bake_timing.gpu_ms;
    std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(bake_timing.rest_ms));
    result.submit_wall_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - bake_submit_start).count();
    if (context) { std::printf("ATLAS_CONTEXT_PHASE bake_done sample_begin\n"); std::fflush(stdout); }

    for (uint32_t first = 0; first < lanes;) {
        const auto sample_submit_start = std::chrono::steady_clock::now();
        const uint32_t count = std::min(batch_lanes, lanes - first);
        gpu.reset();
        // Статусы BAKE лежат после всех выходных слов. Каждый пакет пишет
        // свои лучи; новый firstRay не меняет первые восемь слов контракта BAKE.
        list->SetPipelineState(sample_pipeline.Get());
        list->SetDescriptorHeaps(1, heaps);
        list->SetComputeRootSignature(sample_root.Get());
        list->SetComputeRootShaderResourceView(0, inputs->GetGPUVirtualAddress());
        list->SetComputeRootDescriptorTable(1, srv_gpu);
        list->SetComputeRootUnorderedAccessView(2, samples->GetGPUVirtualAddress());
        list->SetComputeRoot32BitConstants(3, constant_count, constants.data(), 0);
        if (sample_dispatch)
            list->SetComputeRoot32BitConstant(3, first, sample_dispatch->first_lane_constant);
        gpu.dispatch((count + 63) / 64);
        first += count;
        const auto timing = gpu.submit(budget);
        result.sample_gpu_ms += timing.gpu_ms;
        // Пауза обязательна и после последнего пакета: следующий кадр может
        // сразу же вызвать тот же helper, накопленную нагрузку нельзя скрывать.
        std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(timing.rest_ms));
        result.submit_wall_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - sample_submit_start).count();
    }

    // Readback отдельно измеряется и учитывается тем же guard. Timestamp
    // последнего Dispatch не охватывал прежние Copy после него.
    gpu.reset();
    gpu.begin_timing();
    transition(list, atlas.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyTextureRegion(&atlas_readback_copy, 0, 0, 0, &texture, nullptr);
    transition(list, samples.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyResource(sample_readback.Get(), samples.Get());
    gpu.end_timing();
    const auto copy_submit_start = std::chrono::steady_clock::now();
    const auto copy_timing = gpu.submit(budget);
    result.readback_gpu_ms = copy_timing.gpu_ms;
    std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(copy_timing.rest_ms));
    result.submit_wall_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - copy_submit_start).count();

    const auto readback_start = std::chrono::steady_clock::now();
    if (context) { std::printf("ATLAS_CONTEXT_PHASE sample_done readback_begin\n"); std::fflush(stdout); }
    void* mapped = nullptr;
    const D3D12_RANGE no_cpu_write{0, 0};
    const D3D12_RANGE result_range{0, result_bytes};
    check(sample_readback->Map(0, &result_range, &mapped), "Map(samples readback)");
    std::memcpy(result.samples.data(), mapped, probes * sizeof(float));
    const auto* status_data = static_cast<const std::byte*>(mapped) + probes * sizeof(uint32_t);
    uint32_t status_bits = 0;
    for (size_t job = 0; job < jobs; ++job) {
        uint32_t status;
        std::memcpy(&status, status_data + job * sizeof(status), sizeof(status));
        status_bits |= status;
    }
    sample_readback->Unmap(0, &no_cpu_write);
    if (status_bits != 0) throw std::runtime_error("Atlas bake reported an error or failed to write a job status");

    const D3D12_RANGE atlas_range{static_cast<size_t>(layout.footprint.Offset), layout.bytes};
    check(atlas_readback->Map(0, &atlas_range, &mapped), "Map(atlas readback)");
    const auto* atlas_start = static_cast<const std::byte*>(mapped) + layout.footprint.Offset;
    // Строки в readback выровнены для GPU. В результате храним только тексели.
    for (size_t z = 0; z < extent[2]; ++z) {
        for (size_t y = 0; y < extent[1]; ++y) {
            const auto* row = atlas_start + z * layout.slice_pitch + y * layout.footprint.Footprint.RowPitch;
            std::memcpy(result.texels.data() + (z * extent[1] + y) * extent[0], row, layout.row_bytes);
        }
    }
    atlas_readback->Unmap(0, &no_cpu_write);
    result.readback_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - readback_start).count();
    if (context) { std::printf("ATLAS_CONTEXT_PHASE readback_done\n"); std::fflush(stdout); }
    return result;
}
