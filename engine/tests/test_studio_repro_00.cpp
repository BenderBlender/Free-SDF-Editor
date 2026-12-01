#include "studio_app.h"
#include "studio_gizmo.h"
#include "studio_host.h"
#include "doc/scene_document.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <vector>

namespace {

int count_interior_holes(const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h,
                         std::vector<std::array<uint32_t, 2>>* sample_coords = nullptr) {
    if (rgba.size() < size_t(w) * h * 4u || w < 8u || h < 8u) return 0;
    auto luma = [&](uint32_t x, uint32_t y) -> int {
        const size_t idx = (size_t(y) * w + x) * 4u;
        return int(rgba[idx + 0]) + int(rgba[idx + 1]) + int(rgba[idx + 2]);
    };
    int holes = 0;
    for (uint32_t y = 3; y + 3 < h; ++y) {
        for (uint32_t x = 3; x + 3 < w; ++x) {
            const int c = luma(x, y);
            // Background in render_fp32_lod is RGB(24,29,33) -> sum = 86
            if (c >= 120) continue;
            int bright_nbr = 0;
            for (int dy = -2; dy <= 2; ++dy) {
                for (int dx = -2; dx <= 2; ++dx) {
                    if (dx == 0 && dy == 0) continue;
                    if (luma(uint32_t(int(x) + dx), uint32_t(int(y) + dy)) >= 240) {
                        ++bright_nbr;
                    }
                }
            }
            if (bright_nbr >= 18) {
                ++holes;
                if (sample_coords && sample_coords->size() < 8u) {
                    sample_coords->push_back({x, y});
                }
            }
        }
    }
    return holes;
}

void save_ppm(const std::filesystem::path& p, const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary);
    if (!f) return;
    char hdr[64];
    const int n = std::snprintf(hdr, sizeof(hdr), "P6\n%u %u\n255\n", w, h);
    f.write(hdr, n);
    std::vector<uint8_t> rgb(size_t(w) * h * 3u);
    for (size_t i = 0; i < size_t(w) * h; ++i) {
        rgb[i * 3 + 0] = rgba[i * 4 + 0];
        rgb[i * 3 + 1] = rgba[i * 4 + 1];
        rgb[i * 3 + 2] = rgba[i * 4 + 2];
    }
    f.write(reinterpret_cast<const char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
}

} // namespace

