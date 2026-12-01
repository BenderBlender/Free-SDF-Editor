#include "compute_readback.h"
#include "bench_d3d12.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <limits>
#include <thread>

using namespace bench_d3d12;

namespace {
ComPtr<ID3D12RootSignature> root_signature(ID3D12Device* device, UINT constant_count) {
    D3D12_ROOT_PARAMETER params[3]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[2].Constants.Num32BitValues = constant_count;
    D3D12_ROOT_SIGNATURE_DESC description{};
    description.NumParameters = 3;
    description.pParameters = params;
    return create_root_signature(device, description);
}

void copy_patches(ID3D12GraphicsCommandList* list, ID3D12Resource* inputs, ID3D12Resource* staging,
                  std::span<const ComputePatch> patches) {
    void* mapped = nullptr;
    const D3D12_RANGE no_read{0, 0};
    check(staging->Map(0, &no_read, &mapped), "Map(patches)");
    size_t packed_offset = 0;
    for (const auto& patch : patches) {
        if (patch.bytes.empty()) continue;
        std::memcpy(static_cast<std::byte*>(mapped) + packed_offset, patch.bytes.data(), patch.bytes.size());
        list->CopyBufferRegion(inputs, patch.offset, staging, packed_offset, patch.bytes.size());
        packed_offset += patch.bytes.size();
    }
    const D3D12_RANGE written{0, packed_offset};
    staging->Unmap(0, &written);
}
} // namespace

double compute_readback(BenchGpuBudget& budget, std::span<const uint8_t> shader, std::span<const std::byte> input,
                        std::span<float> values, std::span<const uint32_t> constants,
                        uint32_t lanes, uint32_t groups_per_batch) {
    const ComputePhase phase{{}, values};
    return compute_readback_phases(budget, shader, input, std::span(&phase, 1), constants, lanes, groups_per_batch);
}

double compute_readback_phases(BenchGpuBudget& budget, std::span<const uint8_t> shader,
                               std::span<const std::byte> initial, std::span<const ComputePhase> phases,
                               std::span<const uint32_t> constants, uint32_t lanes, uint32_t groups_per_batch) {
    wchar_t trace_value[2]{};
    const bool trace_enabled = GetEnvironmentVariableW(L"SDF_BENCH_TRACE", trace_value, 2) == 1 &&
                               trace_value[0] == L'1';
    const auto trace_start = std::chrono::steady_clock::now();
    auto trace = [&](const char* stage) {
        if (!trace_enabled) return;
        const double ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - trace_start).count();
        // Только диагностика стенда: watchdog и GPU timestamps не меняются.
        std::fprintf(stderr, "COMPUTE_PHASE %s elapsed_ms=%.3f\n", stage, ms);
        std::fflush(stderr);
    };
    trace("begin");
    if (initial.empty() || phases.empty() || shader.empty() || lanes == 0 || groups_per_batch == 0 ||
        groups_per_batch > D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION || constants.size() > 59)
        throw std::runtime_error("Invalid compute dimensions");
    const size_t count = phases.front().output.size();
    constexpr size_t max_size = std::numeric_limits<size_t>::max();
    if (count == 0 || count > max_size / sizeof(float)) throw std::runtime_error("Invalid compute output size");
    const size_t bytes = count * sizeof(float);
    size_t staging_bytes = 0;
    for (const auto& phase : phases) {
        if (phase.output.size() != count) throw std::runtime_error("Compute phase output sizes differ");
        size_t packed_bytes = 0;
        for (const auto& patch : phase.patches) {
            if (patch.offset > initial.size() || patch.bytes.size() > initial.size() - patch.offset)
                throw std::runtime_error("Compute patch exceeds input size");
            if (patch.bytes.size() > max_size - packed_bytes) throw std::runtime_error("Compute patch size overflow");
            packed_bytes += patch.bytes.size();
        }
        staging_bytes = std::max(staging_bytes, packed_bytes);
    }

    trace("device_begin");
    auto device = hardware_device();
    trace("device_ready");
    auto transfer = buffer(device.Get(), initial.size(), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    auto inputs = buffer(device.Get(), initial.size(), D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
    ComPtr<ID3D12Resource> staging;
    if (staging_bytes != 0)
        staging = buffer(device.Get(), staging_bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    auto seed = buffer(device.Get(), bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    auto results = buffer(device.Get(), bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST,
                          D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    auto readback = buffer(device.Get(), bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    upload(transfer.Get(), initial.data(), initial.size());
    seed_output(seed.Get(), count);

    trace("resources_ready");
    auto root = root_signature(device.Get(), 1 + static_cast<UINT>(constants.size()));
    trace("root_ready");
    auto pipeline = compute_pipeline(device.Get(), root.Get(), shader);
    trace("pipeline_ready");
    GuardedComputeQueue gpu(device.Get());
    auto* list = gpu.list();
    const D3D12_RANGE no_write{0, 0};
    for (size_t phase_index = 0; phase_index < phases.size(); ++phase_index) {
        const auto& phase = phases[phase_index];
        const bool has_patches = std::any_of(phase.patches.begin(), phase.patches.end(),
                                             [](const ComputePatch& patch) { return !patch.bytes.empty(); });
        UINT groups = std::min(4u, groups_per_batch);
        for (UINT base = 0; base < lanes; ) {
            const UINT batch = std::min(lanes - base, groups * 64u);
            if (phase_index != 0 || base != 0) gpu.reset();
            if (base == 0) {
                if (phase_index == 0) {
                    list->CopyResource(inputs.Get(), transfer.Get());
                } else {
                    // После fence буферы возвращаются в COMMON. Для BeforeState подходят прежние состояния с promotion.
                    if (has_patches)
                        transition(list, inputs.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                   D3D12_RESOURCE_STATE_COPY_DEST);
                    transition(list, results.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
                }
                if (has_patches) copy_patches(list, inputs.Get(), staging.Get(), phase.patches);
                if (phase_index == 0 || has_patches)
                    transition(list, inputs.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                list->CopyResource(results.Get(), seed.Get());
                transition(list, results.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            }
            list->SetPipelineState(pipeline.Get());
            list->SetComputeRootSignature(root.Get());
            list->SetComputeRootShaderResourceView(0, inputs->GetGPUVirtualAddress());
            list->SetComputeRootUnorderedAccessView(1, results->GetGPUVirtualAddress());
            list->SetComputeRoot32BitConstant(2, base, 0);
            list->SetComputeRoot32BitConstants(2, static_cast<UINT>(constants.size()), constants.data(), 1);
            gpu.dispatch((batch + 63) / 64);
            base += batch;
            if (base == lanes) {
                transition(list, results.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
                list->CopyResource(readback.Get(), results.Get());
            }
            trace("submit_begin");
            const auto [gpu_ms, rest_ms] = gpu.submit(budget);
            trace("submit_complete");
            if (base < lanes) {
                // Начинаем с малой порции и адаптируем её размер к времени выполнения.
                if (gpu_ms > 8.0) groups = std::max(1u, groups / 2);
                else if (gpu_ms < 2.0) groups = std::min(groups_per_batch, groups * 2);
            }
            if (base < lanes || phase_index + 1 < phases.size())
                std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(rest_ms));
        }
        void* mapped = nullptr;
        const D3D12_RANGE read{0, bytes};
        check(readback->Map(0, &read, &mapped), "Map(readback)");
        std::memcpy(phase.output.data(), mapped, bytes);
        readback->Unmap(0, &no_write);
    }
    trace("readback_complete");
    return gpu.gpu_seconds();
}
