#pragma once

#include "doc/scene_document.h"
#include "doc/studio_history.h"
#include "engine.h"
#include "imgui.h"

#include <array>
#include <cstdint>

namespace sdf_studio {

struct StudioViewportRect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;

    constexpr bool valid() const noexcept { return w > 1.0f && h > 1.0f; }
    constexpr bool contains(float px, float py) const noexcept {
        return valid() && px >= x && px < (x + w) && py >= y && py < (y + h);
    }
};

enum class GizmoTool {
    Composite = 0,
    Translate,
    Rotate,
    Scale,
};

enum class GizmoSpace {
    World = 0,
    Local,
    Screen,
};

enum class GizmoPivotMode {
    SelectionCenter = 0,
    ActiveItem,
};

enum class GizmoHandle : uint8_t {
    None = 0,
    AxisX,
    AxisY,
    AxisZ,
    PlaneXY,
    PlaneXZ,
    PlaneYZ,
    UniformCenter,
    RotX,
    RotY,
    RotZ,
    RotScreen,
    ScaleX,
    ScaleY,
    ScaleZ,
    SurfaceMicroRotate,
    SurfaceFreeMove,
};

struct StudioRay {
    std::array<float, 3> o{0.0f, 0.0f, 0.0f};
    std::array<float, 3> d{0.0f, 0.0f, -1.0f};
};

struct GizmoFrame {
    bool valid = false;
    std::array<float, 3> origin_world{0.0f, 0.0f, 0.0f};
    // Column basis vectors in Engine Y-up world space [X, Y, Z]
    std::array<std::array<float, 3>, 3> axes_world{{
        {1.0f, 0.0f, 0.0f},
        {0.0f, 1.0f, 0.0f},
        {0.0f, 0.0f, 1.0f},
    }};
};

struct GizmoUpdateResult {
    bool hovered = false;
    bool wants_mouse = false;
    bool drag_started = false;
    bool drag_updated = false;
    bool drag_committed = false;
    bool drag_cancelled = false;
    std::string drag_label;
};

// Coordinate conversion & picking helpers shared cleanly across UI and tests
bool viewport_to_engine_pixel(const StudioViewportRect& vp,
                              uint32_t engine_w,
                              uint32_t engine_h,
                              float mouse_x,
                              float mouse_y,
                              uint32_t& out_px,
                              uint32_t& out_py) noexcept;

StudioRay screen_ray(const sdf_engine::CameraView& cam,
                     const StudioViewportRect& vp,
                     float mouse_x,
                     float mouse_y) noexcept;

bool project_world_to_screen(const sdf_engine::CameraView& cam,
                             const StudioViewportRect& vp,
                             const std::array<float, 3>& world_p,
                             ImVec2& out_screen) noexcept;

// SceneDocument <-> Engine World (Y-up) transform bridge
GizmoFrame compute_selection_world_frame(const doc::SceneDocument& doc,
                                         const doc::SelectionState& sel,
                                         GizmoSpace space,
                                         GizmoPivotMode pivot_mode = GizmoPivotMode::SelectionCenter) noexcept;

bool apply_selection_world_translation(doc::SceneDocument& doc,
                                       const doc::SelectionState& sel,
                                       const std::array<float, 3>& delta_world) noexcept;

bool apply_selection_world_rotation(doc::SceneDocument& doc,
                                    const doc::SelectionState& sel,
                                    const std::array<float, 3>& axis_world,
                                    float angle_rad,
                                    const std::array<float, 3>* pivot_world_override = nullptr) noexcept;

bool apply_selection_axis_scale(doc::SceneDocument& doc,
                                const doc::SelectionState& sel,
                                int axis_idx,
                                float factor,
                                const std::array<float, 3>* pivot_world_override = nullptr) noexcept;

bool world_to_op_local_point(const doc::SceneDocument& doc,
                             uint32_t obj_id,
                             uint32_t op_id,
                             const std::array<float, 3>& world_p,
                             std::array<float, 3>& out_local,
                             uint8_t mirror_copy_mask = 0u) noexcept;

bool op_local_to_world_point(const doc::SceneDocument& doc,
                             uint32_t obj_id,
                             uint32_t op_id,
                             const std::array<float, 3>& local_p,
                             std::array<float, 3>& out_world,
                             uint8_t mirror_copy_mask = 0u) noexcept;

// Extract / assign UI Euler angles (degrees, XYZ intrinsic/extrinsic) for doc.r basis
std::array<float, 3> basis_to_euler_deg(const std::array<float, 9>& r_cols) noexcept;
std::array<float, 9> euler_deg_to_basis(const std::array<float, 3>& deg, bool mirror_x_det = false) noexcept;

class StudioGizmo {
public:
    static constexpr float kHitThresholdPx = 14.0f;

    void set_tool(GizmoTool t) noexcept { tool_ = t; }
    GizmoTool tool() const noexcept { return tool_; }

