#include "studio_app.h"
#include "studio_host.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <vector>

namespace {

struct PixelStats {
    uint64_t count = 0;
    uint64_t non_black = 0;
    uint32_t luma_span = 0;
};

PixelStats measure_rect_stats(const std::vector<uint8_t>& rgba, uint32_t img_w, uint32_t img_h,
                              int x0, int y0, int x1, int y1) {
    PixelStats st{};
    const int cx0 = std::clamp(x0, 0, static_cast<int>(img_w));
    const int cy0 = std::clamp(y0, 0, static_cast<int>(img_h));
    const int cx1 = std::clamp(x1, cx0, static_cast<int>(img_w));
    const int cy1 = std::clamp(y1, cy0, static_cast<int>(img_h));

    uint32_t min_l = 255u * 3u;
    uint32_t max_l = 0u;
    for (int y = cy0; y < cy1; ++y) {
        for (int x = cx0; x < cx1; ++x) {
            const size_t idx = (size_t(y) * img_w + size_t(x)) * 4u;
            const uint32_t l = uint32_t(rgba[idx + 0]) + uint32_t(rgba[idx + 1]) + uint32_t(rgba[idx + 2]);
            min_l = std::min(min_l, l);
            max_l = std::max(max_l, l);
            if (l > 30u) ++st.non_black;
            ++st.count;
        }
    }
    st.luma_span = (max_l >= min_l) ? (max_l - min_l) : 0u;
    return st;
}

} // namespace

TEST_CASE("P5.0 Zero-Copy D3D12+ImGui viewport renders cleanly and survives 100 resizes + 0x0",
          "[sdf_studio][p50][hardware]") {
    sdf_studio::StudioHostOptions opts{};
    opts.width = 1280;
    opts.height = 720;
    opts.visible = false;
    opts.enable_debug_layer = true;
    opts.vsync = false;

    sdf_studio::StudioHost host(opts);
    sdf_studio::StudioApp app(host);

    REQUIRE(host.engine().edit_count() >= 7u);

    std::vector<uint8_t> captured;
    uint32_t cap_w = 0, cap_h = 0;

    // 1. Converge initial LOD frames
    for (int f = 0; f < 16; ++f) {
        REQUIRE(host.poll_events());
        const bool want_cap = (f == 15);
        REQUIRE(app.tick_frame(true, true, [&](const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h) {
            if (want_cap) {
                captured = rgba;
                cap_w = w;
                cap_h = h;
            }
        }));
    }

    REQUIRE(cap_w == 1280u);
    REQUIRE(cap_h == 720u);
    REQUIRE(host.active_viewport_width() > 300u);
    REQUIRE(host.active_viewport_height() > 300u);
    REQUIRE(host.bound_srv_generation() >= 1ull);

    const auto vp_rect = app.last_viewport_rect();
    const auto vp_stats = measure_rect_stats(
        captured, cap_w, cap_h,
        static_cast<int>(vp_rect.x) + 16,
        static_cast<int>(vp_rect.y) + 64, // Below HUD badge
        static_cast<int>(vp_rect.x + vp_rect.w) - 16,
        static_cast<int>(vp_rect.y + vp_rect.h) - 16);
    REQUIRE(vp_stats.count > 10000u);
    REQUIRE(vp_stats.non_black > 5000u);
    REQUIRE(vp_stats.luma_span > 120u);

    const auto left_ui_stats = measure_rect_stats(captured, cap_w, cap_h, 0, 40, 200, 300);
    REQUIRE(left_ui_stats.count > 1000u);
    REQUIRE(left_ui_stats.luma_span > 40u);

    const uint64_t gen_before = host.bound_srv_generation();

    // 2. 100 resize stress cycles including 0x0 minimize and 720p <-> 1440p transitions
    struct ResizeCase {
        uint32_t w;
        uint32_t h;
        float left_w;
        float right_w;
    };
    const std::array<ResizeCase, 5> pattern{{
        {1280u, 720u, 220.0f, 240.0f},
        {2560u, 1440u, 320.0f, 340.0f},
        {0u, 0u, 260.0f, 290.0f}, // Minimized window guard
        {1920u, 1080u, 260.0f, 280.0f},
        {960u, 640u, 180.0f, 200.0f},
    }};

    for (int iter = 0; iter < 100; ++iter) {
        const auto& c = pattern[static_cast<size_t>(iter) % pattern.size()];
        host.handle_window_resize(c.w, c.h);
        if (c.w == 0u || c.h == 0u) {
            REQUIRE(host.is_minimized());
            REQUIRE_FALSE(app.tick_frame(false, false));
            continue;
        }
        app.set_panel_widths(c.left_w, c.right_w);
        app.camera().orbit(2.5f, 0.5f);
        REQUIRE(app.tick_frame(true, true));
    }

    // Restore 1600x900 and verify clean frame after 100 resizes
    host.handle_window_resize(1600u, 900u);
    app.set_panel_widths(260.0f, 290.0f);
    std::vector<uint8_t> final_rgba;
    uint32_t final_w = 0, final_h = 0;
    for (int f = 0; f < 4; ++f) {
        const bool cap = (f == 3);
        REQUIRE(app.tick_frame(true, true, [&](const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h) {
            if (cap) {
                final_rgba = rgba;
                final_w = w;
                final_h = h;
            }
        }));
    }

    REQUIRE(final_w == 1600u);
    REQUIRE(final_h == 900u);
    REQUIRE(host.bound_srv_generation() > gen_before + 10ull);

    const auto final_vp = app.last_viewport_rect();
    const auto final_stats = measure_rect_stats(
        final_rgba, final_w, final_h,
        static_cast<int>(final_vp.x) + 16,
        static_cast<int>(final_vp.y) + 64,
        static_cast<int>(final_vp.x + final_vp.w) - 16,
        static_cast<int>(final_vp.y + final_vp.h) - 16);
    REQUIRE(final_stats.luma_span > 120u);

    host.wait_gpu_idle();
    if (host.debug_layer_active()) {
        const uint64_t bad = host.debug_error_and_warning_count();
        if (bad > 0ull) {
            const auto msgs = host.drain_debug_messages();
            for (const auto& m : msgs) {
                std::cerr << "[D3D12 DEBUG] " << m << "\n";
            }
        }
        REQUIRE(bad == 0ull);
    }
}

