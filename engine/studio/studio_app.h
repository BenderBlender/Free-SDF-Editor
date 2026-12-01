#pragma once

#include "doc/document_compiler.h"
#include "doc/mcsg_codec.h"
#include "doc/scene_document.h"
#include "doc/studio_clipboard.h"
#include "doc/studio_history.h"
#include "kitbash/kitbash_library.h"
#include "studio_camera.h"
#include "studio_gizmo.h"
#include "studio_host.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace sdf_studio {

enum class FocusScope : uint8_t {
    Viewport = 0,
    Objects = 1,
    Stack = 2,
    Inspector = 3
};

enum class LeftPanelTab : int {
    Scene = 0,
    Create = 1,
    Sculpt = 2,
    View = 3,
    Browser = 4,
    Rig = 5
};

enum class RightModelTab : int {
    Shape = 0,
    Transform = 1,
    Shader = 2
};

enum class StudioWorkspace : int {
    Model = 0,
    Sculpt = 1,
    Rig = 2,
    Render = 3
};

class StudioApp {
public:
    explicit StudioApp(StudioHost& host);
    ~StudioApp();

    StudioApp(const StudioApp&) = delete;
    StudioApp& operator=(const StudioApp&) = delete;

    // Сброс на стартовую многодетальную сцену или пустой документ
    void build_default_probe_scene();
    void new_blank_document();

    // P5.1 / P5.2: Чтение, запись и живая синхронизация текстовых документов .mcsg / .sdfdoc
    bool load_document_file(const std::filesystem::path& path, std::string* out_error = nullptr);
    bool hot_reload_document_file(const std::filesystem::path& path,
                                  bool preserve_camera = true,
                                  bool preserve_selection = true,
                                  bool force_if_dirty = false,
                                  std::string* out_error = nullptr,
                                  bool* out_dirty_conflict = nullptr);
    bool save_document_file(const std::filesystem::path& path, bool as_sdfdoc, std::string* out_error = nullptr);
    const std::filesystem::path& current_doc_path() const noexcept { return current_doc_path_; }
    bool is_dirty() const noexcept { return history_.is_dirty(); }

    // Применение изменений документа к движку (опционально с записью в StudioHistory)
    bool sync_document_to_engine(const std::string& history_label = {},
                                 bool record_history = false,
                                 bool refocus_camera = false,
                                 std::string* out_error = nullptr);
    // Мгновенное обновление таблицы материалов/шейдеров на GPU без пересборки SDF-атласа (dirty == 0)
    void sync_materials_only_to_engine();
    bool eyedropper_armed() const noexcept { return eyedropper_armed_; }
    void set_eyedropper_armed(bool enabled) noexcept { eyedropper_armed_ = enabled; }

    // P5.2: Pick, выделение, Tab World/Shape, операции инстансов и Undo/Redo
    void select_object(uint32_t object_id, uint32_t op_id = 0) noexcept;
    void select_object_multi(uint32_t object_id, bool shift, bool ctrl) noexcept;
    void select_op_multi(uint32_t op_id, bool shift, bool ctrl) noexcept;
    void set_shape_mode(bool enabled) noexcept;
    void toggle_shape_mode() noexcept;
    const doc::PickMapping* pick_at_engine_pixel(uint32_t px, uint32_t py, bool shift = false, bool ctrl = false);
    const doc::PickMapping* pick_at_viewport_pos(float mouse_x, float mouse_y, bool shift = false, bool ctrl = false);
    bool create_folder_from_selection(bool empty_only = false);
    bool ungroup_selected_folder();
    bool center_selected_folder_pivot();
    bool group_selected_ops_in_stack(const std::string& mode = "", float blend_mm = 0.0f);
    bool ungroup_selected_stack_group();