    void set_space(GizmoSpace s) noexcept { space_ = s; }
    GizmoSpace space() const noexcept { return space_; }
    void toggle_space() noexcept {
        space_ = (space_ == GizmoSpace::World) ? GizmoSpace::Local : GizmoSpace::World;
    }

    void set_pivot_mode(GizmoPivotMode m) noexcept { pivot_mode_ = m; }
    GizmoPivotMode pivot_mode() const noexcept { return pivot_mode_; }
    void toggle_pivot_mode() noexcept {
        pivot_mode_ = (pivot_mode_ == GizmoPivotMode::SelectionCenter) ? GizmoPivotMode::ActiveItem : GizmoPivotMode::SelectionCenter;
    }

    void set_snap_enabled(bool enabled) noexcept { snap_enabled_ = enabled; }
    bool snap_enabled() const noexcept { return snap_enabled_; }
    float translate_snap_mm = 1.0f;
    float rotate_snap_deg = 15.0f;
    float scale_snap = 0.05f;

    bool is_dragging() const noexcept { return active_handle_ != GizmoHandle::None; }
    bool is_array_dragging() const noexcept { return active_handle_ != GizmoHandle::None && array_drag_active_; }
    uint32_t array_drag_count() const noexcept { return array_drag_count_; }
    void adjust_array_drag_count(int delta) noexcept {
        const int next = static_cast<int>(array_drag_count_) + delta;
        array_drag_count_ = static_cast<uint32_t>(std::clamp(next, 2, static_cast<int>(doc::kMaxArrayInstancesPerNode)));
    }
    GizmoHandle hovered_handle() const noexcept { return hovered_handle_; }
    GizmoHandle active_handle() const noexcept { return active_handle_; }
    float last_feedback_angle_deg() const noexcept { return last_feedback_angle_deg_; }
    const char* drag_feedback_text() const noexcept { return drag_feedback_text_; }

    // Pure CPU screen hit-test <= kHitThresholdPx (exposed for automated workflow tests)
    GizmoHandle hit_test(const GizmoFrame& frame,
                         const sdf_engine::CameraView& cam,
                         const StudioViewportRect& vp,
                         float mouse_x,
                         float mouse_y,
                         bool suppress_uniform_center = false) const noexcept;

    GizmoUpdateResult update_and_draw(ImDrawList* draw_list,
                                      const sdf_engine::CameraView& cam,
                                      const StudioViewportRect& vp,
                                      bool viewport_hovered,
                                      doc::SceneDocument& doc,
                                      const doc::SelectionState& sel,
                                      bool suppress_uniform_center = false);

    void reset_drag() noexcept;

    // Start surface Free Micro-Rotate or Ctrl+Drag Free Move directly on an already-selected shape/object
    bool begin_surface_drag(GizmoHandle mode,
                            const sdf_engine::CameraView& cam,
                            const doc::SceneDocument& doc,
                            const doc::SelectionState& sel,
                            ImVec2 start_mouse) noexcept;

    // D + LMB Drag + Wheel: линейное интерактивное создание/изменение массива без срабатывания micro
    bool begin_array_free_drag(const sdf_engine::CameraView& cam,
                               const doc::SceneDocument& doc,
                               const doc::SelectionState& sel,
                               ImVec2 start_mouse) noexcept;

private:
    float axis_length_world(const GizmoFrame& frame, const sdf_engine::CameraView& cam) const noexcept;
    std::array<std::array<float, 3>, 3> current_drag_axes(const GizmoFrame& frame) const noexcept;
    std::array<std::array<float, 3>, 3> resolved_axes(const GizmoFrame& frame, const sdf_engine::CameraView& cam) const noexcept;

    GizmoTool tool_ = GizmoTool::Composite;
    GizmoSpace space_ = GizmoSpace::World;
    GizmoPivotMode pivot_mode_ = GizmoPivotMode::SelectionCenter;
    bool snap_enabled_ = false;
    float last_feedback_angle_deg_ = 0.0f;
    char drag_feedback_text_[64]{};

    GizmoHandle hovered_handle_ = GizmoHandle::None;
    GizmoHandle active_handle_ = GizmoHandle::None;

    doc::SceneDocument drag_base_doc_{};
    doc::SelectionState drag_sel_{};
    GizmoFrame drag_start_frame_{};
    std::array<float, 3> active_drag_delta_world_{0.0f, 0.0f, 0.0f};
    std::array<float, 3> drag_start_point_{0.0f, 0.0f, 0.0f};
    std::array<float, 3> drag_start_vec_{1.0f, 0.0f, 0.0f};
    float drag_start_axis_t_ = 0.0f;
    ImVec2 drag_start_mouse_{0.0f, 0.0f};
    bool has_drag_start_point_ = false;

    bool array_drag_active_ = false;
    uint32_t array_drag_count_ = 3u;
    std::array<float, 3> array_drag_last_delta_world_{0.0f, 0.0f, 0.0f};
    float array_drag_last_angle_rad_ = 0.0f;
    bool array_drag_has_end_ = false;
};

} // namespace sdf_studio