TEST_CASE("Probe_Diagnostics_Expose verifies Steps, FrameBricks and Atlas Pool Thermometer under D3D12 Debug Layer",
          "[sdf_studio][viewport][wave_a]") {
    sdf_studio::StudioHostOptions opts{};
    opts.width = 1280;
    opts.height = 720;
    opts.visible = false;
    opts.vsync = false;
    opts.enable_debug_layer = true;
    sdf_studio::StudioHost host(opts);
    sdf_studio::StudioApp app(host);

    auto render_view_and_capture = [&](sdf_engine::DebugView view) -> std::vector<uint8_t> {
        app.set_debug_view(view);
        std::vector<uint8_t> out;
        for (int f = 0; f < 4; ++f) {
            app.tick_frame(true, true, [&](const std::vector<uint8_t>& rgba, uint32_t, uint32_t) {
                if (f == 3) out = rgba;
            });
        }
        return out;
    };

    const std::vector<uint8_t> img_clay = render_view_and_capture(sdf_engine::DebugView::Clay);
    const std::vector<uint8_t> img_steps = render_view_and_capture(sdf_engine::DebugView::Steps);
    const std::vector<uint8_t> img_bke = render_view_and_capture(sdf_engine::DebugView::FrameBricks);

    REQUIRE(img_clay.size() == 1280u * 720u * 4u);
    REQUIRE(img_steps.size() == img_clay.size());
    REQUIRE(img_bke.size() == img_clay.size());
    REQUIRE(img_steps != img_clay);

    const auto st = host.engine().stats();
    REQUIRE(st.max_atlas_slots > 0u);
    REQUIRE(st.max_meta_pool > 0u);
    REQUIRE(st.free_slots <= st.max_atlas_slots);

    host.wait_gpu_idle();
    if (host.debug_layer_active()) {
        const uint64_t bad = host.debug_error_and_warning_count();
        if (bad > 0ull) {
            for (const auto& m : host.drain_debug_messages()) {
                std::cerr << "[D3D12 DEBUG] " << m << "\n";
            }
        }
        REQUIRE(bad == 0ull);
    }
}