    bool make_selected_unique();
    bool duplicate_selected_object();
    bool duplicate_selected();
    bool delete_selected();
    bool bake_selected_array(bool unique_groups = true);
    uint32_t last_picked_array_index() const noexcept { return last_picked_array_index_; }
    bool last_picked_array_from_object() const noexcept { return last_picked_array_from_object_; }
    bool copy_selected();
    bool cut_selected();
    bool paste_clipboard(bool as_instance = false, bool preserve_local = false);
    bool is_shape_target() const noexcept;
    void set_focus_scope(FocusScope scope) noexcept { focus_scope_ = scope; }
    FocusScope focus_scope() const noexcept { return focus_scope_; }
    void set_use_os_clipboard(bool enabled) noexcept { clipboard_.set_use_os_clipboard(enabled); }
    bool use_os_clipboard() const noexcept { return clipboard_.use_os_clipboard(); }
    void set_os_dialogs_disabled(bool disabled) noexcept { os_dialogs_disabled_ = disabled; }
    bool os_dialogs_disabled() const noexcept { return os_dialogs_disabled_; }
    uint64_t os_dialog_blocked_count() const noexcept { return os_dialog_blocked_count_; }
    const doc::StudioClipboard& clipboard() const noexcept { return clipboard_; }
    doc::StudioClipboard& clipboard_mut() noexcept { return clipboard_; }
    bool cut_tunnel_along_view(float radius_mm = 4.0f);
    bool drop_selected_to_floor();
    bool snap_selected_to_surface_at_pixel(uint32_t px, uint32_t py, bool record_history = true);
    bool snap_selected_to_surface_at_viewport_pos(float mouse_x, float mouse_y, bool record_history = true);
    bool begin_alt_orbit_at_pixel(uint32_t px, uint32_t py);
    bool set_object_res(uint32_t object_id, uint32_t new_res, bool record_history = true);
    bool undo();
    bool redo();

    // Wave 3 (P-034.3): Palette Drag-and-Drop placement, Align, Snap Object, Ref-D, Uniform Size, Lock Origin, BPoly editor
    bool place_primitive_at_surface_pixel(const std::string& prim,
                                          const std::string& mode,
                                          uint32_t px,
                                          uint32_t py,
                                          bool round_box = false,
                                          bool cone = false);
    bool place_primitive_at_viewport_pos(const std::string& prim,
                                         const std::string& mode,
                                         float mouse_x,
                                         float mouse_y,
                                         bool round_box = false,
                                         bool cone = false);
    bool align_selected(int axis, int align_mode);
    bool snap_object_to_floor_or_target();
    bool apply_ref_dimension(int axis, float target_mm);
    void set_uniform_scale_lock(bool locked) noexcept { uniform_size_lock_ = locked; }
    bool uniform_scale_lock() const noexcept { return uniform_size_lock_; }
    void set_lock_origin(bool locked) noexcept { lock_origin_ = locked; }
    bool lock_origin() const noexcept { return lock_origin_; }
    int32_t selected_bpoly_vertex() const noexcept { return sel_.bpoly_vert_idx; }
    void set_selected_bpoly_vertex(int32_t idx) noexcept { sel_.bpoly_vert_idx = idx; }
    doc::CurveEditSubMode tube_sub_mode() const noexcept { return sel_.tube_sub_mode; }
    void set_tube_sub_mode(doc::CurveEditSubMode mode) noexcept;
    int32_t selected_loft_station() const noexcept { return sel_.loft_station_idx; }
    void set_selected_loft_station(int32_t idx) noexcept;
    int32_t selected_loft_vertex() const noexcept { return sel_.loft_vert_idx; }
    void set_selected_loft_vertex(int32_t idx) noexcept { sel_.loft_vert_idx = idx; }
    bool is_unselected_overlay_point_hovered(const sdf_engine::CameraView& cam_view,
                                             const StudioViewportRect& vp,
                                             ImVec2 mouse_pos) const noexcept;

