#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>

#include "brick_program.h"
#include "dirty_region.h"
#include "edit_bvh.h"
#include "render.h"
#include "sdf_bounds.h"
#include "../shaders/brick_cache_lod_common.hlsli"

#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

class BenchGpuBudget;

namespace sdf_lod {

struct LodSceneConfig {
    uint32_t max_coarse_bricks = 8192;
    uint32_t min_coarse_level = 4;
    uint32_t max_coarse_level = 8;
    uint32_t min_lod_level = 0;
    float domain_pad_mm = 0.0f;
};

struct LodSceneData {
    std::vector<sdf_engine::Edit> edits;
    std::vector<sdf::BrickInstruction> instructions;
    std::vector<std::byte> bvh_bytes;
    uint32_t bvh_node_count = 0;
    uint32_t bvh_edit_count = 0;
    uint32_t bvh_indices_offset = 0;
    uint32_t bvh_bounds_offset = 0;
    std::vector<sdf::Bounds3> all_edit_bounds;
    std::vector<uint32_t> edit_to_seq;
    std::vector<uint32_t> unindexed_seqs;
    std::vector<LodGroupGPU> gpu_groups;
    std::vector<std::array<uint32_t, 2>> intersect_seqs;

    uint32_t k_top = 6;
    uint32_t min_lod_level = 0;
    std::array<int32_t, 3> coarse_first{};
    std::array<uint32_t, 3> coarse_grid{};
    std::array<float, 11> eval_band{};
    float global_eval_band = 1.0f;
    float max_local_k_mm = 0.0f;
    sdf::Bounds3 domain_bounds{};

    // Метаданные для инкрементального обновления S6.2 (EditBVH::refit и границы групп).
    LodSceneConfig config{};
    sdf::EditBVH bvh;
    std::vector<std::vector<uint32_t>> edit_to_seqs;
    std::vector<uint32_t> seq_to_bvh_leaf;
    std::vector<uint32_t> seq_to_group;
    std::vector<std::vector<uint32_t>> group_child_seqs;

    // Инкрементальный TailBVH для мазков без перестройки BaseBVH (S8).
    std::vector<std::byte> tail_bvh_bytes;
    uint32_t tail_bvh_node_count = 0;
    uint32_t tail_bvh_edit_count = 0;
    uint32_t tail_bvh_indices_offset = 0;
    uint32_t tail_bvh_bounds_offset = 0;
    std::vector<uint32_t> tail_edit_to_seq;
    uint32_t base_edit_count = 0;
};

// Строит консервативные данные сцены и общий EditBVH для всех 11 уровней пирамиды LOD
// (использует sdf::primitive_bounds для всех 14 примитивов и любых вращений/масштабов).
LodSceneData build_lod_scene_data(std::span<const sdf_engine::Edit> edits,
                                  std::span<const sdf::BrickInstruction> instructions,
                                  const LodSceneConfig& config = {});

LodSceneData build_lod_scene_tail(const LodSceneData& base_scene,
                                  std::span<const sdf_engine::Edit> edits,
                                  std::span<const sdf::BrickInstruction> instructions);

struct LodSceneStats {
    double build_cpu_ms = 0;
    double coarse_bake_gpu_ms = 0;
    double coarse_wall_ms = 0;
    uint32_t coarse_bricks = 0;
    uint32_t k_top = 0;
    uint32_t select_overflow = 0;
};

struct LodStepStats {
    double evict_gpu_ms = 0;
    double render_gpu_ms = 0;
    double stream_gpu_ms = 0;
    double error_gpu_ms = 0;
    double present_gpu_ms = 0;
    double last_invalidate_gpu_ms = 0;
    double last_bake_gpu_ms = 0;
    uint32_t has_pending = 0;
    uint32_t accepted_bakes = 0;
    uint32_t raw_requests = 0;
    uint32_t select_overflow = 0;
    uint32_t free_slots = 0;
    uint32_t max_atlas_slots = 0;
    uint32_t free_meta = 0;
    uint32_t max_meta_pool = 0;
    uint32_t tombstones = 0;
    uint32_t error_checked = 0;
    uint32_t error_within_half = 0;
    uint32_t path_spp = 0;
    bool oidn_applied = false;
};

struct LodIncrementalStats {
    double cpu_ms = 0;
    double invalidate_gpu_ms = 0;
    double bake_gpu_ms = 0;
    double total_wall_ms = 0;
    uint32_t dirty_boxes = 0;
    uint32_t dirty_jobs = 0;
    uint32_t select_overflow = 0;
    bool fell_back_to_full = false;
};

struct LodDiagPixel {
    float view_depth;
    float hit_t;
    uint32_t packed_info;
    uint32_t packed_normal;

