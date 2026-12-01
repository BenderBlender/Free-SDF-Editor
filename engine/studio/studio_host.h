#pragma once

#include "engine.h"
#include "imgui.h"
#include "sdf_version.h"
#include "input/pen_stroke_machine.h"
#include "input/space_nav_hid.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace sdf_studio {

struct StudioReferencePlane {
    bool enabled = false;
    std::array<float, 3> center_world{0.0f, 15.0f, 0.0f};
    std::array<float, 3> right_world{1.0f, 0.0f, 0.0f};
    std::array<float, 3> up_world{0.0f, 1.0f, 0.0f};
    float half_w_mm = 30.0f;
    float half_h_mm = 30.0f;
    float front_alpha = 0.72f;
    float back_alpha = 0.25f;
    std::string source_name;
};

struct StudioOverlayParams {
    bool show_grid = true;
    float grid_minor_mm = 10.0f;
    float grid_major_mm = 100.0f;
    float grid_radius_mm = 400.0f;
    bool show_brush_ring = false;
    bool pen_sub_mode = false;
    bool pen_paint_mode = false;
    bool pen_allow_air = false;
    float mouse_px = 0.0f;
    float mouse_py = 0.0f;
    float brush_radius_mm = 2.8f;
    std::array<uint8_t, 4> brush_rgba{255, 190, 90, 255};
    bool show_gizmo_guides = false;
    std::array<float, 3> gizmo_origin_world{0.0f, 0.0f, 0.0f};
    float gizmo_scale_mm = 18.0f;
    std::array<float, 3> gizmo_axis_x{1.0f, 0.0f, 0.0f};
    std::array<float, 3> gizmo_axis_y{0.0f, 1.0f, 0.0f};
    std::array<float, 3> gizmo_axis_z{0.0f, 0.0f, 1.0f};
    std::array<StudioReferencePlane, 3> ref_planes{};
    bool show_wireframe = false;
    bool show_mirror_planes = true;
    uint32_t mirror_mask = 0u;
    std::array<float, 3> mirror_origin_world{0.0f, 0.0f, 0.0f};
    std::array<float, 3> mirror_axis_x{1.0f, 0.0f, 0.0f};
    std::array<float, 3> mirror_axis_y{0.0f, 1.0f, 0.0f};
    std::array<float, 3> mirror_axis_z{0.0f, 0.0f, 1.0f};
    float mirror_extent_mm = 32.0f;
};

struct StudioHostOptions {
    uint32_t width = 1600;
    uint32_t height = 960;
    bool visible = true;
    bool enable_debug_layer = false;
    bool vsync = true;
    std::wstring title = SDF_STUDIO_WINDOW_TITLE;
};

class StudioHost {
public:
    explicit StudioHost(const StudioHostOptions& options = {});
    ~StudioHost();

    StudioHost(const StudioHost&) = delete;
    StudioHost& operator=(const StudioHost&) = delete;

    // Обработка Win32 очереди сообщений. Возвращает false при WM_QUIT.
    bool poll_events();
    void request_close();

    // Начало нового UI-кадра ImGui. Возвращает false, если окно свёрнуто (0x0).
    bool begin_ui_frame();

    // Zero-Copy рендер вьюпорта в frame_tex и обновление SRV в куче ImGui без CPU readback.
    ImTextureID ensure_viewport_rendered(uint32_t viewport_w, uint32_t viewport_h,
                                         bool allow_resize_now, bool force_render);

    // Атлас процедурных 2D-SDF иконок (1024x1024, 4 mips) в зарезервированном SRV слоте #7.
    ImTextureID icon_atlas_texture_id() const noexcept;

    // Финализация ImGui DrawData, переход frame_tex в PIXEL_SHADER_RESOURCE и Present.
    void end_ui_frame_and_present(
        const std::function<void(const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h)>& capture_cb = {});

    void wait_gpu_idle();

    // Программный ресайз (используется из WM_SIZE и автотестов).
    void handle_window_resize(uint32_t new_w, uint32_t new_h);