    // Wave 4 (P-034.4): Interactive View Cube, 3D Ruler, Render Mode Overlays (rm_wire/rm_mir/rm_gd/rm_bo) & Project Browser
    void set_show_wireframe(bool enabled) noexcept { overlay_cfg_.show_wireframe = enabled; }
    bool show_wireframe() const noexcept { return overlay_cfg_.show_wireframe; }
    void set_show_mirror_planes(bool enabled) noexcept { overlay_cfg_.show_mirror_planes = enabled; }
    bool show_mirror_planes() const noexcept { return overlay_cfg_.show_mirror_planes; }
    void set_show_bounds_outline(bool enabled) noexcept { show_bounds_outline_ = enabled; }
    bool show_bounds_outline() const noexcept { return show_bounds_outline_; }
    void set_ruler_active(bool active) noexcept;
    bool ruler_active() const noexcept { return ruler_active_; }
    bool pick_ruler_point_at_pixel(uint32_t px, uint32_t py);
    bool pick_ruler_point_at_viewport_pos(float mx, float my);
    void reset_ruler() noexcept { ruler_stage_ = 0u; }
    uint8_t ruler_stage() const noexcept { return ruler_stage_; }
    float ruler_distance_mm() const noexcept;
    std::array<float, 3> ruler_delta_mm() const noexcept;
    void snap_camera_to_view_cube(int view_id);
    void set_project_browser_open(bool open) noexcept;
    bool project_browser_open() const noexcept { return project_browser_open_; }
    void refresh_project_browser();
    const std::vector<std::filesystem::path>& project_browser_entries() const noexcept { return browser_entries_; }

    // P-036: Floating Kitbash Asset Library & Parametric Gear Inspector
    void set_kitbash_library_open(bool open) noexcept { kitbash_open_ = open; }
    bool kitbash_library_open() const noexcept { return kitbash_open_; }
    kitbash::KitbashLibrary& kitbash() noexcept { return kitbash_; }
    const kitbash::KitbashLibrary& kitbash() const noexcept { return kitbash_; }
    bool insert_kitbash_asset(size_t asset_idx,
                              bool as_new_object,
                              float scale_val,
                              bool scale_is_target_mm,
                              bool has_surface_hit = false,
                              std::array<float, 3> world_pos_yup = {0.0f, 0.0f, 0.0f},
                              std::array<float, 3> world_normal_yup = {0.0f, 1.0f, 0.0f});
    bool place_kitbash_asset_at_surface_pixel(size_t asset_idx, uint32_t px, uint32_t py);
    bool place_kitbash_asset_at_viewport_pos(size_t asset_idx, float mouse_x, float mouse_y);
    bool save_selection_to_kitbash(const doc::KitbashMeta& meta,
                                   bool single_op_mode,
                                   std::string* out_id = nullptr);

    // Один кадр UI + 3D Гизмо + Zero-Copy рендера. Возвращает true, если кадр отрисован.
    bool tick_frame(
        bool force_render = false,
        bool force_immediate_resize = false,
        const std::function<void(const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h)>& capture_cb = {});

    StudioCamera& camera() noexcept { return camera_; }
    const StudioCamera& camera() const noexcept { return camera_; }
    StudioGizmo& gizmo() noexcept { return gizmo_; }
    const StudioGizmo& gizmo() const noexcept { return gizmo_; }
    input::PenStrokeMachine& pen_machine() noexcept { return pen_machine_; }
    const input::PenStrokeMachine& pen_machine() const noexcept { return pen_machine_; }
    input::PenFinishResult process_pen_events(std::span<const input::PenPointerEvent> events,
                                                bool ui_blocking = false);

    const doc::SceneDocument& document() const noexcept { return doc_; }
    doc::SceneDocument& document_mut() noexcept { return doc_; }
    const doc::CompiledStudioScene& compiled_scene() const noexcept { return compiled_doc_; }
    const doc::SelectionState& selection() const noexcept { return sel_; }
    doc::SelectionState& selection_mut() noexcept { return sel_; }
    const doc::StudioHistory& history() const noexcept { return history_; }
    doc::StudioHistory& history_mut() noexcept { return history_; }