    uint32_t status() const noexcept { return (packed_info >> 28) & 0xfu; }
    uint32_t hit_level() const noexcept { return (packed_info >> 24) & 0xfu; }
    bool was_fallback() const noexcept { return ((packed_info >> 23) & 1u) != 0u; }
    uint32_t cell_steps() const noexcept { return (packed_info >> 12) & 0x7ffu; }
    uint32_t brick_steps() const noexcept { return packed_info & 0xfffu; }
    std::array<float, 3> decode_normal() const noexcept {
        const float ox = (static_cast<float>(packed_normal & 0xffffu) / 65535.0f) * 2.0f - 1.0f;
        const float oy = (static_cast<float>((packed_normal >> 16) & 0xffffu) / 65535.0f) * 2.0f - 1.0f;
        const float z = 1.0f - std::abs(ox) - std::abs(oy);
        float x = ox;
        float y = oy;
        if (z < 0.0f) {
            const float sx = (ox >= 0.0f) ? 1.0f : -1.0f;
            const float sy = (oy >= 0.0f) ? 1.0f : -1.0f;
            x = (1.0f - std::abs(oy)) * sx;
            y = (1.0f - std::abs(ox)) * sy;
        }
        const float len = std::sqrt(x * x + y * y + z * z);
        if (len > 1e-12f) {
            return {x / len, y / len, z / len};
        }
        return {0.0f, 0.0f, 1.0f};
    }
};

struct LodCameraParams {
    uint32_t ortho_mode = 0;
    std::array<float, 3> eye{};
    std::array<float, 3> right{1.0f, 0.0f, 0.0f};
    std::array<float, 3> up{0.0f, 1.0f, 0.0f};
    std::array<float, 3> forward{0.0f, 0.0f, -1.0f};
    float near_t = 0.01f;
    float far_t = 10000.0f;
    float proj_scale_x = 1.0f;
    float proj_scale_y = 1.0f;
    float lod_scale = 1.0f;
    uint32_t debug_mode = lod_debug_clay;
    bool allow_void_solid = false;
    bool freeze_stream = false;
    bool run_error_pass = false;
    bool error_full_frame = false;
    bool emit_depth_diag = false;
    bool enable_ssao = false;
    float ssao_radius_mm = 7.0f;
    float ssao_strength = 0.55f;
    bool enable_hq_shadows = false;
};

struct LodRendererOptions {
    // 512^3 texels -> 64^3 = 262144 brick slots (256 MB VRAM).
    uint32_t slot_shift_x = 6;
    uint32_t slot_shift_y = 6;
    uint32_t slot_count_z = 64;
    uint32_t meta_pool_cap = 524288;
    uint32_t hash_table_pow2 = 20; // 1M buckets
    uint32_t max_bake_per_frame = 512;
    uint32_t evict_target_free_slots = 1024;
    uint32_t token_arena_words = 8388608;
    bool non_blocking_frames = false;
};

struct LodTailUpdate {
    uint32_t base_edit_offset = 0;
    uint32_t base_inst_offset = 0;
    uint32_t base_group_offset = 0;
    bool mark_subcell_hint = false;
    float stroke_min_radius_mm = 0.0f;
    uint32_t seed_target_level = 0xffffffffu;
    sdf::DirtyRegion seed_dirty;
};

// GPU-резидентный многоуровневый LOD рендерер (S5.2) без CPU readback в основном цикле.
class LodFp32Renderer {
public:
    LodFp32Renderer(uint32_t frame_width, uint32_t frame_height,
                    const LodRendererOptions& options = {});
    LodFp32Renderer(ID3D12Device* device, ID3D12CommandQueue* direct_queue,
                    uint32_t frame_width, uint32_t frame_height,
                    const LodRendererOptions& options = {});
    ~LodFp32Renderer();

