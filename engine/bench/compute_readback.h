#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include "bench_guard.h"

struct ComputePatch {
    size_t offset;
    std::span<const std::byte> bytes;
};

struct ComputePhase {
    std::span<const ComputePatch> patches;
    std::span<float> output;
};

// Стенды используют t0 для входа, u0 для результата, b0 для смещения пакета и параметров.
// Шейдеры запускают 64 потока в группе. Время в секундах — сумма GPU timestamp вокруг Dispatch.
double compute_readback(BenchGpuBudget& budget, std::span<const uint8_t> shader, std::span<const std::byte> input,
                        std::span<float> output, std::span<const uint32_t> constants,
                        uint32_t lanes, uint32_t groups_per_batch);

// Правки применяются по порядку перед запуском фазы и сохраняются для следующих фаз.
// Размер выходного буфера одинаков для всех фаз. Возвращается суммарное время всех Dispatch.
double compute_readback_phases(BenchGpuBudget& budget, std::span<const uint8_t> shader,
                               std::span<const std::byte> initial, std::span<const ComputePhase> phases,
                               std::span<const uint32_t> constants, uint32_t lanes, uint32_t groups_per_batch);