    sdf_engine::Engine& engine() noexcept;
    const sdf_engine::Engine& engine() const noexcept;

    uint32_t window_width() const noexcept;
    uint32_t window_height() const noexcept;
    bool is_minimized() const noexcept;
    bool vsync() const noexcept;
    void set_vsync(bool enabled) noexcept;

    uint32_t active_viewport_width() const noexcept;
    uint32_t active_viewport_height() const noexcept;
    uint32_t srv_heap_capacity() const noexcept;
    uint64_t bound_srv_generation() const noexcept;
    uint64_t viewport_resize_count() const noexcept;

    // Проверка сообщений D3D12 Debug Layer (для тестов и диагностики).
    bool debug_layer_active() const noexcept;
    uint64_t debug_error_and_warning_count() const;
    std::vector<std::string> drain_debug_messages();

    void* hwnd() const noexcept;
    bool readback_viewport_rgba(std::vector<uint8_t>* out_rgba, uint32_t* out_w, uint32_t* out_h);

    // P5.3: WM_INPUT SpaceNavigator & WM_POINTER Wacom queue + frame timing
    input::SpaceNavHid& space_nav() noexcept;
    void set_pen_capture_predicate(std::function<bool(float client_x, float client_y)> pred);
    std::vector<input::PenPointerEvent> drain_pen_events();
    bool window_focused() const noexcept;
    float last_delta_time_sec() const noexcept;
    uint64_t qpc_now() const noexcept;
    uint64_t qpc_freq() const noexcept;

    // GPU Z-Overlay параметры (Ground Grid, 3D Brush Ring по diag_buf, Reference Planes, Soft Gizmo Guides)
    void set_overlay_params(const StudioOverlayParams& params) noexcept;
    const StudioOverlayParams& overlay_params() const noexcept;
    bool set_reference_plane_rgba(uint32_t slot_idx,
                                  uint32_t img_w,
                                  uint32_t img_h,
                                  std::span<const uint8_t> rgba,
                                  std::string* out_error = nullptr);
    bool load_reference_plane_image(uint32_t slot_idx,
                                    const std::filesystem::path& path,
                                    uint32_t* out_img_w = nullptr,
                                    uint32_t* out_img_h = nullptr,
                                    std::string* out_error = nullptr);

    // Детерминированная эмуляция позиции курсора и модификаторов для headless UI-тестов.
    void set_test_mouse_pos(float client_x, float client_y) noexcept;
    void clear_test_mouse_pos() noexcept;
    void set_test_key_modifiers(bool ctrl, bool shift, bool alt) noexcept;
    void clear_test_key_modifiers() noexcept;

    // P-036: 2D Атлас миниатюр китбаша (2048x2048/128x128 = 256 карт на 1 SRV слот, до 4 страниц в слотах #8..#11)
    bool acquire_kitbash_thumb_slot(uint32_t cell_index,
                                    ImTextureID* out_tex_id,
                                    std::array<float, 4>* out_uv01);
    bool upload_kitbash_thumb_rgba(uint32_t cell_index,
                                   uint32_t w,
                                   uint32_t h,
                                   const uint8_t* rgba);
    bool render_scene_thumbnail_rgba(const sdf_engine::Engine::CompiledSceneInput& compiled_scene,
                                     const std::array<float, 3>& bounds_min,
                                     const std::array<float, 3>& bounds_max,
                                     std::vector<uint8_t>& out_rgba);
    static bool save_png_rgba(const std::filesystem::path& path,
                              uint32_t w,
                              uint32_t h,
                              std::span<const uint8_t> rgba,
                              std::string* out_error = nullptr);
    static bool load_png_rgba(const std::filesystem::path& path,
                              uint32_t& out_w,
                              uint32_t& out_h,
                              std::vector<uint8_t>& out_rgba,
                              std::string* out_error = nullptr);

    // Scancode -> Win32 VK маппинг для Ctrl+клавиш при IME/VK_PROCESSKEY на любой раскладке.
    static uint32_t map_scancode_to_win32_vk(uint32_t scancode) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace sdf_studio