TEST_CASE("Probe_DiagBuf_AllModes exercises emit_depth_diag and GPU overlay across every DebugView with zero D3D12 errors",
          "[sdf_studio][viewport][wave_b]") {
    sdf_studio::StudioHostOptions opts{};
    opts.width = 1280;
    opts.height = 720;
    opts.visible = false;
    opts.vsync = false;
    opts.enable_debug_layer = true;
    sdf_studio::StudioHost host(opts);
    sdf_studio::StudioApp app(host);

    const std::array<sdf_engine::DebugView, 7> views{{
        sdf_engine::DebugView::Clay,
        sdf_engine::DebugView::Shaded,
        sdf_engine::DebugView::Normals,
        sdf_engine::DebugView::Bricks,
        sdf_engine::DebugView::Levels,
        sdf_engine::DebugView::Steps,
        sdf_engine::DebugView::FrameBricks,
    }};

    for (auto v : views) {
        app.set_debug_view(v);
        std::vector<uint8_t> rgba;
        uint32_t w = 0u, h = 0u;
        for (int f = 0; f < 3; ++f) {
            REQUIRE(app.tick_frame(true, f == 0, [&](const std::vector<uint8_t>& img, uint32_t cw, uint32_t ch) {
                if (f == 2) {
                    rgba = img;
                    w = cw;
                    h = ch;
                }
            }));
        }
        REQUIRE(w == 1280u);
        REQUIRE(h == 720u);
        REQUIRE(host.engine().d3d12_diag_buffer() != nullptr);
        REQUIRE(host.engine().last_rendered_width() > 200u);
        REQUIRE(host.engine().last_rendered_height() > 200u);
        const auto vp = app.last_viewport_rect();
        const auto st = measure_rect_stats(
            rgba, w, h,
            static_cast<int>(vp.x) + 16, static_cast<int>(vp.y) + 64,
            static_cast<int>(vp.x + vp.w) - 16, static_cast<int>(vp.y + vp.h) - 16);
        REQUIRE(st.luma_span > 20u);
    }

    host.wait_gpu_idle();
    if (host.debug_layer_active()) {
        const uint64_t bad = host.debug_error_and_warning_count();
        if (bad > 0ull) {
            for (const auto& m : host.drain_debug_messages()) {
                std::cerr << "[D3D12 DEBUG] " << m << "\n";
            }
        }
        REQUIRE(bad == 0ull);
    }
}