    StudioViewportRect last_viewport_rect() const noexcept { return last_vp_rect_; }
    void set_panel_widths(float left_w, float right_w) noexcept;
    void set_debug_view(sdf_engine::DebugView view) noexcept;
    void set_render_env(const sdf_engine::RenderEnvDesc& env);
    const sdf_engine::RenderEnvDesc& render_env() const noexcept { return render_env_; }
    void set_render_tab(int tab_idx) noexcept { render_tab_idx_ = std::clamp(tab_idx, 0, 3); }
    int render_tab() const noexcept { return render_tab_idx_; }
    void set_left_tab(LeftPanelTab tab) noexcept { req_left_tab_target_ = tab; request_left_tab_ = true; }
    LeftPanelTab left_tab() const noexcept { return left_tab_; }
    void set_right_model_tab(RightModelTab tab) noexcept { right_model_tab_ = tab; }
    RightModelTab right_model_tab() const noexcept { return right_model_tab_; }
    void set_workspace(StudioWorkspace ws) noexcept;
    StudioWorkspace workspace() const noexcept { return workspace_; }
    void set_profile_editor_open(bool open, int tab_idx = -1) noexcept;
    bool profile_editor_open() const noexcept { return profile_editor_open_; }
    void set_profile_grid_snap(bool enabled, float step = -1.0f) noexcept;
    bool profile_grid_snap() const noexcept { return prof_snap_grid_; }
    bool load_ibl_preset(int preset_idx, const std::filesystem::path& custom_path = {}, std::string* out_error = nullptr);
    bool save_render_png(const std::filesystem::path& path, std::string* out_error = nullptr);
    void reset_render_accumulation();
    void set_res_drives_lod(bool enabled) noexcept;
    bool res_drives_lod() const noexcept { return res_drives_lod_; }
    void set_show_grid(bool enabled) noexcept { overlay_cfg_.show_grid = enabled; }
    bool show_grid() const noexcept { return overlay_cfg_.show_grid; }
    void set_ssao_enabled(bool enabled) noexcept;
    bool ssao_enabled() const noexcept { return enable_ssao_; }
    void set_hq_shadows_enabled(bool enabled) noexcept;
    bool hq_shadows_enabled() const noexcept { return enable_hq_shadows_; }
    void set_surface_snap_enabled(bool enabled) noexcept { surface_snap_enabled_ = enabled; }
    bool surface_snap_enabled() const noexcept { return surface_snap_enabled_; }
    void set_snap_embed_mm(float mm) noexcept { snap_embed_mm_ = mm; }
    float snap_embed_mm() const noexcept { return snap_embed_mm_; }
    StudioOverlayParams& overlay_config_mut() noexcept { return overlay_cfg_; }
    const StudioOverlayParams& overlay_config() const noexcept { return overlay_cfg_; }
    float effective_lod_scale() const noexcept;
    double last_sync_ms() const noexcept { return last_sync_ms_; }
    const std::string& loaded_doc_name() const noexcept { return loaded_doc_name_; }
    const std::string& last_status_message() const noexcept { return last_status_; }
    bool pick_surface_excluding(const StudioRay& ray,
                                uint32_t exclude_op_id,
                                std::array<float, 3>& out_hit_world,
                                std::array<float, 3>& out_normal_world) const noexcept;

    // P5.4: Асинхронный отменяемый экспорт Dual Contouring .obj из потокобезопасного EngineProgramSnapshot
    bool start_async_export_obj(const std::filesystem::path& path, float spacing_mm = 0.2f);
    void cancel_export_obj();
    bool is_exporting_obj() const noexcept;
    bool has_completed_export_obj() const noexcept;
    sdf_engine::ExportObjStats last_export_stats() const;

    // P5.5: Конструктор существ (pose-lab-ragdoll)
    void build_creature_from_template(rig::CreatureTemplate tmpl, std::string_view pose_preset = "rest");
    bool build_creature_from_text(std::string_view description);
    bool load_creature_rig_json(const std::filesystem::path& path, std::string* out_error = nullptr);
    bool save_creature_rig_json(const std::filesystem::path& path, std::string* out_error = nullptr) const;
    bool set_creature_bone_pose(const std::string& bone_id, const rig::BonePose& pose, bool record_history = true);

private:
    struct ExportSharedState {
        std::atomic<bool> running{false};
        std::atomic<bool> cancel_req{false};
        std::atomic<bool> completed{false};
        std::atomic<float> fraction{0.0f};
        std::atomic<uint64_t> vertices{0};
        std::atomic<uint64_t> triangles{0};
        mutable std::mutex msg_mutex;
        std::string stage = "idle";
        std::string status_text;
        std::filesystem::path target_path;
        bool ok = false;
        bool cancelled = false;
        sdf_engine::ExportObjStats stats{};
    };