    LodFp32Renderer(const LodFp32Renderer&) = delete;
    LodFp32Renderer& operator=(const LodFp32Renderer&) = delete;

    void set_matcap(std::span<const uint8_t> matcap_rgba);
    void set_materials(std::span<const MaterialGPU> materials);
    uint32_t material_count() const noexcept;
    void set_contours(std::span<const sdf_engine::ContourSegGPU> contours);
    uint32_t contour_count() const noexcept;

    // Wave 2 (P-034.2): Progressive Path-Traced HDR Render, IBL Equirectangular texture & OIDN 1.x integration
    void set_render_env(const sdf_engine::RenderEnvDesc& env);
    const sdf_engine::RenderEnvDesc& render_env() const noexcept;
    void reset_path_accumulation() noexcept;
    uint32_t path_sample_count() const noexcept;
    void set_ibl_texture(uint32_t width, uint32_t height, std::span<const float> rgba32f);
    bool readback_path_aux_buffers(uint32_t& out_w, uint32_t& out_h,
                                   std::vector<float>& out_color_rgb32f,
                                   std::vector<float>& out_albedo_rgb32f,
                                   std::vector<float>& out_normal_rgb32f);
    bool upload_oidn_denoised(uint32_t width, uint32_t height, std::span<const float> rgb32f, uint32_t spp_tag);
    LodSceneStats set_scene(const LodSceneData& scene, BenchGpuBudget* budget = nullptr);
    void set_paint_stamps(std::span<const PaintStampGPU> stamps);
    uint32_t paint_stamp_count() const noexcept;
    void force_min_lod_level(uint32_t min_level);
    const LodSceneData& scene() const noexcept;

    // Инкрементальное обновление изменённых правок на месте через EditBVH::refit + DirtyBounds.
    // При смене топологии (Intersect, выход за грубую сетку или >80% объёма) мягко переходит на полный путь.
    LodIncrementalStats update_edits_incremental(
        std::span<const std::pair<uint32_t, sdf_engine::Edit>> patches,
        bool wait_for_gpu = true,
        BenchGpuBudget* budget = nullptr);

    // Структурное обновление (добавление/удаление/Undo/группы) с сохранением кэша вне DirtyRegion.
    LodIncrementalStats apply_scene_dirty(
        const LodSceneData& updated_scene,
        const sdf::DirtyRegion& dirty,
        bool wait_for_gpu = true,
        BenchGpuBudget* budget = nullptr);

    // Быстрое хвостовое добавление сегментов мазка (BaseBVH + TailBVH + Direct Stroke-Seed).
    LodIncrementalStats append_edits_tail(
        const LodSceneData& updated_scene,
        const LodTailUpdate& tail,
        const sdf::DirtyRegion& dirty,
        bool wait_for_gpu = true,
        BenchGpuBudget* budget = nullptr);

    // Неблокирующий шаг рендера (FrameSlot ring без wait_fence до Present).
    LodStepStats render_step_async(const LodCameraParams& cam,
                                   bool diagnostic = false,
                                   bool copy_to_swapchain = false,
                                   IDXGISwapChain3* swapchain = nullptr,
                                   BenchGpuBudget* budget = nullptr);

    void present_async(IDXGISwapChain3* swapchain);
    void wait_idle();