TEST_CASE("Probe_Async_Overlay_Sync verifies Y=0 Grid, X-Ray Reference Plane and camera-synced overlay presentation",
          "[sdf_studio][viewport][wave_b]") {
    sdf_studio::StudioHostOptions opts{};
    opts.width = 1280;
    opts.height = 720;
    opts.visible = false;
    opts.vsync = false;
    opts.enable_debug_layer = true;
    sdf_studio::StudioHost host(opts);
    sdf_studio::StudioApp app(host);

    // Warm up and converge first without grid/refplane (wait for streaming convergence or idle stop)
    app.set_show_grid(false);
    app.set_ssao_enabled(false);
    for (int f = 0; f < 48; ++f) {
        REQUIRE(app.tick_frame(f == 0, f == 0));
        if (f >= 16 && host.engine().stats().has_pending == 0u && host.engine().stats().accepted_bakes == 0u) break;
    }
    std::vector<uint8_t> img_no_overlay;
    REQUIRE(app.tick_frame(false, false, [&](const std::vector<uint8_t>& img, uint32_t, uint32_t) {
        img_no_overlay = img;
    }));

    // Enable Ground Grid ONLY and re-composite WITHOUT re-running SDF engine raymarch
    const uint64_t gen_before = host.engine().output_generation();
    app.set_show_grid(true);
    std::vector<uint8_t> img_grid;
    REQUIRE(app.tick_frame(false, false, [&](const std::vector<uint8_t>& img, uint32_t, uint32_t) {
        img_grid = img;
    }));
    REQUIRE(host.engine().output_generation() == gen_before);
    REQUIRE(img_grid.size() == img_no_overlay.size());

    const auto vp = app.last_viewport_rect();
    uint64_t grid_diff_px = 0;
    for (int y = static_cast<int>(vp.y) + 64; y < static_cast<int>(vp.y + vp.h) - 16; ++y) {
        for (int x = static_cast<int>(vp.x) + 16; x < static_cast<int>(vp.x + vp.w) - 16; ++x) {
            const size_t idx = (size_t(y) * 1280u + size_t(x)) * 4u;
            const int d = std::abs(int(img_grid[idx]) - int(img_no_overlay[idx])) +
                          std::abs(int(img_grid[idx + 1]) - int(img_no_overlay[idx + 1])) +
                          std::abs(int(img_grid[idx + 2]) - int(img_no_overlay[idx + 2]));
            if (d > 12) ++grid_diff_px;
        }
    }
    REQUIRE(grid_diff_px > 500u);

    // Upload bright orange RGBA image to Ref Plane 0 spanning both background and occluded interior
    std::vector<uint8_t> ref_rgba(size_t(32) * 32u * 4u, 255u);
    for (size_t i = 0; i < size_t(32) * 32u; ++i) {
        ref_rgba[i * 4 + 0] = 250u;
        ref_rgba[i * 4 + 1] = 120u;
        ref_rgba[i * 4 + 2] = 30u;
        ref_rgba[i * 4 + 3] = 255u;
    }
    std::string err;
    REQUIRE(host.set_reference_plane_rgba(0u, 32u, 32u, ref_rgba, &err));
    auto& rp = app.overlay_config_mut().ref_planes[0];
    rp.enabled = true;
    rp.center_world = {0.0f, 12.0f, 0.0f};
    rp.right_world = {1.0f, 0.0f, 0.0f};
    rp.up_world = {0.0f, 1.0f, 0.0f};
    rp.half_w_mm = 60.0f;
    rp.half_h_mm = 40.0f;
    rp.front_alpha = 0.85f;
    rp.back_alpha = 0.25f;

    std::vector<uint8_t> img_ref;
    REQUIRE(app.tick_frame(false, false, [&](const std::vector<uint8_t>& img, uint32_t, uint32_t) {
        img_ref = img;
    }));
    uint64_t ref_diff_px = 0;
    for (size_t i = 0; i < img_ref.size(); i += 4u) {
        if (std::abs(int(img_ref[i]) - int(img_grid[i])) > 12) ++ref_diff_px;
    }
    REQUIRE(ref_diff_px > 4000u);

    // Simulate camera orbit change WITHOUT rendering a new SDF frame: overlay MUST stay synced to last_rendered_camera()
    const auto cam_rendered = host.engine().last_rendered_camera();
    app.camera().orbit(40.0f, 15.0f);
    std::vector<uint8_t> img_unsynced;
    REQUIRE(app.tick_frame(false, false, [&](const std::vector<uint8_t>& img, uint32_t, uint32_t) {
        img_unsynced = img;
    }));
    REQUIRE(host.engine().output_generation() == gen_before);
    REQUIRE(img_unsynced.size() == img_ref.size());
    REQUIRE(std::abs(host.engine().last_rendered_camera().forward[0] - cam_rendered.forward[0]) < 1e-6f);
    uint64_t ref_corner_diff = 0u;
    for (int y = static_cast<int>(vp.y + vp.h) - 96; y < static_cast<int>(vp.y + vp.h) - 24; ++y) {
        for (int x = static_cast<int>(vp.x) + 24; x < static_cast<int>(vp.x) + 120; ++x) {
            const size_t idx = (size_t(y) * 1280u + size_t(x)) * 4u;
            const int d = std::abs(int(img_unsynced[idx]) - int(img_ref[idx])) +
                          std::abs(int(img_unsynced[idx + 1]) - int(img_ref[idx + 1])) +
                          std::abs(int(img_unsynced[idx + 2]) - int(img_ref[idx + 2]));
            if (d > 2) ++ref_corner_diff;
        }
    }
    REQUIRE(ref_corner_diff == 0u);

    host.wait_gpu_idle();
    if (host.debug_layer_active()) {
        REQUIRE(host.debug_error_and_warning_count() == 0ull);
    }
}