    void apply_magicacsg_style();
    void micro_rotate_selected(int axis_idx, float deg, const std::string& label);
    void snap_selected_rotation_to_nearest_90();
    void flip_selected_axis(int axis_idx);
    void poll_export_completion();
    void ensure_valid_selection() noexcept;
    void recompute_focus_bounds();
    void handle_viewport_fly(bool viewport_hovered);
    void handle_global_shortcuts(bool viewport_hovered);
    void copy_shape_attrs(const doc::CsgOpNode& op);
    void paste_shape_attrs(doc::CsgOpNode& op);
    void reset_shape_attrs(doc::CsgOpNode& op);
    void apply_material_preset(size_t mtl_idx, int preset_idx);
    void draw_top_toolbar();
    void draw_outliner_panel(float body_h);
    void draw_shared_target_stack(float child_h);
    void draw_op_node_tree(doc::GroupDef& grp, doc::CsgOpNode& op, int depth, int* pending_act = nullptr, int scope_depth = 0);
    void draw_inspector_panel(float body_h);
    void draw_sculpt_quick_hud(const StudioViewportRect& vp);
    void draw_status_bar(float status_h);
    void draw_material_shader_controls(doc::ObjectNode* obj, bool show_quick_bar);
    void draw_render_right_panel(doc::ObjectNode* obj);
    void draw_tube_profile_quick_controls(doc::CsgOpNode& op);
    void draw_profile_editor_window();
    void draw_curve_inspector(doc::CsgOpNode& op);
    bool draw_curve_overlay_and_handle_input(ImDrawList* dl,
                                             const sdf_engine::CameraView& cam_view,
                                             const StudioViewportRect& vp,
                                             bool viewport_hovered,
                                             bool gizmo_busy);
    void draw_array_inspector(doc::ArraySpec& arr,
                              bool& has_arr,
                              bool is_object,
                              uint32_t owner_id,
                              const char* id_prefix);
    void draw_live_transform_fields(doc::TransformTrs& tr,
                                    bool is_object,
                                    const char* id_prefix,
                                    const std::string& drag_label,
                                    bool* out_mark_t = nullptr,
                                    bool* out_mark_r = nullptr,
                                    bool* out_mark_s = nullptr,
                                    uint32_t owner_object_id = 0u,
                                    uint32_t owner_op_id = 0u);
    void draw_contour_inspector(doc::CsgOpNode& op);
    void draw_gear_inspector(doc::CsgOpNode& op);
    void draw_kitbash_library_window();
    bool draw_bpoly_overlay_and_handle_input(ImDrawList* dl,
                                             const sdf_engine::CameraView& cam_view,
                                             const StudioViewportRect& vp,
                                             bool viewport_hovered,
                                             bool gizmo_busy);
    bool draw_loft_sections_overlay_and_handle_input(ImDrawList* dl,
                                                     const sdf_engine::CameraView& cam_view,
                                                     const StudioViewportRect& vp,
                                                     bool viewport_hovered,
                                                     bool gizmo_busy);
    bool draw_view_cube_and_handle_input(ImDrawList* dl,
                                         const sdf_engine::CameraView& cam_view,
                                         const StudioViewportRect& vp,
                                         bool viewport_hovered);
    bool draw_ruler_and_bounds_overlay(ImDrawList* dl,
                                       const sdf_engine::CameraView& cam_view,
                                       const StudioViewportRect& vp,
                                       bool viewport_hovered,
                                       bool gizmo_busy);
    void draw_project_browser_tab();

    enum class StudioPathAction : uint8_t {
        None = 0,
        OpenDoc,
        SaveDocSdf,
        SaveDocMcsg,
        ExportObj,
        SavePng,
        OpenHdr,
        OpenRigJson,
        SaveRigJson,
        OpenRefImg,
        OpenFont,
        OpenSvg
    };
    void trigger_path_modal(StudioPathAction act, const char* title, const std::string& default_path, uint32_t target_op_id = 0u);
    bool apply_path_modal_action(StudioPathAction act, const std::filesystem::path& p);

