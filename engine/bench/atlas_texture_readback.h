#pragma once

#include "bench_guard.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

// Программа сложной сцены больше самой текстуры. Лимит input отделён от
// неизменных 2 MiB texture/readback; аппаратные бюджет и таймер не меняются.
inline constexpr size_t atlas_bench_max_input_bytes = 4 * 1024 * 1024;

struct AtlasTextureResult {
    // Физический R16_SNORM, порядок осей в буфере: сначала X, затем Y, затем Z.
    std::vector<int16_t> texels;
    std::vector<float> samples;
    // Только Dispatch BAKE между GPU timestamps; создание ресурсов и readback сюда не входят.
    double bake_gpu_ms = 0;
    double sample_gpu_ms = 0;
    // Transfer batches входят в тот же GPU budget/duty, но не искажают Dispatch-метрики.
    double upload_gpu_ms = 0;
    double readback_gpu_ms = 0;
    // CPU-подготовка immutable device/root/PSO; не входит в GPU timestamps.
    double pipeline_setup_ms = 0;
    double resource_setup_ms = 0;
    double submit_wall_ms = 0;
    double readback_ms = 0;
    bool pipeline_cache_hit = false;
};

// Кадровый шейдер пишет несколько массивов, но запускает один поток на луч.
// Старые стенды без этого описания сохраняют прежний контракт 1 поток/проба.
struct AtlasSampleDispatch {
    uint32_t lanes;
    uint32_t groups_per_batch;
    uint32_t first_lane_constant;
    bool require_fp64 = false;
};

// Владелец создаёт и освобождает context внутри одного guarded сценария.
// Он сохраняет только device/root/PSO; ресурсы и очереди каждого вызова новые.
// Последовательное использование. Без context прежний lifetime на один вызов.
class AtlasTextureContext {
public:
    AtlasTextureContext();
    ~AtlasTextureContext();
    AtlasTextureContext(const AtlasTextureContext&) = delete;
    AtlasTextureContext& operator=(const AtlasTextureContext&) = delete;
private:
    struct State;
    std::unique_ptr<State> state_;
    friend AtlasTextureResult atlas_texture_readback(BenchGpuBudget&, std::span<const uint8_t>,
        std::span<const uint8_t>, std::span<const std::byte>, std::span<const uint32_t>,
        std::array<uint32_t, 3>, uint32_t, uint32_t, const AtlasSampleDispatch*, AtlasTextureContext*);
};

// Одна группа записи на кирпич и 64 потока на группу выборки.
// В b0 передаются только constants. Маркер незаписанной ячейки — сырой код -32768.
// Шейдер записи должен записать в u1 нулевой статус по индексу probes + номер группы.
// Шейдер выборки пишет в первые probes элементов u1, статусы остаются для проверки.
AtlasTextureResult atlas_texture_readback(BenchGpuBudget& budget, std::span<const uint8_t> bake_shader,
                                          std::span<const uint8_t> sample_shader, std::span<const std::byte> input,
                                          std::span<const uint32_t> constants, std::array<uint32_t, 3> extent,
                                          uint32_t jobs, uint32_t probes,
                                          const AtlasSampleDispatch* sample_dispatch = nullptr,
                                          AtlasTextureContext* context = nullptr);
