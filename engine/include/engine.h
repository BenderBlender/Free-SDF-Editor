#pragma once

#include "brick_program.h"
#include "sdf_types.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <hlsl++.h>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace sdf_engine {

using float3 = hlslpp::float3;
using EditID = uint32_t;
using GroupID = uint32_t;
using StrokeID = uint32_t;

inline constexpr GroupID kRootGroup = 0u;

struct StrokeDesc {
    Operation op = Operation::Union;
    BlendMode blend = BlendMode::Smooth;
    float blend_radius_k = 0.0f;
    float step_ratio = 0.45f;
    float min_step_mm = 0.25f;
    float max_step_mm = 8.0f;
    uint32_t seed_target_level = 0xffffffffu;
    EditMaterial material{};
};

struct StrokeSample {
    float3 position{0.0f, 0.0f, 0.0f};
    float radius_mm = 1.0f;
    uint64_t timestamp_qpc = 0;
};

struct SurfaceHit {
    float3 point{0.0f, 0.0f, 0.0f};
    float3 normal{0.0f, 0.0f, 1.0f};
};

template <typename T>
class Result {
public:
    static Result Ok(T value) { return Result(std::move(value)); }
    static Result Err(std::string message) { return Result(ErrorTag{}, std::move(message)); }

    bool ok() const noexcept { return ok_; }
    explicit operator bool() const noexcept { return ok_; }

    const T& value() const {
        if (!ok_) throw std::logic_error(error_);
        return value_;
    }
    T& value() {
        if (!ok_) throw std::logic_error(error_);
        return value_;
    }
    const std::string& error() const noexcept { return error_; }

private:
    struct ErrorTag {};
    explicit Result(T value) : ok_(true), value_(std::move(value)) {}
    Result(ErrorTag, std::string message) : ok_(false), error_(std::move(message)) {}

    bool ok_ = false;
    T value_{};
    std::string error_;
};

template <>
class Result<void> {
public:
    static Result Ok() { return Result(true, {}); }
    static Result Err(std::string message) { return Result(false, std::move(message)); }

    bool ok() const noexcept { return ok_; }
    explicit operator bool() const noexcept { return ok_; }
    const std::string& error() const noexcept { return error_; }

private:
    Result(bool ok, std::string message) : ok_(ok), error_(std::move(message)) {}

    bool ok_ = false;
    std::string error_;
};

enum class DebugView : uint32_t {
    Clay = 0,
    Bricks = 1,
    Levels = 2,
    Steps = 3,
    ErrorVsOracle = 4,
    Normals = 5,
    FrameBricks = 6,
    Shaded = 7,
    PathRender = 8,
};

struct EditDesc {
    PrimitiveType type = PrimitiveType::Box;
    Operation op = Operation::Union;
    BlendMode blend = BlendMode::None;
    float blend_radius_k = 0.0f;
    Transform transform{};
    float params[8]{};
    EditMaterial material{};
    float shell_half_mm = 0.0f;
};