    StudioHost& host_;
    StudioCamera camera_;
    StudioGizmo gizmo_;
    input::PenStrokeMachine pen_machine_;
    bool mouse_sculpt_active_ = false;
    bool freecam_enabled_ = false;
    bool surface_press_armed_ = false;
    bool surface_press_ctrl_ = false;
    bool surface_press_shift_ = false;
    bool surface_press_d_ = false;
    bool surface_array_dragging_ = false;
    uint32_t surface_array_count_ = 3u;
    std::array<float, 3> surface_array_origin_{0.0f, 0.0f, 0.0f};
    ImVec2 surface_press_pos_{0.0f, 0.0f};
    uint32_t last_picked_array_index_ = 0u;
    bool last_picked_array_from_object_ = false;
    float ui_fov_deg_ = 40.0f;
    LeftPanelTab left_tab_ = LeftPanelTab::Scene;
    bool request_left_tab_ = false;
    LeftPanelTab req_left_tab_target_ = LeftPanelTab::Scene;
    RightModelTab right_model_tab_ = RightModelTab::Shape;
    bool profile_editor_open_ = false;
    int profile_editor_tab_ = 0;
    bool prof_snap_grid_ = true;
    float prof_grid_step_ = 0.25f;
    int prof_edit_hole_idx_ = -1;
    int prof_sel_vert_idx_ = 0;
    int seg_sel_vert_idx_ = 0;
    bool prof_dragging_ = false;
    float prof_canvas_zoom_ = 1.0f;
    int rot_step_axis_ = 2; // Z axis default in MagicaCSG Z-up

    doc::SceneDocument doc_;
    doc::CompiledStudioScene compiled_doc_;
    doc::SelectionState sel_{};
    doc::StudioHistory history_;
    doc::StudioClipboard clipboard_;
    FocusScope focus_scope_ = FocusScope::Viewport;
    bool vp_rmb_dragged_ = false;
    std::array<float, 2> vp_rmb_press_pos_{0.0f, 0.0f};

    std::filesystem::path current_doc_path_;
    std::string loaded_doc_name_;
    std::string last_status_;
    std::string outliner_filter_;

    struct CopiedShapeAttrs {
        bool valid = false;
        std::string mode;
        std::string op;
        bool has_blend = false;
        float blend = 0.0f;
        uint8_t blend_style = 0;
        bool blend_chamfer = false;
        bool has_bevel = false, bevel_in_mm = false, has_bevel_pct = false;
        float bevel = 0.0f, bevel_pct = 0.0f;
        bool has_round_pct = false, has_round_v = false, round_in_mm = false;
        float round_pct = 0.0f, round_v = 0.0f;
        bool has_hole_pct = false, has_hole_v = false, hole_in_mm = false;
        float hole_pct = 0.0f, hole_v = 0.0f;
        bool has_cone_pct = false, has_cone_v = false, cone_in_mm = false, cone_iso = false;
        float cone_pct = 0.0f, cone_v = 0.0f;
        bool has_shell_pct = false, has_shell_v = false, shell_in_mm = false;
        float shell_pct = 0.0f, shell_v = 0.0f;
        bool has_star_pct = false;
        float star_pct = 0.0f;
        bool has_edge_chamfer = false, edge_chamfer_in_mm = false;
        float edge_chamfer_pct = 0.0f;
        bool has_top_w = false, has_top_v = false;
        float top_w_pct = 0.0f, top_v_pct = 0.0f;
        bool has_curved = false, jt_curved = false;
        bool has_power = false;
        float power = 2.0f;
        bool has_n_sides = false;
        int32_t n_sides = 6;
        bool has_half = false;
        uint32_t half_mask = 0;
        bool has_m_flag = false;
        int32_t m_flag = 0;
        bool has_lm = false;
        uint32_t lm_mask = 0;
        float rhombus_y_mid = 0.0f;
        bool has_rgb = false;
        std::array<uint8_t, 3> rgb{200u, 200u, 200u};
    } copied_shape_attrs_;

