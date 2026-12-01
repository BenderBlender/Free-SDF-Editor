#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>

#include "render.h"
#include "../shaders/render_fp32_common.hlsli"

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

class BenchGpuBudget;

namespace sdf_fp32 {

struct FastSceneStats {
    double bake_gpu_ms = 0;
    double summary_gpu_ms = 0;
    double upload_gpu_ms = 0;
};

struct FastFrameStats {
    double render_gpu_ms = 0;
    double present_gpu_ms = 0;
    double diag_gpu_ms = 0;
};

struct FastDiagPixel {
    float view_depth;
    float hit_t;
    uint32_t packed_info;
    uint32_t packed_normal;

    uint32_t status() const noexcept { return (packed_info >> 28) & 0xfu; }
    uint32_t brick_steps() const noexcept { return packed_info & 0x3fffu; }
    uint32_t cell_steps() const noexcept { return (packed_info >> 14) & 0x3fffu; }
};

static_assert(sizeof(FastDiagPixel) == render_fp32_diag_bytes);

struct CertifiedCacheHit {
    bool hit = false;
    bool solid_face = false;
    double hit_t = 0;
    double view_depth = 0;
};

// Независимая double-precision проверка по сертифицированному R16_SNORM атласу:
// пересекает кирпичи/ячейки и решает трилинейный кубик в binary64.
CertifiedCacheHit trace_certified_cache_double(const sdf::CertifiedRenderScene& scene,
                                               std::array<double, 3> origin,
                                               std::array<double, 3> direction,
                                               double near_t,
                                               double far_t,
                                               std::array<double, 3> forward,
                                               std::array<double, 3> eye);

// Постоянный GPU-резидентный FP32-рендерер S5.1.
// Держит PSO, буферы, текстуру атласа и RWTexture2D без пересоздания на каждом кадре
// и без readback'ов атласа/счётчиков в штатном рендере.
class FastSceneRenderer {
public:
    // Автономный режим (создаёт собственный hardware device и command queue, удобен для бенчмарков).
    FastSceneRenderer(uint32_t frame_width, uint32_t frame_height,
                      std::span<const uint8_t> bake_bytecode);

    // Режим окна: использует внешнее Direct3D12 устройство и Direct-очередь для прямой копии в swapchain.
    FastSceneRenderer(ID3D12Device* device, ID3D12CommandQueue* direct_queue,
                      uint32_t frame_width, uint32_t frame_height,
                      std::span<const uint8_t> bake_bytecode);

    ~FastSceneRenderer();
    FastSceneRenderer(const FastSceneRenderer&) = delete;
    FastSceneRenderer& operator=(const FastSceneRenderer&) = delete;

    // Загружает компактную сцену и выполняет bake.hlsl + brick_summary_fp32.hlsl прямо на GPU без CPU readback.
    FastSceneStats update_scene_gpu(const sdf::ResidentRenderScene& scene,
                                    std::span<const uint8_t> matcap_rgba,
                                    BenchGpuBudget* budget = nullptr);

    // Альтернатива для тестов: загружает уже готовый атлас int16 и (опционально) проверяет GPU BrickSummary.
    FastSceneStats upload_certified_scene(const sdf::PackedCameraScene& packed,
                                          std::span<const uint8_t> matcap_rgba,
                                          bool compute_gpu_summaries,
                                          std::vector<sdf::RenderBrickSummary>* out_gpu_summaries = nullptr,
                                          BenchGpuBudget* budget = nullptr);

    // Чистый FP32 compute-проход (render_fp32.hlsl) в постоянную RWTexture2D.
    // Заполняет поля геометрии сцены из последней загруженной сцены и диспатчит [ceil(W/8), ceil(H/8), 1].
    FastFrameStats render(const RenderFp32Constants& camera_and_debug,
                          bool copy_to_swapchain = false,
                          IDXGISwapChain3* swapchain = nullptr,
                          BenchGpuBudget* budget = nullptr);

    // Диагностический FP32-проход (render_fp32_diag.hlsl) с выгрузкой depth/status буфера и RGBA для G1/capture.
    FastFrameStats render_diagnostic(const RenderFp32Constants& camera_and_debug,
                                     std::vector<uint8_t>* out_rgba,
                                     std::vector<FastDiagPixel>* out_diag,
                                     IDXGISwapChain3* swapchain = nullptr,
                                     BenchGpuBudget* budget = nullptr);

    uint32_t width() const noexcept;
    uint32_t height() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace sdf_fp32