struct CameraView {
    bool ortho = false;
    std::array<float, 3> eye{0.0f, 0.0f, -35.0f};
    std::array<float, 3> right{1.0f, 0.0f, 0.0f};
    std::array<float, 3> up{0.0f, 1.0f, 0.0f};
    std::array<float, 3> forward{0.0f, 0.0f, 1.0f};
    float near_t = 0.01f;
    float far_t = 10000.0f;
    float proj_scale_x = 0.5f;
    float proj_scale_y = 0.5f;
    float lod_scale = 1.0f;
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

struct FrameStats {
    double scene_update_ms = 0.0;
    double cpu_update_ms = 0.0;
    double invalidate_gpu_ms = 0.0;
    double bake_gpu_ms = 0.0;
    double edit_to_ready_ms = 0.0;
    double evict_gpu_ms = 0.0;
    double render_gpu_ms = 0.0;
    double stream_gpu_ms = 0.0;
    double error_gpu_ms = 0.0;
    double present_gpu_ms = 0.0;
    uint32_t coarse_bricks = 0;
    uint32_t k_top = 0;
    uint32_t accepted_bakes = 0;
    uint32_t raw_requests = 0;
    uint32_t dirty_jobs = 0;
    uint32_t dirty_boxes = 0;
    uint32_t has_pending = 0;
    uint32_t free_slots = 0;
    uint32_t max_atlas_slots = 0;
    uint32_t free_meta = 0;
    uint32_t max_meta_pool = 0;
    uint32_t tombstones = 0;
    uint32_t error_checked = 0;
    uint32_t error_within_half = 0;
    uint32_t select_overflow = 0;
    bool fell_back_to_full = false;
    uint32_t in_flight_renders = 0;
    uint32_t path_spp = 0;
    bool oidn_applied = false;
};

struct ExportProgress {
    float fraction = 0.0f;
    uint64_t vertices = 0;
    uint64_t triangles = 0;
    const char* stage = "idle";
};

struct ExportObjOptions {
    float spacing_mm = 0.2f;           // Размер ячейки Dual Contouring h (мм)
    float qef_lambda = 0.01f;          // Тихоновская регуляризация QEF (lambda)
    uint32_t max_triangles = 20000000u; // Ограничение G8 (<= 20M треугольников)
    bool write_normals = true;         // Записывать vn и индексы v//vn
    std::atomic<bool>* cancel = nullptr;
    std::function<void(const ExportProgress&)> progress{};
};

struct ExportObjStats {
    uint64_t grid_cells_total = 0;
    uint64_t active_blocks = 0;
    uint64_t active_cells = 0;
    uint64_t vertex_count = 0;
    uint64_t triangle_count = 0;
    double total_wall_ms = 0.0;
    double eval_ms = 0.0;
    double mesh_ms = 0.0;
    double write_ms = 0.0;
    bool cancelled = false;
};

struct EngineProgramSnapshot {
    std::vector<Edit> world_edits;
    std::vector<sdf::BrickInstruction> instructions;
    std::vector<ContourSegGPU> contours;
};

class Engine {
public:
    struct CreateParams {
        uint32_t max_edits = 100000;
        uint32_t max_groups = 1000;
        float max_object_size = 2000.0f; // mm
        uint32_t initial_width = 1280;
        uint32_t initial_height = 720;
        uint32_t max_bake_per_frame = 512;
        uint32_t evict_target_free_slots = 1024;
        uint32_t min_lod_level = 0;
        uint32_t min_coarse_level = 4;
        uint32_t max_coarse_level = 8;
        uint32_t max_coarse_bricks = 8192;
        float coarse_domain_pad_mm = 0.0f;
        uint32_t atlas_slot_shift_x = 6;
        uint32_t atlas_slot_shift_y = 6;
        uint32_t atlas_slot_count_z = 64;
        uint32_t meta_pool_cap = 524288;
        uint32_t hash_table_pow2 = 20;
        uint32_t token_arena_words = 8388608;
        bool wait_on_edit_sync = true;
        bool non_blocking_frames = false;
        bool diagnostic_capture = false;
        void* d3d12_device = nullptr;   // optional ID3D12Device*
        void* d3d12_queue = nullptr;    // optional ID3D12CommandQueue*
        void* dxgi_swapchain = nullptr; // optional IDXGISwapChain3*
        void* gpu_budget = nullptr;     // optional BenchGpuBudget*
    };

    explicit Engine(const CreateParams& params);
    Engine() : Engine(CreateParams{}) {}
    ~Engine();

    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;
    Engine(Engine&&) noexcept;
    Engine& operator=(Engine&&) noexcept;

    using EditID = sdf_engine::EditID;

    Result<EditID> add_edit(const EditDesc& desc);
    Result<void> modify_edit(EditID id, const EditDesc& desc);
    Result<void> remove_edit(EditID id);

    Result<void> begin_group(Transform t);
    Result<void> begin_group(Transform t, Operation op, BlendMode blend = BlendMode::None, float blend_k = 0.0f);
    Result<void> end_group();
    Result<void> set_group_transform(uint32_t group_id, Transform t);

    // Мазки пера Wacom (S8 / G4): вся последовательность сегментов RoundCone группируется в 1 узел с единым Undo.
    Result<StrokeID> begin_stroke(const StrokeDesc& desc = {});
    Result<void> add_stroke_samples(std::span<const StrokeSample> samples);
    Result<uint32_t> end_stroke();
    Result<void> cancel_stroke();
    bool has_active_stroke() const noexcept;
    size_t active_stroke_raw_sample_count() const noexcept;
    size_t active_stroke_segment_count() const noexcept;
    size_t stroke_count() const noexcept;

    uint32_t current_group_id() const noexcept;
    uint32_t last_group_id() const noexcept;