    // Выполняет 1 шаг: [evict -> render_fp32_lod -> lod_request_prep -> ExecuteIndirect(select, bake) -> optional error].
    // Счётчики has_pending читаются ТОЛЬКО из уже завершённого ring readback слота (без stall).
    LodStepStats render_step(const LodCameraParams& cam,
                             bool diagnostic = false,
                             bool copy_to_swapchain = false,
                             IDXGISwapChain3* swapchain = nullptr,
                             BenchGpuBudget* budget = nullptr);

    // Выполняет шаги до сходимости LOD-пирамиды (для тестов/бенчмарков и оффлайн-съёмки).
    uint32_t converge(const LodCameraParams& cam, uint32_t max_steps = 64,
                      LodStepStats* out_last_stats = nullptr,
                      BenchGpuBudget* budget = nullptr);

    // Полная проверка ErrorVsOracle в 16 фазах Bayer поверх готового diag-буфера (безопасно для 4K batch budget).
    LodStepStats run_error_sweep_16(const LodCameraParams& cam, BenchGpuBudget* budget = nullptr);

    // Простой readback текущего кадра/диагностики для верификации/экспорта PNG.
    void readback_frame(std::vector<uint8_t>* out_rgba,
                        std::vector<LodDiagPixel>* out_diag = nullptr);

    // Изменяет разрешение выходной текстуры кадра и буфера диагностики с сохранением резидентного кэша кирпичей.
    void resize(uint32_t width, uint32_t height);

    // Zero-Copy интерфейс для UI (P5.0 / P-031 Wave B): frame_tex, diag_buf и точная камера последнего рендера.
    ID3D12Resource* output_texture() const noexcept;
    ID3D12Resource* diag_buffer() const noexcept;
    uint64_t output_generation() const noexcept;
    void transition_output_for_ui_read(ID3D12GraphicsCommandList* cmd_list);
    void transition_diag_for_ui_read(ID3D12GraphicsCommandList* cmd_list);
    const LodCameraParams& last_rendered_camera() const noexcept;
    uint32_t last_rendered_width() const noexcept;
    uint32_t last_rendered_height() const noexcept;

    // Копирует готовый frame_tex в текущий backbuffer swapchain и вызывает Present(0, 0).
    void present(IDXGISwapChain3* swapchain, double* out_present_ms = nullptr, BenchGpuBudget* budget = nullptr);

    // Чтение точных счётчиков GPU с ожиданием (для отчётов и юнит-тестов).
    LodStepStats read_latest_counters_blocking();
    LodStepStats latest_stats(bool poll_gpu = true, uint32_t* out_in_flight_renders = nullptr);
    bool consume_pending_full_rebuild() noexcept;

    uint32_t width() const noexcept;
    uint32_t height() const noexcept;

    // Помощники для изолированных аппаратных тестов S5.2:
    // запекает подмножество кирпичей на заданном уровне/координатах через тот же ExecuteIndirect пайплайн.
    void test_only_force_hash_lookup_batch(std::span<const BrickMetaGPU> seeded_entries);
    void test_only_read_hash_and_meta(std::vector<uint32_t>* out_hash,
                                      std::vector<BrickMetaGPU>* out_meta,
                                      std::vector<LodBakeJobGPU>* out_jobs = nullptr,
                                      std::vector<uint32_t>* out_arena = nullptr);
    void test_only_evict_subset_level_lt(uint32_t max_level_keep_checkerboard);

    struct LodBrickDigest {
        uint32_t key_lo;
        uint32_t key_hi;
        uint32_t meta_digest;
        uint32_t voxel_digest;
    };
    // Хэширует логические значения (sign, inBand, minmax, 512 int16 вокселей) всех валидных кирпичей k >= min_level (G5).
    std::vector<LodBrickDigest> test_only_hash_k4_bricks(uint32_t min_level = 4u, BenchGpuBudget* budget = nullptr);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace sdf_lod
