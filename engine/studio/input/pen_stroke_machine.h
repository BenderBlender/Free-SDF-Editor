#pragma once

#include "doc/scene_document.h"
#include "doc/studio_history.h"
#include "engine.h"
#include "studio_camera.h"
#include "studio_gizmo.h"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace sdf_studio::input {

struct PenToolConfig {
    bool enabled = false;
    float min_radius_mm = 0.65f;
    float max_radius_mm = 2.80f;
    float blend_k_mm = 1.60f;
    bool blend_chamfer = false;
    bool default_subtract = false;
    float pressure_gamma = 0.85f;
    bool lock_hit_plane = false;
    bool allow_air_sculpt = false;
    float min_click_drag_px = 4.0f;
    bool use_brush_color = false;
    std::array<uint8_t, 3> brush_rgb{220, 140, 90};
    bool paint_only = false;
    float paint_opacity = 0.85f;
    float paint_softness = 0.35f;
    float paint_rough = 0.35f;
    float paint_metal = 0.0f;
    bool paint_affect_pbr = true;
};

struct PenPointerEvent {
    enum class Kind : uint8_t {
        Down = 0,
        Move = 1,
        Up = 2,
        Cancel = 3,
    };
    Kind kind = Kind::Move;
    uint32_t pointer_id = 1;
    float client_x = 0.0f;
    float client_y = 0.0f;
    float pressure = 0.5f; // [0..1]
    bool barrel_or_eraser = false;
    bool alt_held = false;
    uint64_t timestamp_qpc = 0;
};

struct PenFinishResult {
    bool finished = false;
    bool committed = false;
    bool missed_surface = false;
    bool was_paint_only = false;
    uint32_t object_id = 0;
    uint32_t op_id = 0;
    uint32_t engine_segments = 0;
    uint32_t fallback_plane_samples = 0;
};

class PenStrokeMachine {
public:
    PenToolConfig& config() noexcept { return cfg_; }
    const PenToolConfig& config() const noexcept { return cfg_; }

    bool is_capturing() const noexcept { return active_; }
    uint32_t active_pointer_id() const noexcept { return active_pointer_id_; }
    size_t buffered_doc_samples() const noexcept { return world_doc_samples_.size(); }

    // Принимает 1 событие (или хронологическую серию из GetPointerPenInfoHistory).
    // Возвращает PenFinishResult если штрих завершился (Up / Cancel / ui_blocking / focus loss).
    PenFinishResult process_events(std::span<const PenPointerEvent> events,
                                   sdf_engine::Engine& engine,
                                   const StudioCamera& camera,
                                   const StudioViewportRect& vp_rect,
                                   doc::SceneDocument& doc,
                                   doc::StudioHistory& history,
                                   doc::SelectionState& sel,
                                   bool ui_blocking,
                                   std::string* out_error = nullptr);

    // Обязательная гарантия завершения активного штриха при потере фокуса, захвата или переключении инструмента.
    PenFinishResult force_end(sdf_engine::Engine& engine,
                              doc::SceneDocument& doc,
                              doc::StudioHistory& history,
                              doc::SelectionState& sel,
                              std::string* out_error = nullptr);

    float pressure_to_radius(float pressure) const noexcept;

private:
    bool eval_sample_world(const PenPointerEvent& ev,
                           sdf_engine::Engine& engine,
                           const StudioCamera& camera,
                           const StudioViewportRect& vp_rect,
                           std::array<float, 3>* out_pos,
                           bool* out_used_fallback,
                           bool force_pick_surface = false);

    PenToolConfig cfg_{};
    bool active_ = false;
    bool active_paint_ = false;
    bool active_subtract_ = false;
    bool started_on_surface_ = false;
    float down_client_x_ = 0.0f;
    float down_client_y_ = 0.0f;
    float max_drag_px_ = 0.0f;
    uint32_t active_pointer_id_ = 0;
    uint32_t target_obj_id_ = 0;
    uint32_t fallback_plane_hits_ = 0;
    bool stroke_has_rgb_ = false;
    std::array<uint8_t, 3> stroke_rgb_{200, 200, 200};
    std::vector<sdf_engine::PaintStamp> base_paint_stamps_;

    std::array<float, 3> plane_origin_{0.0f, 0.0f, 0.0f};
    std::array<float, 3> plane_normal_{0.0f, 0.0f, 1.0f};
    std::array<float, 3> last_doc_pt_{0.0f, 0.0f, 0.0f};
    float last_doc_r_ = 0.0f;
    bool has_last_doc_pt_ = false;

    doc::SceneDocument before_doc_{};
    doc::SelectionState before_sel_{};
    std::vector<doc::StrokeSampleNode> world_doc_samples_;
};

} // namespace sdf_studio::input