    Result<void> undo();
    Result<void> redo();
    bool can_undo() const noexcept;
    bool can_redo() const noexcept;

    // P5.1: Прямая синхронизация скомпилированного текстового документа (минуя внутренний undo_stack Engine).
    struct CompiledSceneInput {
        std::span<const Edit> world_edits;
        std::span<const EditID> gpu_to_edit_id;
        std::span<const sdf::BrickInstruction> instructions;
        std::span<const PaintStamp> paint_stamps{};
        std::span<const MaterialShaderDesc> materials{};
        std::span<const ContourSegGPU> contours{};
    };
    Result<void> apply_compiled_scene(const CompiledSceneInput& compiled);

    // Pure Spray Paint & Materials: обновление штампов и библиотеки материалов/шейдеров без ребейка SDF-атласа.
    void set_paint_stamps(std::span<const PaintStamp> stamps);
    uint32_t paint_stamp_count() const noexcept;
    void set_materials(std::span<const MaterialShaderDesc> materials);
    uint32_t material_count() const noexcept;
    void set_contours(std::span<const ContourSegGPU> contours);
    uint32_t contour_count() const noexcept;

    // Wave 2 (P-034.2): Progressive HDR Path Render environment, HDRI IBL & Intel OIDN 1.x
    void set_render_env(const RenderEnvDesc& env);
    const RenderEnvDesc& render_env() const noexcept;
    void reset_path_accumulation();
    uint32_t path_sample_count() const noexcept;
    bool load_ibl_hdr(const std::filesystem::path& path, std::string* out_error = nullptr);
    void set_ibl_rgba32f(uint32_t width, uint32_t height, std::span<const float> rgba32f);
    bool run_oidn_denoise(std::string* out_error = nullptr);
    bool oidn_available() noexcept;
    std::string oidn_status() noexcept;

    struct PickResult {
        float3 point;
        float3 normal;
        EditID edit;
        EditID replace_edit = 0u;
    };
    Result<PickResult> pick(uint32_t x, uint32_t y);
    Result<SurfaceHit> pick_surface_fast(uint32_t x, uint32_t y);
    Result<SurfaceHit> pick_surface_excluding(uint32_t x, uint32_t y, std::span<const EditID> excluded_edits);
    uint64_t pick_program_rebuild_count() const noexcept;

    void set_camera(const CameraView& cam);
    const CameraView& camera() const noexcept;
    void set_matcap(std::span<const uint8_t> matcap_rgba);
    void set_swapchain(void* dxgi_swapchain) noexcept;
    void set_diagnostic_capture(bool enabled) noexcept;

    void render(uint32_t width, uint32_t height);
    uint32_t converge(uint32_t width, uint32_t height, uint32_t max_steps = 64);
    void run_error_sweep_16();
    void present();

    // P5.0 / Wave B Zero-Copy Viewport: frame_tex, diag_buf, барьеры и камера последнего рендера.
    void* d3d12_output_texture() const noexcept;
    void* d3d12_diag_buffer() const noexcept;
    uint64_t output_generation() const noexcept;
    uint32_t output_width() const noexcept;
    uint32_t output_height() const noexcept;
    void transition_output_for_ui_read(void* d3d12_graphics_cmd_list);
    void transition_diag_for_ui_read(void* d3d12_graphics_cmd_list);
    CameraView last_rendered_camera() const noexcept;
    uint32_t last_rendered_width() const noexcept;
    uint32_t last_rendered_height() const noexcept;
    void set_debug_view(DebugView mode);
    DebugView debug_view() const noexcept;

    // Принудительно применяет накопленные изменения сцены (также вызывается автоматически в render/pick).
    void flush();
    void wait_idle();
    FrameStats stats() const noexcept;
    void readback_frame(std::vector<uint8_t>* out_rgba);
    std::vector<std::array<uint32_t, 4>> test_only_hash_k4_bricks(uint32_t min_level = 4u);

    // S9 / G8: Экспорт полигональной сетки в Wavefront OBJ (Dual Contouring + QEF Eigen Tikhonov).
    Result<EngineProgramSnapshot> snapshot_program() const;
    Result<ExportObjStats> export_obj(const std::string& path, const ExportObjOptions& options = {});

    size_t edit_count() const noexcept;
    size_t group_count() const noexcept;
    bool has_pending_edits() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace sdf_engine