TEST_CASE("Diagnostic repro for 00.mp4 holes, drag cache drop/jitter, and gizmo axes", "[repro00][hardware]") {
    sdf_studio::StudioHostOptions opts{};
    opts.width = 1600;
    opts.height = 960;
    opts.visible = false;
    opts.enable_debug_layer = false;
    opts.vsync = false;

    sdf_studio::StudioHost host(opts);
    sdf_studio::StudioApp app(host);

    // Phase 1: static convergence & hole count across 00.mp4 camera angles
    struct CamAngle {
        const char* name;
        float yaw;
        float pitch;
        float dist;
        std::array<float, 3> target;
    };
    const std::array<CamAngle, 4> angles{{
        {"front_left_f176", -0.85f, 0.35f, 64.0f, {-8.0f, 12.0f, 6.0f}},
        {"front_right_f90", 0.72f, 0.36f, 70.0f, {4.0f, 12.0f, 4.0f}},
        {"hub_side_f560",   -1.35f, 0.22f, 58.0f, {-18.0f, 10.0f, -8.0f}},
        {"cut_close_f720",  0.88f, 0.28f, 62.0f, {12.0f, 12.0f, 6.0f}},
    }};

    for (const auto& ca : angles) {
        app.camera().set_pose(ca.target, ca.yaw, ca.pitch, ca.dist);
        for (int f = 0; f < 36; ++f) {
            REQUIRE(host.poll_events());
            REQUIRE(app.tick_frame(f == 0, false));
        }
        std::vector<uint8_t> rgba;
        uint32_t vw = 0, vh = 0;
        REQUIRE(host.readback_viewport_rgba(&rgba, &vw, &vh));
        std::vector<std::array<uint32_t, 2>> coords;
        const int holes = count_interior_holes(rgba, vw, vh, &coords);
        const auto st = host.engine().stats();
        std::printf("[STATIC %s] vw=%ux%u holes=%d free=%u/%u coarse=%u pending=%u\n",
                    ca.name, vw, vh, holes, st.free_slots, st.free_meta, st.coarse_bricks, st.has_pending);
        for (const auto& c : coords) {
            std::printf("   hole at (%u, %u)\n", c[0], c[1]);
        }
        if (holes > 0) {
            save_ppm(std::filesystem::path(SDF_WORK_TMP_DIR) / (std::string("repro_static_") + ca.name + ".ppm"),
                     rgba, vw, vh);
            if (!coords.empty()) {
                const uint32_t hx = coords[0][0], hy = coords[0][1];
                auto cam_f = host.engine().camera();
                cam_f.freeze_stream = true;
                cam_f.run_error_pass = true;
                cam_f.error_full_frame = true;
                host.engine().set_camera(cam_f);
                host.engine().set_debug_view(sdf_engine::DebugView::Levels);
                host.engine().render(vw, vh);
                host.engine().wait_idle();
                std::vector<uint8_t> lvl_rgba, brk_rgba, stp_rgba;
                host.engine().readback_frame(&lvl_rgba);
                save_ppm(std::filesystem::path(SDF_WORK_TMP_DIR) / "diag_hole_frozen_levels.ppm", lvl_rgba, vw, vh);

                host.engine().set_debug_view(sdf_engine::DebugView::Bricks);
                host.engine().render(vw, vh);
                host.engine().wait_idle();
                host.engine().readback_frame(&brk_rgba);

                host.engine().set_debug_view(sdf_engine::DebugView::Steps);
                host.engine().render(vw, vh);
                host.engine().wait_idle();
                host.engine().readback_frame(&stp_rgba);

                const auto pick_res = host.engine().pick(hx + 3u, hy);
                std::printf("   [FROZEN HOLE PATCH (%u..%u, %u)] pick(%u,%u) ok=%d pt=(%.2f,%.2f,%.2f) edit=%u\n",
                            hx, hx + 7u, hy, hx + 3u, hy, int(pick_res.ok()),
                            pick_res.ok() ? pick_res.value().point.x : 0.0f,
                            pick_res.ok() ? pick_res.value().point.y : 0.0f,
                            pick_res.ok() ? pick_res.value().point.z : 0.0f,
                            pick_res.ok() ? pick_res.value().edit : 0u);
                for (int dy = -2; dy <= 2; ++dy) {
                    const uint32_t py = uint32_t(int(hy) + dy);
                    std::printf("   y=%3u: ", py);
                    for (uint32_t px = hx - 2u; px <= hx + 10u && px < vw; ++px) {
                        const size_t i = (size_t(py) * vw + px) * 4u;
                        std::printf("(%02x%02x%02x|%02x%02x%02x|%02x%02x) ",
                                    rgba[i], rgba[i+1], rgba[i+2],
                                    lvl_rgba[i], lvl_rgba[i+1], lvl_rgba[i+2],
                                    stp_rgba[i], stp_rgba[i+1]);
                    }
                    std::printf("\n");
                }
                cam_f.freeze_stream = false;
                cam_f.run_error_pass = false;
                cam_f.error_full_frame = false;
                host.engine().set_camera(cam_f);
                host.engine().set_debug_view(sdf_engine::DebugView::Clay);
            }
        }
        REQUIRE(holes == 0);
    }

    // Phase 1B: Isolate front_left_f176 stall vs converge, and inspect Bricks / Levels / ErrorVsOracle + Core+Cowl
    {
        const auto& ca = angles[0]; // front_left_f176
        app.build_default_probe_scene();
        app.camera().set_pose(ca.target, ca.yaw, ca.pitch, ca.dist);
        for (int f = 0; f < 36; ++f) {
            REQUIRE(host.poll_events());
            REQUIRE(app.tick_frame(f == 0, false));
        }
        uint32_t vw = 0, vh = 0;
        std::vector<uint8_t> rgba;
        REQUIRE(host.readback_viewport_rgba(&rgba, &vw, &vh));
        std::vector<std::array<uint32_t, 2>> stalled_coords;
        const int stalled_holes = count_interior_holes(rgba, vw, vh, &stalled_coords);
        const auto st_stalled = host.engine().stats();
        std::printf("[DIAG f176 STALLED] holes=%d free=%u coarse=%u bakes=%u pending=%u\n",
                    stalled_holes, st_stalled.free_slots, st_stalled.coarse_bricks,
                    st_stalled.accepted_bakes, st_stalled.has_pending);

        // Save Bricks view on stalled cache (coarse LOD)
        host.engine().set_debug_view(sdf_engine::DebugView::Bricks);
        auto cam = host.engine().camera();
        cam.freeze_stream = true;
        cam.run_error_pass = true;
        cam.error_full_frame = true;
        host.engine().set_camera(cam);
        host.engine().render(vw, vh);
        host.engine().wait_idle();
        host.engine().readback_frame(&rgba);
        save_ppm(std::filesystem::path(SDF_WORK_TMP_DIR) / "diag_f176_stalled_bricks.ppm", rgba, vw, vh);

        host.engine().set_debug_view(sdf_engine::DebugView::ErrorVsOracle);
        host.engine().render(vw, vh);
        host.engine().wait_idle();
        host.engine().readback_frame(&rgba);
        const auto st_serr = host.engine().stats();
        std::printf("[DIAG f176 STALLED ErrorVsOracle] checked=%u within_half=%u (%.2f%%)\n",
                    st_serr.error_checked, st_serr.error_within_half,
                    st_serr.error_checked ? 100.0 * double(st_serr.error_within_half) / double(st_serr.error_checked) : 0.0);
        save_ppm(std::filesystem::path(SDF_WORK_TMP_DIR) / "diag_f176_stalled_err.ppm", rgba, vw, vh);

        // Now force 60 render ticks (unfreeze stream) to mimic continuous rendering
        cam.freeze_stream = false;
        cam.run_error_pass = false;
        cam.error_full_frame = false;
        host.engine().set_camera(cam);
        host.engine().set_debug_view(sdf_engine::DebugView::Clay);
        for (int f = 0; f < 60; ++f) {
            REQUIRE(host.poll_events());
            REQUIRE(app.tick_frame(true, false));
        }
        REQUIRE(host.readback_viewport_rgba(&rgba, &vw, &vh));
        std::vector<std::array<uint32_t, 2>> force_coords;
        const int force_holes = count_interior_holes(rgba, vw, vh, &force_coords);
        const auto st_force = host.engine().stats();
        std::printf("[DIAG f176 FORCE60] holes=%d free=%u coarse=%u bakes=%u pending=%u\n",
                    force_holes, st_force.free_slots, st_force.coarse_bricks,
                    st_force.accepted_bakes, st_force.has_pending);
        save_ppm(std::filesystem::path(SDF_WORK_TMP_DIR) / "diag_f176_force60_clay.ppm", rgba, vw, vh);

        // Now full converge() + Clay / Bricks / Levels / ErrorVsOracle
        cam = host.engine().camera();
        cam.run_error_pass = true;
        cam.error_full_frame = true;
        host.engine().set_camera(cam);
        const uint32_t conv_steps = host.engine().converge(vw, vh, 64);
        host.engine().readback_frame(&rgba);
        std::vector<std::array<uint32_t, 2>> conv_coords;
        const int conv_holes = count_interior_holes(rgba, vw, vh, &conv_coords);
        const auto st_conv = host.engine().stats();
        std::printf("[DIAG f176 CONVERGE] steps=%u holes=%d free=%u bakes=%u pending=%u err_chk=%u half=%u (%.2f%%)\n",
                    conv_steps, conv_holes, st_conv.free_slots, st_conv.accepted_bakes, st_conv.has_pending,
                    st_conv.error_checked, st_conv.error_within_half,
                    st_conv.error_checked ? 100.0 * double(st_conv.error_within_half) / double(st_conv.error_checked) : 0.0);
        for (const auto& c : conv_coords) std::printf("   conv hole at (%u, %u)\n", c[0], c[1]);
        save_ppm(std::filesystem::path(SDF_WORK_TMP_DIR) / "diag_f176_conv_clay.ppm", rgba, vw, vh);

        cam.freeze_stream = true;
        host.engine().set_camera(cam);
        host.engine().set_debug_view(sdf_engine::DebugView::Bricks);
        host.engine().render(vw, vh);
        host.engine().wait_idle();
        host.engine().readback_frame(&rgba);
        save_ppm(std::filesystem::path(SDF_WORK_TMP_DIR) / "diag_f176_conv_bricks.ppm", rgba, vw, vh);

        host.engine().set_debug_view(sdf_engine::DebugView::Levels);
        host.engine().render(vw, vh);
        host.engine().wait_idle();
        host.engine().readback_frame(&rgba);
        save_ppm(std::filesystem::path(SDF_WORK_TMP_DIR) / "diag_f176_conv_levels.ppm", rgba, vw, vh);

        host.engine().set_debug_view(sdf_engine::DebugView::ErrorVsOracle);
        host.engine().render(vw, vh);
        host.engine().wait_idle();
        host.engine().readback_frame(&rgba);
        save_ppm(std::filesystem::path(SDF_WORK_TMP_DIR) / "diag_f176_conv_err.ppm", rgba, vw, vh);

        // Also inspect Core + Cowl (2 ops from group 0 only) in Bricks and Clay views
        app.build_default_probe_scene();
        auto& d = app.document_mut();
        if (d.objects.size() > 1) d.objects.resize(1);
        if (d.groups.size() > 1) d.groups.resize(1);
        if (d.groups[0].ops.size() > 2) d.groups[0].ops.resize(2);
        REQUIRE(app.sync_document_to_engine("", false, true));
        cam = host.engine().camera();
        cam.freeze_stream = false;
        cam.run_error_pass = true;
        cam.error_full_frame = true;
        host.engine().set_camera(cam);
        host.engine().set_debug_view(sdf_engine::DebugView::Bricks);
        const uint32_t cc_steps = host.engine().converge(vw, vh, 64);
        host.engine().readback_frame(&rgba);
        const int cc_brk_holes = count_interior_holes(rgba, vw, vh);
        const auto st_cc = host.engine().stats();
        std::printf("[DIAG Core+Cowl CONVERGE] steps=%u holes(Bricks)=%d free=%u err_chk=%u half=%u\n",
                    cc_steps, cc_brk_holes, st_cc.free_slots, st_cc.error_checked, st_cc.error_within_half);
        save_ppm(std::filesystem::path(SDF_WORK_TMP_DIR) / "diag_core_cowl_bricks.ppm", rgba, vw, vh);

        host.engine().set_debug_view(sdf_engine::DebugView::Clay);
        host.engine().render(vw, vh);
        host.engine().wait_idle();
        host.engine().readback_frame(&rgba);
        const int cc_clay_holes = count_interior_holes(rgba, vw, vh);
        std::printf("[DIAG Core+Cowl Clay] holes(Clay)=%d\n", cc_clay_holes);
        save_ppm(std::filesystem::path(SDF_WORK_TMP_DIR) / "diag_core_cowl_clay.ppm", rgba, vw, vh);

        // Restore clean default scene and Clay view for Phase 2
        app.build_default_probe_scene();
        host.engine().set_debug_view(sdf_engine::DebugView::Clay);
    }

    // Phase 2: Simulate dragging SideIntakeCut (shape mode) for 20 steps
    app.camera().set_pose({6.0f, 12.0f, 4.0f}, 0.88f, 0.28f, 68.0f);
    app.select_object(app.document().objects[0].id, app.document().groups[0].ops[2].id); // Chassis, SideIntakeCut
    app.set_shape_mode(true);
    for (int f = 0; f < 25; ++f) {
        REQUIRE(host.poll_events());
        REQUIRE(app.tick_frame(f == 0, false));
    }

    int max_drag_holes = 0;
    for (int step = 0; step < 20; ++step) {
        // Move along World +X by 0.25mm and World +Y by 0.15mm each frame (like mouse drag)
        REQUIRE(sdf_studio::apply_selection_world_translation(app.document_mut(), app.selection(), {0.25f, 0.15f, 0.0f}));
        REQUIRE(app.sync_document_to_engine("", false, false));
        const auto sync_st = host.engine().stats();
        REQUIRE(host.poll_events());
        REQUIRE(app.tick_frame(true, false));

        std::vector<uint8_t> rgba;
        uint32_t vw = 0, vh = 0;
        REQUIRE(host.readback_viewport_rgba(&rgba, &vw, &vh));
        const int holes = count_interior_holes(rgba, vw, vh);
        max_drag_holes = std::max(max_drag_holes, holes);
        const auto st = host.engine().stats();
        std::printf("[DRAG SideIntakeCut #%02d] holes=%d free=%u coarse=%u bakes=%u pending=%u dboxes=%u djobs=%u fell=%d ovf=%u sync_ms=%.2f gpu_ms=%.2f\n",
                    step, holes, st.free_slots, st.coarse_bricks, st.accepted_bakes, st.has_pending,
                    sync_st.dirty_boxes, sync_st.dirty_jobs, int(sync_st.fell_back_to_full), sync_st.select_overflow,
                    app.last_sync_ms(), st.render_gpu_ms);
        if (step == 0 || holes > 0 || sync_st.fell_back_to_full) {
            save_ppm(std::filesystem::path(SDF_WORK_TMP_DIR) / ("repro_drag_cut_" + std::to_string(step) + ".ppm"),
                     rgba, vw, vh);
        }
    }
    std::printf("max_drag_holes(SideIntakeCut) = %d\n", max_drag_holes);
    REQUIRE(max_drag_holes == 0);

    // Phase 3: Simulate dragging LeftSideHub HubCore (instanced cid=2)
    app.camera().set_pose({-14.0f, 10.0f, -6.0f}, -1.25f, 0.24f, 60.0f);
    app.select_object(app.document().objects[2].id, app.document().groups[2].ops[1].id); // LeftSideHub, HubCore
    app.set_shape_mode(true);
    for (int f = 0; f < 20; ++f) {
        REQUIRE(host.poll_events());
        REQUIRE(app.tick_frame(f == 0, false));
    }
    for (int step = 0; step < 12; ++step) {
        REQUIRE(sdf_studio::apply_selection_world_translation(app.document_mut(), app.selection(), {0.0f, 0.0f, 0.35f}));
        REQUIRE(app.sync_document_to_engine("", false, false));
        const auto sync_st = host.engine().stats();
        REQUIRE(host.poll_events());
        REQUIRE(app.tick_frame(true, false));

        std::vector<uint8_t> rgba;
        uint32_t vw = 0, vh = 0;
        REQUIRE(host.readback_viewport_rgba(&rgba, &vw, &vh));
        const int holes = count_interior_holes(rgba, vw, vh);
        const auto st = host.engine().stats();
        std::printf("[DRAG HubCore #%02d] holes=%d free=%u coarse=%u bakes=%u pending=%u dboxes=%u djobs=%u fell=%d ovf=%u\n",
                    step, holes, st.free_slots, st.coarse_bricks, st.accepted_bakes, st.has_pending,
                    sync_st.dirty_boxes, sync_st.dirty_jobs, int(sync_st.fell_back_to_full), sync_st.select_overflow);
        REQUIRE(holes == 0);
        if (holes > 0 || sync_st.fell_back_to_full || step == 5) {
            save_ppm(std::filesystem::path(SDF_WORK_TMP_DIR) / ("repro_drag_hub_" + std::to_string(step) + ".ppm"),
                     rgba, vw, vh);
        }
    }

    // Phase 4: Check Mirrored Pick + Gizmo World/Screen direction when viewing Left vs Right side
    {
        app.build_default_probe_scene();
        app.set_shape_mode(true);
        app.select_object(app.document().objects[0].id, app.document().groups[0].ops[2].id); // SideIntakeCut (m=1)
        const auto orig_t = app.document().groups[0].ops[2].transform.t;
        const auto gf = sdf_studio::compute_selection_world_frame(app.document(), app.selection(), sdf_studio::GizmoSpace::World);
        // Compiled scene has two copies of SideIntakeCut: +X (idx=2) and -X mirror (idx=3)
        const auto& comp = app.compiled_scene();
        std::printf("[MIRROR CHECK] op t=(%.2f, %.2f, %.2f) m_flag=%d, gizmo=(%.2f, %.2f, %.2f)\n",
                    orig_t[0], orig_t[1], orig_t[2], app.document().groups[0].ops[2].m_flag,
                    gf.origin_world[0], gf.origin_world[1], gf.origin_world[2]);
        for (size_t i = 0; i < comp.world_edits.size(); ++i) {
            if (comp.pick_map[i].op_id == app.document().groups[0].ops[2].id) {
                const auto& p = comp.world_edits[i].transform.position;
                std::printf("   compiled edit[%zu] pos_world=(%.2f, %.2f, %.2f)\n", i, p[0], p[1], p[2]);
            }
        }
        // If user moves mouse left (-X screen) looking from front (+Z camera looking toward -Z):
        // Camera right = (+1, 0, 0), so moving mouse LEFT moves gizmo (+X) by (-1, 0, 0).
        // That shifts the RIGHT (+X) cutout left toward center (+19.5 -> +14.5),
        // AND shifts the MIRRORED LEFT (-X) cutout RIGHT toward center (-19.5 -> -14.5)!
        // Also verify Z-up World gizmo axes align with Inspector (X right, Y depth=-Z_eng, Z up=+Y_eng)
        REQUIRE(std::abs(gf.axes_world[0][0] - 1.0f) < 1e-4f);
        REQUIRE(std::abs(gf.axes_world[1][2] + 1.0f) < 1e-4f);
        REQUIRE(std::abs(gf.axes_world[2][1] - 1.0f) < 1e-4f);

        sdf_studio::apply_selection_world_translation(app.document_mut(), app.selection(), {-5.0f, 0.0f, 0.0f});
        app.sync_document_to_engine("", false, false);
        for (size_t i = 0; i < app.compiled_scene().world_edits.size(); ++i) {
            if (app.compiled_scene().pick_map[i].op_id == app.document().groups[0].ops[2].id) {
                const auto& p = app.compiled_scene().world_edits[i].transform.position;
                std::printf("   after dx=-5 (left on front view): edit[%zu] pos_world=(%.2f, %.2f, %.2f)\n", i, p[0], p[1], p[2]);
            }
        }

        // Now verify mirrored -X copy selection: gizmo anchors on -X, and moving -X left (-5) moves -X copy left (-14.5 -> -19.5)!
        auto mirror_sel = app.selection();
        mirror_sel.mirror_x_side = true;
        const auto gf_mir = sdf_studio::compute_selection_world_frame(app.document(), mirror_sel, sdf_studio::GizmoSpace::World);
        std::printf("   [MIRROR -X] gizmo=(%.2f, %.2f, %.2f)\n", gf_mir.origin_world[0], gf_mir.origin_world[1], gf_mir.origin_world[2]);
        REQUIRE(gf_mir.origin_world[0] < -10.0f);
        sdf_studio::apply_selection_world_translation(app.document_mut(), mirror_sel, {-5.0f, 0.0f, 0.0f});
        app.sync_document_to_engine("", false, false);
        REQUIRE(std::abs(app.compiled_scene().world_edits[2].transform.position[0] - 19.5f) < 0.05f);
        REQUIRE(std::abs(app.compiled_scene().world_edits[3].transform.position[0] + 19.5f) < 0.05f);
    }

    // Phase 5: High-res (2560x1440 window -> ~1913px viewport like 00.mp4) drag stress test on HubCore
    host.handle_window_resize(2560, 1440);
    app.build_default_probe_scene();
    app.camera().set_pose({-14.0f, 10.0f, -6.0f}, -1.25f, 0.24f, 60.0f);
    app.select_object(app.document().objects[2].id, app.document().groups[2].ops[1].id);
    app.set_shape_mode(true);
    for (int f = 0; f < 30; ++f) {
        REQUIRE(host.poll_events());
        REQUIRE(app.tick_frame(true, true));
    }
    for (int step = 0; step < 12; ++step) {
        REQUIRE(sdf_studio::apply_selection_world_translation(app.document_mut(), app.selection(), {0.0f, 0.0f, 0.45f}));
        REQUIRE(app.sync_document_to_engine("", false, false));
        REQUIRE(host.poll_events());
        REQUIRE(app.tick_frame(true, false));
        std::vector<uint8_t> rgba;
        uint32_t vw = 0, vh = 0;
        REQUIRE(host.readback_viewport_rgba(&rgba, &vw, &vh));
        const int holes = count_interior_holes(rgba, vw, vh);
        const auto st = host.engine().stats();
        std::printf("[HD DRAG HubCore #%02d] vw=%ux%u holes=%d free=%u bakes=%u pending=%u djobs=%u fell=%d ovf=%u\n",
                    step, vw, vh, holes, st.free_slots, st.accepted_bakes, st.has_pending,
                    st.dirty_jobs, int(st.fell_back_to_full), st.select_overflow);
        REQUIRE(holes == 0);
        REQUIRE(st.free_slots > 100000u);
        if (holes > 0 || st.fell_back_to_full || st.dirty_jobs >= 4000u || step == 5) {
            save_ppm(std::filesystem::path(SDF_WORK_TMP_DIR) / ("repro_hd_drag_hub_" + std::to_string(step) + ".ppm"),
                     rgba, vw, vh);
        }
    }

    // Phase 6: MagicaCSG Composite Gizmo + Surface Micro-Rotation + FreeMove + Zero-Motion Pick/Undo verification
    {
        app.build_default_probe_scene();
        app.set_shape_mode(false);
        const uint32_t obj0 = app.document().objects[0].id;
        app.select_object(obj0, 0);
        app.gizmo().set_tool(sdf_studio::GizmoTool::Composite);
        app.gizmo().set_space(sdf_studio::GizmoSpace::World);
        for (int f = 0; f < 6; ++f) {
            REQUIRE(host.poll_events());
            REQUIRE(app.tick_frame(true, true));
        }

        const auto vp = app.last_viewport_rect();
        const uint32_t ew = host.engine().output_width();
        const uint32_t eh = host.engine().output_height();
        auto cam_view = app.camera().to_camera_view(ew, eh);
        const auto frame = sdf_studio::compute_selection_world_frame(app.document(), app.selection(), sdf_studio::GizmoSpace::World);
        REQUIRE(frame.valid);

        ImVec2 c_px{};
        REQUIRE(sdf_studio::project_world_to_screen(cam_view, vp, frame.origin_world, c_px));
        REQUIRE(app.gizmo().hit_test(frame, cam_view, vp, c_px.x, c_px.y) == sdf_studio::GizmoHandle::UniformCenter);

        const float dist = std::hypot(frame.origin_world[0] - cam_view.eye[0],
                                      std::hypot(frame.origin_world[1] - cam_view.eye[1], frame.origin_world[2] - cam_view.eye[2]));
        const float axis_len = std::max(4.0f, 0.24f * dist * cam_view.proj_scale_y);

        // ScaleX cube at 0.76 * axis_len
        ImVec2 sx_px{};
        const std::array<float, 3> sx_w{
            frame.origin_world[0] + frame.axes_world[0][0] * 0.76f * axis_len,
            frame.origin_world[1] + frame.axes_world[0][1] * 0.76f * axis_len,
            frame.origin_world[2] + frame.axes_world[0][2] * 0.76f * axis_len,
        };
        REQUIRE(sdf_studio::project_world_to_screen(cam_view, vp, sx_w, sx_px));
        REQUIRE(app.gizmo().hit_test(frame, cam_view, vp, sx_px.x, sx_px.y) == sdf_studio::GizmoHandle::ScaleX);

        // Outer RotScreen ring at 0.88 * axis_len along -cam.right (away from +axes)
        ImVec2 scr_px{};
        const std::array<float, 3> scr_w{
            frame.origin_world[0] - cam_view.right[0] * 0.88f * axis_len,
            frame.origin_world[1] - cam_view.right[1] * 0.88f * axis_len,
            frame.origin_world[2] - cam_view.right[2] * 0.88f * axis_len,
        };
        REQUIRE(sdf_studio::project_world_to_screen(cam_view, vp, scr_w, scr_px));
        REQUIRE(app.gizmo().hit_test(frame, cam_view, vp, scr_px.x, scr_px.y) == sdf_studio::GizmoHandle::RotScreen);

        // Capture full window screenshot showing MagicaCSG dark UI + Composite Gizmo
        REQUIRE(app.tick_frame(true, true, [&](const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h) {
            save_ppm(std::filesystem::path(SDF_WORK_TMP_DIR) / "repro_ui_composite_hd.ppm", rgba, w, h);
        }));

        // Verify zero-motion pick does not modify rotation or create Undo steps
        const auto r_before = app.document().objects[0].transform.r;
        const size_t undo_before = app.history().undo_count();
        const auto* pm = app.pick_at_viewport_pos(c_px.x, c_px.y);
        REQUIRE(pm != nullptr);
        REQUIRE(app.history().undo_count() == undo_before);
        for (size_t k = 0; k < 9u; ++k) {
            REQUIRE(std::abs(app.document().objects[0].transform.r[k] - r_before[k]) < 1e-6f);
        }

        // Verify SurfaceMicroRotate with Shift fine mode + Undo restore
        REQUIRE(host.begin_ui_frame());
        ImGuiIO& io = ImGui::GetIO();
        io.MousePos = c_px;
        io.MouseDown[0] = true;
        io.MouseClicked[0] = false;
        io.KeyShift = true;
        REQUIRE(app.gizmo().begin_surface_drag(sdf_studio::GizmoHandle::SurfaceMicroRotate, cam_view, app.document(), app.selection(), c_px));
        app.history_mut().begin_drag("Surface Micro Rotate", app.document(), app.selection());
        io.MousePos = ImVec2(c_px.x + 40.0f, c_px.y + 20.0f);
        const auto mres = app.gizmo().update_and_draw(nullptr, cam_view, vp, true, app.document_mut(), app.selection());
        REQUIRE(mres.drag_updated);
        REQUIRE(app.gizmo().last_feedback_angle_deg() > 0.5f);
        REQUIRE(app.gizmo().last_feedback_angle_deg() < 8.0f);
        io.MouseDown[0] = false;
        io.KeyShift = false;
        const auto mcommit = app.gizmo().update_and_draw(nullptr, cam_view, vp, true, app.document_mut(), app.selection());
        REQUIRE(mcommit.drag_committed);
        REQUIRE(app.history_mut().commit_drag(app.document(), app.selection()));
        host.end_ui_frame_and_present({});

        REQUIRE(app.history().undo_count() == undo_before + 1u);
        float max_r_diff = 0.0f;
        for (size_t k = 0; k < 9u; ++k) {
            max_r_diff = std::max(max_r_diff, std::abs(app.document().objects[0].transform.r[k] - r_before[k]));
        }
        REQUIRE(max_r_diff > 0.01f);
        REQUIRE(app.undo());
        for (size_t k = 0; k < 9u; ++k) {
            REQUIRE(std::abs(app.document().objects[0].transform.r[k] - r_before[k]) < 1e-4f);
        }
    }
}