    float left_panel_w_ = 320.0f;
    float right_panel_w_ = 315.0f;
    bool continuous_render_ = false;
    bool camera_dirty_ = true;
    bool res_drives_lod_ = true;
    bool is_splitter_dragging_ = false;
    double last_sync_ms_ = 0.0;
    std::chrono::steady_clock::time_point last_vp_resize_tp_;
    StudioViewportRect last_vp_rect_{};
    sdf_engine::DebugView debug_view_ = sdf_engine::DebugView::Clay;
    std::array<float, 3> scene_focus_min_{-30.0f, -18.0f, -32.0f};
    std::array<float, 3> scene_focus_max_{30.0f, 28.0f, 32.0f};

    std::shared_ptr<ExportSharedState> export_state_;
    std::jthread export_thread_;
    uint8_t active_palette_idx_ = 0u;
    float export_spacing_mm_ = 0.2f;
    bool last_export_done_ = false;

    int creature_tmpl_idx_ = 0;
    std::string creature_prompt_ = "mech gibbon";
    std::string selected_bone_id_ = "chest";

    // Wave B: GPU Overlays, Reference Planes, SSAO, Surface Snap & Orbit-on-Cursor
    StudioOverlayParams overlay_cfg_{};
    bool enable_ssao_ = true;
    float ssao_radius_mm_ = 7.0f;
    float ssao_strength_ = 0.50f;
    bool surface_snap_enabled_ = false;
    float snap_embed_mm_ = 0.0f;
    bool surface_snap_dragging_ = false;
    bool alt_orbit_active_ = false;
    std::array<float, 3> alt_orbit_pivot_{0.0f, 0.0f, 0.0f};
    int ref_plane_slot_ = 0;
    bool enable_hq_shadows_ = false;
    bool curve_pt_snap_dragging_ = false;
    bool curve_pt_free_dragging_ = false;
    bool curve_pt_press_armed_ = false;
    int32_t curve_pt_drag_idx_ = -1;
    int32_t curve_pt_press_idx_ = -1;
    ImVec2 curve_pt_press_pos_{};
    std::array<float, 3> curve_pt_press_plane_n_{0.0f, 0.0f, 1.0f};
    std::array<float, 3> curve_pt_press_plane_p_{0.0f, 0.0f, 0.0f};
    bool eyedropper_armed_ = false;

    // Wave 2 (P-034.2): Progressive HDR Path Render state & MagicaCSG Matter/Light/Camera/Image tabs
    sdf_engine::DebugView last_model_view_ = sdf_engine::DebugView::Clay;
    int render_tab_idx_ = 0; // 0=Matter, 1=Light, 2=Camera, 3=Image
    int ibl_preset_idx_ = 0; // 0=None/Sky, 1=Venice Sunset, 2=River Road, 3=Custom
    std::string custom_ibl_path_;
    bool pick_focus_armed_ = false;
    sdf_engine::RenderEnvDesc render_env_{};
    bool render_env_dirty_ = true;
    uint32_t oidn_last_attempted_spp_ = 0u;

    // Wave 3 (P-034.3): Precision Transform, Align, Ref-D, Snap Object & Interactive BPoly Overlay state
    bool uniform_size_lock_ = false;
    bool lock_origin_ = false;
    int align_ref_mode_ = 0; // 0=Origin/Floor, 1=Target Object
    uint32_t align_target_obj_id_ = 0u;
    int ref_dim_axis_ = 0;
    float ref_dim_target_mm_ = 40.0f;
    bool bpoly_vert_dragging_ = false;
    bool bpoly_fillet_dragging_ = false;
    bool bpoly_vert_press_armed_ = false;
    bool bpoly_fillet_press_armed_ = false;
    int32_t bpoly_press_idx_ = -1;
    ImVec2 bpoly_press_pos_{};
    bool vp_point_deselect_armed_ = false;
    ImVec2 vp_point_deselect_press_pos_{};
    bool loft_vert_dragging_ = false;
    bool loft_vert_press_armed_ = false;
    int32_t loft_press_station_ = -1;
    int32_t loft_press_vert_ = -1;
    ImVec2 loft_press_pos_{};
    doc::EvaluatedTubeWorldFrame loft_drag_frame_{};
    std::array<float, 3> loft_drag_plane_n_{0.0f, 0.0f, 1.0f};