TEST_CASE("Probe_Hover_ZeroCpuRaymarch updates GPU Brush Hover Ring directly from diag_buf with zero CPU raymarch",
          "[sdf_studio][viewport][wave_b]") {
    sdf_studio::StudioHostOptions opts{};
    opts.width = 1280;
    opts.height = 720;
    opts.visible = false;
    opts.vsync = false;
    opts.enable_debug_layer = true;
    sdf_studio::StudioHost host(opts);
    sdf_studio::StudioApp app(host);

    // Enable Sculpt Brush and converge
    app.pen_machine().config().enabled = true;
    app.pen_machine().config().max_radius_mm = 7.0f;
    app.pen_machine().config().brush_rgb = {255u, 40u, 40u};
    for (int f = 0; f < 24; ++f) {
        REQUIRE(app.tick_frame(f == 0, f == 0));
    }

    // Hover outside viewport first
    const auto vp = app.last_viewport_rect();
    host.set_test_mouse_pos(20.0f, 20.0f);
    std::vector<uint8_t> img_no_ring;
    REQUIRE(app.tick_frame(false, false, [&](const std::vector<uint8_t>& img, uint32_t, uint32_t) {
        img_no_ring = img;
    }));
    REQUIRE_FALSE(app.overlay_config().show_brush_ring);

    const uint64_t gen0 = host.engine().output_generation();
    const uint64_t picks0 = host.engine().pick_program_rebuild_count();

    // Project center of the default model onto the viewport for guaranteed surface hover hit
    ImVec2 center_px{};
    const auto cam_v = host.engine().last_rendered_camera();
    REQUIRE(sdf_studio::project_world_to_screen(cam_v, vp, {0.0f, 12.0f, 0.0f}, center_px));

    std::vector<uint8_t> img_ring;
    for (int step = 0; step < 10; ++step) {
        host.set_test_mouse_pos(center_px.x + float(step) * 0.5f, center_px.y + float(step) * 0.5f);
        REQUIRE(app.tick_frame(false, false, [&](const std::vector<uint8_t>& img, uint32_t, uint32_t) {
            if (step == 9) img_ring = img;
        }));
    }
    host.clear_test_mouse_pos();

    // Crucial invariants: passive mouse hover caused ZERO engine renders and ZERO CPU pick-program rebuilds!
    REQUIRE(host.engine().output_generation() == gen0);
    REQUIRE(host.engine().pick_program_rebuild_count() == picks0);
    REQUIRE(app.overlay_config().show_brush_ring);

    // Yet the GPU Brush Ring pixels visibly appeared in the composited viewport!
    uint64_t ring_diff_px = 0;
    for (size_t i = 0; i < img_ring.size(); i += 4u) {
        const int d = std::abs(int(img_ring[i]) - int(img_no_ring[i])) +
                      std::abs(int(img_ring[i + 1]) - int(img_no_ring[i + 1])) +
                      std::abs(int(img_ring[i + 2]) - int(img_no_ring[i + 2]));
        if (d > 25) ++ring_diff_px;
    }
    REQUIRE(ring_diff_px > 20u);

    host.wait_gpu_idle();
    if (host.debug_layer_active()) {
        REQUIRE(host.debug_error_and_warning_count() == 0ull);
    }
}