    // Wave 4 (P-034.4): Interactive View Cube, 3D Ruler, Bounds Outline & Project Browser state
    bool show_bounds_outline_ = false;
    bool ruler_active_ = false;
    uint8_t ruler_stage_ = 0u;
    std::array<float, 3> ruler_p0_{0.0f, 0.0f, 0.0f};
    std::array<float, 3> ruler_p1_{0.0f, 0.0f, 0.0f};
    bool project_browser_open_ = false;
    bool request_browser_tab_ = false;
    std::string browser_filter_;
    int browser_sel_idx_ = -1;
    std::vector<std::filesystem::path> browser_entries_;

    kitbash::KitbashLibrary kitbash_;
    bool kitbash_open_ = false;
    std::string kitbash_selected_cat_;
    std::string kitbash_search_;
    int kitbash_selected_idx_ = -1;
    bool kitbash_as_new_object_ = true;
    bool kitbash_scale_target_mm_ = false;
    float kitbash_insert_scale_ = 1.0f;
    bool kitbash_save_popup_open_ = false;
    char kitbash_save_name_[128] = "MyPart";
    char kitbash_save_cat_[128] = "Мои детали/Механика";
    char kitbash_save_tags_[128] = "custom, kitbash";
    int kitbash_save_policy_ = 0;
    int kitbash_save_pivot_ = 0;
    bool kitbash_save_single_op_ = false;

    // P-037: MODO-Hybrid UI/UX & Ergonomics state
    StudioWorkspace workspace_ = StudioWorkspace::Model;
    float top_chrome_h_ = 62.0f;
    int last_prof_tab_ = -1;
    std::string add_bool_mode_ = "union";
    bool pin_stack_in_tabs_ = true;
    bool quick_add_open_ = true;
    bool force_creature_header_open_ = false;
    uint32_t renaming_obj_id_ = 0u;
    char rename_obj_buf_[128] = "";
    bool renaming_obj_focus_pending_ = false;
    uint32_t renaming_op_id_ = 0u;
    char rename_op_buf_[128] = "";
    bool renaming_op_focus_pending_ = false;
    StudioPathAction pending_path_action_ = StudioPathAction::None;
    uint32_t pending_path_op_id_ = 0u;
    bool open_path_modal_pending_ = false;
    char path_modal_buf_[512] = "";
    std::string path_modal_title_;
    uint32_t csg_popup_op_id_ = 0u;
    bool open_csg_popup_req_ = false;
    bool show_secondary_modifiers_ = false;
    bool show_metrics_panel_ = false;

    // P-039: OS Dialog guard, Outliner splitter, Auto-scroll, Focus return & Unsaved confirm
    bool os_dialogs_disabled_ = false;
    uint64_t os_dialog_blocked_count_ = 0ull;
    float objects_list_h_ = 165.0f;
    uint32_t last_scrolled_obj_id_ = 0u;
    uint32_t last_scrolled_op_id_ = 0u;
    int32_t last_scrolled_curve_pt_ = -1;
    bool prev_want_text_input_ = false;
    bool confirm_new_doc_open_ = false;
    bool kitbash_match_active_res_ = true;

    // P-043: Hierarchy collapse state, Shift/Ctrl anchors & Multi-selection delta inspector
    std::unordered_set<uint32_t> collapsed_folder_ids_;
    std::unordered_set<uint32_t> collapsed_stack_op_ids_;
    uint32_t obj_sel_anchor_id_ = 0u;
    uint32_t op_sel_anchor_id_ = 0u;
    doc::SceneDocument multi_delta_base_doc_{};
    bool multi_delta_active_ = false;
    std::array<float, 3> multi_delta_t_{0.0f, 0.0f, 0.0f};
    std::array<float, 3> multi_delta_r_deg_{0.0f, 0.0f, 0.0f};
    float multi_delta_s_ = 1.0f;
};

} // namespace sdf_studio
