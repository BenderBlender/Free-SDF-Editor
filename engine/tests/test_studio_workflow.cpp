// Wave 3 workflow coverage placeholder ready for [p034_wave3]
#include "studio_app.h"
#include "studio_icons.h"
#include "imgui_test_hooks.h"
#include "doc/scene_document.h"
#include "doc/studio_history.h"
#include "bench_guard.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {

std::filesystem::path fixture_path(const char* rel) {
#ifdef SDF_FIXTURE_ROOT
    return std::filesystem::path(SDF_FIXTURE_ROOT) / rel;
#else
    return std::filesystem::path("Protoype/Magical/MagicaCSG-Demo/MagicaCSG-Demo") / rel;
#endif
}

std::filesystem::path work_tmp_dir() {
#ifdef SDF_WORK_TMP_DIR
    return std::filesystem::path(SDF_WORK_TMP_DIR);
#else
    return std::filesystem::path(".work/tmp");
#endif
}

std::array<float, 3> first_wheel_op_world_pos(const sdf_studio::doc::CompiledStudioScene& comp, uint32_t object_id) {
    for (size_t i = 0; i < comp.pick_map.size(); ++i) {
        if (comp.pick_map[i].object_id == object_id) {
            const auto& p = comp.world_edits[i].transform.position;
            return {p[0], p[1], p[2]};
        }
    }
    return {0.0f, 0.0f, 0.0f};
}

} // namespace

TEST_CASE("P5.2 StudioHistory drag coalescing and Document CRUD operations", "[sdf_studio][workflow][p52]") {
    auto doc = sdf_studio::doc::make_default_studio_document();
    REQUIRE(sdf_studio::doc::validate_scene_document(doc));
    REQUIRE(doc.objects.size() == 4u);
    REQUIRE(doc.groups.size() == 3u);
    REQUIRE(sdf_studio::doc::count_cid_users(doc, 2u) == 2u);

    sdf_studio::doc::SelectionState sel{};
    sel.object_id = doc.objects[2].id; // LeftSideHub (cid=2)
    sel.op_id = doc.groups[2].ops[0].id;
    sel.shape_mode = false;

    sdf_studio::doc::StudioHistory hist;
    hist.reset(doc, sel);
    REQUIRE_FALSE(hist.can_undo());

    // Live drag coalesces many intermediate updates into 1 undo step
    hist.begin_drag("Gizmo Move", doc, sel);
    for (int step = 0; step < 25; ++step) {
        REQUIRE(sdf_studio::apply_selection_world_translation(doc, sel, {0.5f, 0.25f, 0.0f}));
    }
    REQUIRE(hist.commit_drag(doc, sel));
    REQUIRE(hist.undo_count() == 1u);

    // Undo restores exact initial position; Redo restores translated position
    const float moved_x = doc.objects[2].transform.t[0];
    REQUIRE(hist.undo(doc, sel));
    REQUIRE(hist.undo_count() == 0u);
    REQUIRE(hist.can_redo());
    REQUIRE(std::abs(doc.objects[2].transform.t[0] - (-21.5f)) < 1e-4f);
    REQUIRE(hist.redo(doc, sel));
    REQUIRE(std::abs(doc.objects[2].transform.t[0] - moved_x) < 1e-4f);

    // Drag cancellation (Esc) reverts without polluting Undo history
    const float pre_cancel_z = doc.objects[2].transform.t[2];
    hist.begin_drag("Cancel Test", doc, sel);
    REQUIRE(sdf_studio::apply_selection_world_translation(doc, sel, {0.0f, 10.0f, 0.0f}));
    REQUIRE(hist.cancel_drag(doc, sel));
    REQUIRE(std::abs(doc.objects[2].transform.t[2] - pre_cancel_z) < 1e-4f);
    REQUIRE(hist.undo_count() == 1u);

    // Make Unique splits shared cid=2 instance cleanly
    uint32_t new_cid = 0;
    REQUIRE(sdf_studio::doc::make_object_unique(doc, doc.objects[2].id, &new_cid));
    REQUIRE(new_cid != 2u);
    REQUIRE(sdf_studio::doc::count_cid_users(doc, 2u) == 1u);
    REQUIRE(sdf_studio::doc::count_cid_users(doc, new_cid) == 1u);

    // CSG stack CRUD on new group
    auto* grp = sdf_studio::doc::find_group_by_cid(doc, new_cid);
    REQUIRE(grp != nullptr);
    const size_t base_ops = grp->ops.size();
    const uint32_t added_op = sdf_studio::doc::add_op_to_group(doc, *grp, "sphere", "sub");
    REQUIRE(grp->ops.size() == base_ops + 1u);
    REQUIRE(sdf_studio::doc::move_op_in_group(*grp, added_op, -1));
    REQUIRE(sdf_studio::doc::delete_op_in_group(*grp, added_op));
    REQUIRE(grp->ops.size() == base_ops);
}

TEST_CASE("P5.2 End-to-end MagicaCSG workflow: DPI Pick, Gizmo priority, Tab World/Shape, cid Make Unique, Undo/Redo, Save/Reload",
          "[sdf_studio][workflow][p52][hardware]") {
    const int guard_rc = run_guarded_bench([](BenchGpuBudget& /*budget*/) -> int {
        sdf_studio::StudioHostOptions opts{};
        opts.width = 1280;
        opts.height = 800;
        opts.visible = false;
        opts.vsync = false;

        sdf_studio::StudioHost host(opts);
        sdf_studio::StudioApp app(host);

        std::string err;
        REQUIRE(app.load_document_file(fixture_path("csg/car.mcsg"), &err));
        REQUIRE(app.document().objects.size() == 15u);
        REQUIRE(app.document().groups.size() == 11u);

        // Identify the 4 wheel instances sharing cid=1
        const uint32_t wheel1_id = app.document().objects[1].id;
        const uint32_t wheel2_id = app.document().objects[2].id;
        const uint32_t wheel3_id = app.document().objects[3].id;
        const uint32_t wheel4_id = app.document().objects[4].id;
        REQUIRE(app.document().objects[1].cid == 1u);
        REQUIRE(app.document().objects[2].cid == 1u);
        REQUIRE(app.document().objects[3].cid == 1u);
        REQUIRE(app.document().objects[4].cid == 1u);

        // Render initial frames so ImGui viewport rect and frame_tex are live
        for (int i = 0; i < 4; ++i) {
            REQUIRE(app.tick_frame(true, true));
        }

        // Frame wheel #1 from its outer side (away from car chassis centroid) and test DPI-mapped Engine::pick
        const sdf_studio::doc::SelectionState w1_sel{wheel1_id, app.document().groups[1].ops[0].id, false};
        const auto w1_frame = sdf_studio::compute_selection_world_frame(app.document(), w1_sel, sdf_studio::GizmoSpace::World);
        REQUIRE(w1_frame.valid);
        const auto& cmin = app.compiled_scene().bounds_min;
        const auto& cmax = app.compiled_scene().bounds_max;
        const float cx = 0.5f * (cmin[0] + cmax[0]);
        const float cz = 0.5f * (cmin[2] + cmax[2]);
        const float vx = w1_frame.origin_world[0] - cx;
        const float vz = w1_frame.origin_world[2] - cz;
        const float out_yaw = std::atan2(vx, vz);
        app.camera().set_pose(w1_frame.origin_world, out_yaw, 0.28f, 95.0f);
        for (int i = 0; i < 4; ++i) {
            REQUIRE(app.tick_frame(true, true));
        }

        const auto vp = app.last_viewport_rect();
        const uint32_t ew = host.engine().output_width();
        const uint32_t eh = host.engine().output_height();
        REQUIRE(ew > 64u);
        REQUIRE(eh > 64u);

        auto cam_view = app.camera().to_camera_view(ew, eh);
        cam_view.lod_scale = app.effective_lod_scale();
        ImVec2 wheel_screen{};
        REQUIRE(sdf_studio::project_world_to_screen(cam_view, vp, w1_frame.origin_world, wheel_screen));

        // 1) Verify StudioGizmo captures clicks within <= 10px BEFORE Engine::pick, and ignores far clicks
        app.select_object(wheel1_id, w1_sel.op_id);
        app.gizmo().set_tool(sdf_studio::GizmoTool::Translate);
        app.gizmo().set_space(sdf_studio::GizmoSpace::World);
        const auto hit_center = app.gizmo().hit_test(w1_frame, cam_view, vp, wheel_screen.x, wheel_screen.y);
        REQUIRE(hit_center != sdf_studio::GizmoHandle::None);
        const auto hit_far = app.gizmo().hit_test(w1_frame, cam_view, vp, wheel_screen.x + 120.0f, wheel_screen.y + 120.0f);
        REQUIRE(hit_far == sdf_studio::GizmoHandle::None);

        // 2) Verify Pick maps viewport pixel -> Wheel ObjectNode & shared GroupDef cid=1
        app.select_object(app.document().objects[0].id, 0); // pick something else first
        const sdf_studio::doc::PickMapping* picked = nullptr;
        for (int dy : {0, -6, 6, -12, 12}) {
            for (int dx : {0, -6, 6, -12, 12}) {
                const auto* pm = app.pick_at_viewport_pos(wheel_screen.x + float(dx), wheel_screen.y + float(dy));
                if (pm && pm->object_id == wheel1_id) {
                    picked = pm;
                    break;
                }
            }
            if (picked) break;
        }
        REQUIRE(picked != nullptr);
        REQUIRE(picked->object_id == wheel1_id);
        REQUIRE(picked->group_id == app.document().groups[1].id);
        REQUIRE(app.selection().object_id == wheel1_id);

        // 3) Toggle Tab -> Shape mode and edit shared cid=1 op; verify all 4 wheels move incrementally without full reset
        REQUIRE_FALSE(app.selection().shape_mode);
        app.toggle_shape_mode();
        REQUIRE(app.selection().shape_mode);

        const auto w1_before = first_wheel_op_world_pos(app.compiled_scene(), wheel1_id);
        const auto w2_before = first_wheel_op_world_pos(app.compiled_scene(), wheel2_id);
        const auto w3_before = first_wheel_op_world_pos(app.compiled_scene(), wheel3_id);
        const auto w4_before = first_wheel_op_world_pos(app.compiled_scene(), wheel4_id);

        auto hist_doc_before = app.document();
        auto hist_sel_before = app.selection();
        app.history_mut().begin_drag("Shape Move Shared Wheel", hist_doc_before, hist_sel_before);
        REQUIRE(sdf_studio::apply_selection_world_translation(app.document_mut(), app.selection(), {0.0f, 3.0f, 0.0f}));
        REQUIRE(app.sync_document_to_engine("", false, false));
        REQUIRE(app.history_mut().commit_drag(app.document(), app.selection()));
        REQUIRE_FALSE(host.engine().stats().fell_back_to_full);
        REQUIRE(app.last_sync_ms() < 50.0); // sanity bound; typically < 3 ms GPU incremental
        REQUIRE(app.history().undo_count() == 1u);

        const auto w1_after = first_wheel_op_world_pos(app.compiled_scene(), wheel1_id);
        const auto w2_after = first_wheel_op_world_pos(app.compiled_scene(), wheel2_id);
        const auto w3_after = first_wheel_op_world_pos(app.compiled_scene(), wheel3_id);
        const auto w4_after = first_wheel_op_world_pos(app.compiled_scene(), wheel4_id);
        REQUIRE(std::abs(w1_after[1] - w1_before[1]) > 0.5f);
        REQUIRE(std::abs(w2_after[1] - w2_before[1]) > 0.5f);
        REQUIRE(std::abs(w3_after[1] - w3_before[1]) > 0.5f);
        REQUIRE(std::abs(w4_after[1] - w4_before[1]) > 0.5f);

        // 4) Undo & Redo via StudioApp
        REQUIRE(app.undo());
        const auto w1_undo = first_wheel_op_world_pos(app.compiled_scene(), wheel1_id);
        REQUIRE(std::hypot(w1_undo[0] - w1_before[0], w1_undo[1] - w1_before[1]) < 1e-3f);
        REQUIRE(app.redo());
        const auto w1_redo = first_wheel_op_world_pos(app.compiled_scene(), wheel1_id);
        REQUIRE(std::hypot(w1_redo[0] - w1_after[0], w1_redo[1] - w1_after[1]) < 1e-3f);

        // 5) Make Unique on Wheel 1 -> isolate from Wheels 2..4
        REQUIRE(app.make_selected_unique());
        const uint32_t unique_cid = app.document().objects[1].cid;
        REQUIRE(unique_cid != 1u);
        REQUIRE(sdf_studio::doc::count_cid_users(app.document(), 1u) == 3u);
        REQUIRE(sdf_studio::doc::count_cid_users(app.document(), unique_cid) == 1u);

        const auto w2_pre_iso = first_wheel_op_world_pos(app.compiled_scene(), wheel2_id);
        REQUIRE(sdf_studio::apply_selection_world_translation(app.document_mut(), app.selection(), {2.5f, 0.0f, 0.0f}));
        REQUIRE(app.sync_document_to_engine("Move Unique Wheel Shape", true, false));
        const auto w1_iso = first_wheel_op_world_pos(app.compiled_scene(), wheel1_id);
        const auto w2_iso = first_wheel_op_world_pos(app.compiled_scene(), wheel2_id);
        REQUIRE(std::abs((w1_iso[0] - w1_redo[0]) - 2.5f) < 0.05f);
        REQUIRE(std::hypot(w2_iso[0] - w2_pre_iso[0], w2_iso[2] - w2_pre_iso[2]) < 1e-4f);

        // 6) Verify Object res drives LOD scale
        REQUIRE(app.set_object_res(wheel1_id, 24u));
        const float low_lod = app.effective_lod_scale();
        REQUIRE(app.set_object_res(wheel1_id, 112u));
        const float high_lod = app.effective_lod_scale();
        REQUIRE(high_lod > low_lod * 1.5f);

        // 7) Save .sdfdoc and .mcsg into M:\...\.work\tmp and reload cleanly
        std::error_code ec;
        std::filesystem::create_directories(work_tmp_dir(), ec);
        const auto sdf_out = work_tmp_dir() / "p52_car_roundtrip.sdfdoc";
        const auto mcsg_out = work_tmp_dir() / "p52_car_roundtrip.mcsg";
        REQUIRE(app.save_document_file(sdf_out, true, &err));
        REQUIRE(app.save_document_file(mcsg_out, false, &err));

        REQUIRE(app.load_document_file(sdf_out, &err));
        REQUIRE(app.document().objects.size() == 15u);
        REQUIRE(app.document().groups.size() == 12u);
        REQUIRE(app.document().objects[1].cid == unique_cid);
        REQUIRE(app.document().objects[1].res == 112u);

        REQUIRE(app.load_document_file(mcsg_out, &err));
        REQUIRE(app.document().objects.size() == 15u);
        REQUIRE(app.document().groups.size() == 12u);

        host.wait_gpu_idle();
        return 0;
    });
    REQUIRE(guard_rc == 0);
}

TEST_CASE("Probe_Flip_Euler_Roundtrip preserves det < 0 orthogonal bases across Euler edits and exercises Tunnel Cut",
          "[sdf_studio][workflow][wave_a]") {
    using namespace sdf_studio;
    // 1. Check Euler round-trip preserving reflection (det = -1) across all 3 axis flips
    const std::array<float, 9> base = euler_deg_to_basis({23.0f, -41.0f, 67.0f}, false);
    for (int axis = 0; axis < 3; ++axis) {
        std::array<float, 9> flipped = base;
        for (int c = 0; c < 3; ++c) {
            flipped[size_t(c) * 3u + size_t(axis)] = -flipped[size_t(c) * 3u + size_t(axis)];
        }
        const float det_in =
            flipped[0] * (flipped[4] * flipped[8] - flipped[5] * flipped[7]) -
            flipped[3] * (flipped[1] * flipped[8] - flipped[2] * flipped[7]) +
            flipped[6] * (flipped[1] * flipped[5] - flipped[2] * flipped[4]);
        REQUIRE(det_in < -0.99f);

        const std::array<float, 3> deg = basis_to_euler_deg(flipped);
        const std::array<float, 9> restored = euler_deg_to_basis(deg, det_in < 0.0f);
        const float det_out =
            restored[0] * (restored[4] * restored[8] - restored[5] * restored[7]) -
            restored[3] * (restored[1] * restored[8] - restored[2] * restored[7]) +
            restored[6] * (restored[1] * restored[5] - restored[2] * restored[4]);
        REQUIRE(det_out < -0.99f);
        for (size_t i = 0; i < 9; ++i) {
            REQUIRE(std::abs(restored[i] - flipped[i]) < 1e-3f);
        }
    }

    // 2. End-to-end Tunnel Cut along camera view in StudioApp
    const int rc = run_guarded_bench([](BenchGpuBudget&) -> int {
        StudioHostOptions opts{};
        opts.width = 960;
        opts.height = 600;
        opts.visible = false;
        opts.vsync = false;
        StudioHost host(opts);
        StudioApp app(host);
        app.tick_frame(true, true);

        const size_t edits_before = host.engine().edit_count();
        REQUIRE(app.cut_tunnel_along_view(3.5f));
        app.tick_frame(true, false);
        const size_t edits_after = host.engine().edit_count();
        REQUIRE(edits_after == edits_before + 1u);
        REQUIRE(app.selection().shape_mode);
        const auto* obj = doc::find_object(app.document(), app.selection().object_id);
        REQUIRE(obj != nullptr);
        const auto* grp = doc::find_group_by_cid(app.document(), obj->cid);
        REQUIRE(grp != nullptr);
        const auto* op = doc::find_op_recursive(grp->ops, app.selection().op_id);
        REQUIRE(op != nullptr);
        REQUIRE(op->mode == "sub");
        REQUIRE(op->type == "cylinder");
        REQUIRE(op->name == "TunnelCut");

        host.wait_gpu_idle();
        return 0;
    });
    REQUIRE(rc == 0);
}

TEST_CASE("Probe_SurfaceSnap_Accuracy aligns pivot to target surface <= 0.02mm and aligns local up axis with normal",
          "[sdf_studio][workflow][wave_b]") {
    using namespace sdf_studio;
    const int rc = run_guarded_bench([](BenchGpuBudget&) -> int {
        StudioHostOptions opts{};
        opts.width = 1280;
        opts.height = 720;
        opts.visible = false;
        opts.vsync = false;
        StudioHost host(opts);
        StudioApp app(host);

        app.new_blank_document();
        auto& d = app.document_mut();
        d.z_up_coords = true;
        d.groups.clear();
        d.objects.clear();

        // Group 1: Base Sphere R=16mm; Group 2: Small Bolt cylinder R=1.5mm H=3mm
        uint32_t sphere_op_id = 0u;
        const uint32_t o_base_id = doc::add_object_with_primitive(d, "BaseSphere", "sphere", &sphere_op_id);
        {
            auto* o_base = doc::find_object(d, o_base_id);
            REQUIRE(o_base != nullptr);
            o_base->transform.t = {0.0f, 0.0f, 16.0f}; // World Y-up center (0, 16, 0)
            o_base->has_t = true;
            auto* g_base = doc::find_group_by_cid(d, o_base->cid);
            REQUIRE(g_base != nullptr);
            auto* op_sphere = doc::find_op_recursive(g_base->ops, sphere_op_id);
            REQUIRE(op_sphere != nullptr);
            op_sphere->transform.t = {0.0f, 0.0f, 0.0f};
            op_sphere->transform.s = {16.0f, 16.0f, 16.0f};
        }

        uint32_t bolt_op_id = 0u;
        const uint32_t o_bolt_id = doc::add_object_with_primitive(d, "Bolt", "cylinder", &bolt_op_id);
        {
            auto* o_bolt = doc::find_object(d, o_bolt_id);
            REQUIRE(o_bolt != nullptr);
            o_bolt->transform.t = {36.0f, 0.0f, 16.0f}; // Initially aside on X
            o_bolt->has_t = true;
            auto* g_bolt = doc::find_group_by_cid(d, o_bolt->cid);
            REQUIRE(g_bolt != nullptr);
            auto* op_bolt = doc::find_op_recursive(g_bolt->ops, bolt_op_id);
            REQUIRE(op_bolt != nullptr);
            op_bolt->transform.t = {0.0f, 0.0f, 0.0f};
            op_bolt->transform.s = {1.5f, 1.5f, 3.0f};
        }

        REQUIRE(app.sync_document_to_engine("Setup Surface Snap", false, false));

        app.camera().set_pose({0.0f, 16.0f, 0.0f}, 0.25f, 0.35f, 90.0f);
        app.select_object(o_bolt_id, 0u);
        app.history_mut().reset(app.document(), app.selection());
        for (int f = 0; f < 16; ++f) {
            REQUIRE(app.tick_frame(f == 0, f == 0));
        }

        // Project a visible point on the front/upper hemisphere of BaseSphere onto viewport
        const float kInvS2 = 0.70710678f;
        const std::array<float, 3> surf_pt{4.0f, 16.0f + 16.0f * kInvS2 * 0.9f, 16.0f * kInvS2 * 0.9f};
        ImVec2 hit_sc{};
        const auto cam_v = app.camera().to_camera_view(host.engine().output_width(), host.engine().output_height());
        REQUIRE(project_world_to_screen(cam_v, app.last_viewport_rect(), surf_pt, hit_sc));

        app.set_snap_embed_mm(0.0f);
        REQUIRE(app.snap_selected_to_surface_at_viewport_pos(hit_sc.x, hit_sc.y, true));

        const GizmoFrame f_snapped = compute_selection_world_frame(app.document(), app.selection(), GizmoSpace::Local);
        REQUIRE(f_snapped.valid);
        const float dx = f_snapped.origin_world[0] - 0.0f;
        const float dy = f_snapped.origin_world[1] - 16.0f;
        const float dz = f_snapped.origin_world[2] - 0.0f;
        const float r = std::sqrt(dx * dx + dy * dy + dz * dz);
        REQUIRE(std::abs(r - 16.0f) <= 0.02f);

        const std::array<float, 3> n_exp{dx / r, dy / r, dz / r};
        const float dot_up = f_snapped.axes_world[2][0] * n_exp[0] +
                             f_snapped.axes_world[2][1] * n_exp[1] +
                             f_snapped.axes_world[2][2] * n_exp[2];
        REQUIRE(dot_up > 0.995f);

        // Check embed offset + Undo round-trip
        app.set_snap_embed_mm(2.0f);
        REQUIRE(app.snap_selected_to_surface_at_viewport_pos(hit_sc.x, hit_sc.y, true));
        const GizmoFrame f_embed = compute_selection_world_frame(app.document(), app.selection(), GizmoSpace::Local);
        const float r_embed = std::hypot(f_embed.origin_world[0],
                                         std::hypot(f_embed.origin_world[1] - 16.0f, f_embed.origin_world[2]));
        REQUIRE(std::abs(r_embed - 14.0f) <= 0.02f);

        REQUIRE(app.undo());
        REQUIRE(app.undo());
        const GizmoFrame f_undo = compute_selection_world_frame(app.document(), app.selection(), GizmoSpace::Local);
        REQUIRE(std::abs(f_undo.origin_world[0] - 36.0f) < 0.05f);

        host.wait_gpu_idle();
        return 0;
    });
    REQUIRE(rc == 0);
}

TEST_CASE("Probe_DropToFloor_And_OrbitOnCursor verifies Y=0 landing and < 1px pivot drift during cursor orbit",
          "[sdf_studio][workflow][wave_b]") {
    using namespace sdf_studio;
    const int rc = run_guarded_bench([](BenchGpuBudget&) -> int {
        StudioHostOptions opts{};
        opts.width = 1280;
        opts.height = 720;
        opts.visible = false;
        opts.vsync = false;
        StudioHost host(opts);
        StudioApp app(host);

        app.new_blank_document();
        auto& d = app.document_mut();
        d.z_up_coords = true;
        d.groups.clear();
        d.objects.clear();

        uint32_t sp_op_id = 0u;
        const uint32_t ball_id = doc::add_object_with_primitive(d, "FloatingBall", "sphere", &sp_op_id);
        {
            auto* o = doc::find_object(d, ball_id);
            REQUIRE(o != nullptr);
            o->transform.t = {5.0f, -3.0f, 34.0f}; // World center Y=34 -> bottom at Y=22
            o->has_t = true;
            auto* g = doc::find_group_by_cid(d, o->cid);
            REQUIRE(g != nullptr);
            auto* sp = doc::find_op_recursive(g->ops, sp_op_id);
            REQUIRE(sp != nullptr);
            sp->transform.t = {0.0f, 0.0f, 0.0f};
            sp->transform.s = {12.0f, 12.0f, 12.0f};
        }
        REQUIRE(app.sync_document_to_engine("Setup Drop Floor", false, false));

        app.select_object(ball_id, 0u);
        app.history_mut().reset(app.document(), app.selection());
        REQUIRE(app.drop_selected_to_floor());
        const GizmoFrame f_floor = compute_selection_world_frame(app.document(), app.selection(), GizmoSpace::World);
        REQUIRE(f_floor.valid);
        // Bottom = Y_center - radius 12 -> center must be Y = 12.0 +- 0.02 mm
        REQUIRE(std::abs(f_floor.origin_world[1] - 12.0f) <= 0.02f);

        REQUIRE(app.undo());
        const GizmoFrame f_restored = compute_selection_world_frame(app.document(), app.selection(), GizmoSpace::World);
        REQUIRE(std::abs(f_restored.origin_world[1] - 34.0f) <= 0.02f);

        // Orbit-on-Cursor: aim at off-center surface pixel on the sphere and orbit around that hit point
        REQUIRE(app.drop_selected_to_floor());
        app.camera().set_pose({0.0f, 12.0f, 0.0f}, 0.1f, 0.25f, 80.0f);
        for (int f = 0; f < 16; ++f) {
            REQUIRE(app.tick_frame(f == 0, f == 0));
        }

        const auto vp = app.last_viewport_rect();
        const uint32_t ew = host.engine().output_width();
        const uint32_t eh = host.engine().output_height();
        const auto cam0 = app.camera().to_camera_view(ew, eh);
        const std::array<float, 3> approx_surf{9.0f, 15.0f, 12.0f * 0.6f};
        ImVec2 aim_sc{};
        REQUIRE(project_world_to_screen(cam0, vp, approx_surf, aim_sc));
        uint32_t px = 0u, py = 0u;
        REQUIRE(viewport_to_engine_pixel(vp, ew, eh, aim_sc.x, aim_sc.y, px, py));

        const auto hit = host.engine().pick_surface_fast(px, py);
        REQUIRE(hit.ok());
        const std::array<float, 3> pivot{hit.value().point.x, hit.value().point.y, hit.value().point.z};

        ImVec2 sc_before{};
        REQUIRE(project_world_to_screen(cam0, vp, pivot, sc_before));
        REQUIRE(app.begin_alt_orbit_at_pixel(px, py));

        for (int s = 0; s < 15; ++s) {
            app.camera().orbit_around_point(pivot, 12.0f, -6.0f);
        }

        const auto cam1 = app.camera().to_camera_view(ew, eh);
        ImVec2 sc_after{};
        REQUIRE(project_world_to_screen(cam1, vp, pivot, sc_after));
        const float drift_px = std::hypot(sc_after.x - sc_before.x, sc_after.y - sc_before.y);
        REQUIRE(drift_px < 1.0f);

        host.wait_gpu_idle();
        return 0;
    });
    REQUIRE(rc == 0);
}

TEST_CASE("P-032 Copy/Paste/Cut (Ctrl+C/V/X), RU/IME scancode, AltGr, FocusScope, Shared cid & Gizmo safety",
          "[sdf_studio][workflow][clipboard][p032][hardware]") {
    REQUIRE(sdf_studio::StudioHost::map_scancode_to_win32_vk(0x2Eu) == 'C');
    REQUIRE(sdf_studio::StudioHost::map_scancode_to_win32_vk(0x2Fu) == 'V');
    REQUIRE(sdf_studio::StudioHost::map_scancode_to_win32_vk(0x2Du) == 'X');

    const int rc = run_guarded_bench([](BenchGpuBudget& /*budget*/) -> int {
        sdf_studio::StudioHostOptions opts{};
        opts.width = 1280;
        opts.height = 800;
        opts.visible = false;
        opts.vsync = false;

        sdf_studio::StudioHost host(opts);
        sdf_studio::StudioApp app(host);
        app.set_use_os_clipboard(false); // Never touch user OS clipboard in headless tests
        app.new_blank_document();

        const uint32_t obj1_id = app.document().objects[0].id;
        auto* grp1 = sdf_studio::doc::find_group_by_cid(app.document_mut(), app.document().objects[0].cid);
        REQUIRE(grp1 != nullptr);
        const uint32_t op1_id = grp1->ops[0].id;
        const uint32_t op2_id = sdf_studio::doc::add_op_to_group(app.document_mut(), *grp1, "sphere", "");
        REQUIRE(app.sync_document_to_engine("Add Sphere", true, false));

        for (int i = 0; i < 3; ++i) REQUIRE(app.tick_frame(true, true));

        // 1) Last object cut guard: Cut on single object fails to delete but copies payload
        REQUIRE(app.document().objects.size() == 1u);
        app.set_focus_scope(sdf_studio::FocusScope::Objects);
        REQUIRE_FALSE(app.cut_selected());
        REQUIRE(app.document().objects.size() == 1u);
        REQUIRE(app.clipboard().has_payload());

        // 2) Focus bug regression check: enter Shape mode in Stack, then call select_object(obj1_id, 0)
        app.set_focus_scope(sdf_studio::FocusScope::Stack);
        app.set_shape_mode(true);
        app.select_object(obj1_id, 0); // Must reset shape_mode = false
        REQUIRE_FALSE(app.selection().shape_mode);
        app.set_focus_scope(sdf_studio::FocusScope::Objects);

        // 3) Ctrl+C via ImGui key events -> Ctrl+V Unique (+12mm) -> Ctrl+Shift+V Instance (+24mm) -> AltGr blocked
        ImGuiIO& io = ImGui::GetIO();
        auto send_shortcut = [&](ImGuiKey key, bool ctrl, bool shift, bool alt) {
            host.set_test_key_modifiers(ctrl, shift, alt);
            io.AddKeyEvent(key, true);
            REQUIRE(app.tick_frame(false, false));
            io.AddKeyEvent(key, false);
            host.clear_test_key_modifiers();
            REQUIRE(app.tick_frame(false, false));
        };

        // AltGr = Ctrl + Alt must NOT trigger Ctrl+V
        send_shortcut(ImGuiKey_V, true, false, true);
        REQUIRE(app.document().objects.size() == 1u);

        // Pure Ctrl+C then Ctrl+V (Unique)
        send_shortcut(ImGuiKey_C, true, false, false);
        send_shortcut(ImGuiKey_V, true, false, false);
        REQUIRE(app.document().objects.size() == 2u);
        const uint32_t obj_uniq_id = app.document().objects.back().id;
        REQUIRE(app.document().objects[1].cid != app.document().objects[0].cid);
        REQUIRE(std::abs(app.document().objects[1].transform.t[0] - 12.0f) < 1e-3f);

        // Paste as Instance (Ctrl+Shift+V -> same cid as obj1)
        send_shortcut(ImGuiKey_V, true, true, false);
        REQUIRE(app.document().objects.size() == 3u);
        REQUIRE(app.document().objects[2].cid == app.document().objects[0].cid);
        REQUIRE(std::abs(app.document().objects[2].transform.t[0] - 24.0f) < 1e-3f);

        // 4) Gizmo active drag protection: simulate drag state, then paste -> drag resets and object stays
        app.gizmo().set_tool(sdf_studio::GizmoTool::Translate);
        REQUIRE(app.document().objects.size() == 3u);
        app.history_mut().begin_drag("Simulated Drag", app.document(), app.selection());
        REQUIRE(app.paste_clipboard(false, false));
        REQUIRE(app.document().objects.size() == 4u);
        REQUIRE_FALSE(app.gizmo().is_dragging());
        REQUIRE_FALSE(app.history().is_dragging());
        REQUIRE(app.tick_frame(true, false));
        REQUIRE(app.document().objects.size() == 4u);

        // 5) Open viewport context popup cleanly via RMB short click -> Ctrl+V does NOT paste while popup is open
        const auto vp_rect = app.last_viewport_rect();
        host.set_test_mouse_pos(vp_rect.x + vp_rect.w * 0.5f, vp_rect.y + vp_rect.h * 0.5f);
        REQUIRE(app.tick_frame(false, false));
        io.AddMouseButtonEvent(ImGuiMouseButton_Right, true);
        REQUIRE(app.tick_frame(false, false));
        io.AddMouseButtonEvent(ImGuiMouseButton_Right, false);
        REQUIRE(app.tick_frame(false, false));
        send_shortcut(ImGuiKey_V, true, false, false);
        REQUIRE(app.document().objects.size() == 4u);
        io.AddKeyEvent(ImGuiKey_Escape, true);
        REQUIRE(app.tick_frame(false, false));
        io.AddKeyEvent(ImGuiKey_Escape, false);
        host.clear_test_mouse_pos();
        REQUIRE(app.tick_frame(false, false));

        // 6) Shape mode Copy / Cut / Paste in STACK + last-op delete guard
        app.select_object(obj1_id, op2_id);
        app.set_shape_mode(true);
        app.set_focus_scope(sdf_studio::FocusScope::Stack);
        REQUIRE(app.copy_selected());
        app.select_object(obj_uniq_id, 0); // Switch to unique object
        app.set_shape_mode(true);
        app.set_focus_scope(sdf_studio::FocusScope::Stack);
        const auto* ugrp_before = sdf_studio::doc::find_group_by_cid(app.document(), app.document().objects[1].cid);
        const size_t ops_before = ugrp_before->ops.size();
        REQUIRE(app.paste_clipboard(false, false));
        const auto* ugrp_after = sdf_studio::doc::find_group_by_cid(app.document(), app.document().objects[1].cid);
        REQUIRE(ugrp_after->ops.size() == ops_before + 1u);

        // Cut down to 1 op and verify Delete / Cut guard preserves the object!
        app.select_object(obj1_id, op2_id);
        app.set_shape_mode(true);
        app.set_focus_scope(sdf_studio::FocusScope::Stack);
        REQUIRE(app.cut_selected());
        REQUIRE(app.document().objects.size() == 4u);
        app.select_object(obj1_id, op1_id);
        app.set_shape_mode(true);
        app.set_focus_scope(sdf_studio::FocusScope::Stack);
        const size_t objs_now = app.document().objects.size();
        REQUIRE_FALSE(app.delete_selected()); // Cannot delete last op; MUST NOT delete whole object
        REQUIRE(app.document().objects.size() == objs_now);

        std::string verr;
        REQUIRE(sdf_studio::doc::validate_scene_document(app.document(), &verr));

        host.wait_gpu_idle();
        return 0;
    });
    REQUIRE(rc == 0);
}

TEST_CASE("P-032 Interactive Array Drag (Shift+Gizmo + Wheel), D+Drag+Wheel, Micro mid-drag & GPU 5x5x5 Blend probe",
          "[sdf_studio][workflow][array][p032][hardware]") {
    const int rc = run_guarded_bench([](BenchGpuBudget& /*budget*/) -> int {
        sdf_studio::StudioHostOptions opts{};
        opts.width = 1280;
        opts.height = 800;
        opts.visible = false;
        opts.vsync = false;

        sdf_studio::StudioHost host(opts);
        sdf_studio::StudioApp app(host);
        app.set_use_os_clipboard(false);
        app.new_blank_document();

        const uint32_t obj_id = app.document().objects[0].id;
        auto* grp = sdf_studio::doc::find_group_by_cid(app.document_mut(), app.document().objects[0].cid);
        REQUIRE(grp != nullptr);
        grp->ops[0].transform.s = {3.5f, 3.5f, 3.5f};
        REQUIRE(app.sync_document_to_engine("Resize Block", false, true));
        for (int i = 0; i < 4; ++i) REQUIRE(app.tick_frame(true, true));

        const auto vp = app.last_viewport_rect();
        const uint32_t ew = host.engine().output_width();
        const uint32_t eh = host.engine().output_height();
        auto cam_v = app.camera().to_camera_view(ew, eh);
        cam_v.lod_scale = app.effective_lod_scale();

        // 1) Start drag on Gizmo AxisX WITH Shift -> enters InteractiveArrayDrag; Wheel updates count!
        app.select_object(obj_id, 0u);
        app.gizmo().set_tool(sdf_studio::GizmoTool::Translate);
        app.gizmo().set_space(sdf_studio::GizmoSpace::World);
        const auto fr = sdf_studio::compute_selection_world_frame(app.document(), app.selection(), sdf_studio::GizmoSpace::World);
        REQUIRE(fr.valid);
        ImVec2 c_px{}, x_tip_px{};
        REQUIRE(sdf_studio::project_world_to_screen(cam_v, vp, fr.origin_world, c_px));
        // Find AxisX handle pixel near +50% of axis length
        ImVec2 hit_px = c_px;
        for (float u = 0.25f; u <= 0.9f; u += 0.1f) {
            const std::array<float, 3> pt{
                fr.origin_world[0] + fr.axes_world[0][0] * 12.0f * u,
                fr.origin_world[1] + fr.axes_world[0][1] * 12.0f * u,
                fr.origin_world[2] + fr.axes_world[0][2] * 12.0f * u,
            };
            ImVec2 sp{};
            if (sdf_studio::project_world_to_screen(cam_v, vp, pt, sp)) {
                if (app.gizmo().hit_test(fr, cam_v, vp, sp.x, sp.y) == sdf_studio::GizmoHandle::AxisX) {
                    hit_px = sp;
                    break;
                }
            }
        }
        if (app.gizmo().hit_test(fr, cam_v, vp, hit_px.x, hit_px.y) == sdf_studio::GizmoHandle::AxisX) {
            ImGuiIO& io = ImGui::GetIO();
            host.set_test_mouse_pos(hit_px.x, hit_px.y);
            host.set_test_key_modifiers(false, true, false); // Shift pressed AT start!
            REQUIRE(app.tick_frame(false, false));

            io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            REQUIRE(app.tick_frame(false, false));
            REQUIRE(app.gizmo().is_array_dragging());

            // Move mouse + wheel up (+2 copies -> N=5)
            host.set_test_mouse_pos(hit_px.x + 70.0f, hit_px.y);
            io.AddMouseWheelEvent(0.0f, 2.0f);
            REQUIRE(app.tick_frame(false, false));
            REQUIRE(app.gizmo().array_drag_count() == 5u);

            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            host.clear_test_key_modifiers();
            host.clear_test_mouse_pos();
            REQUIRE(app.tick_frame(true, false));

            REQUIRE(app.document().objects[0].has_array);
            REQUIRE(app.document().objects[0].array.count[0] == 5u);
            REQUIRE(host.engine().edit_count() == 5u);
        }

        // 2) Non-regression: start drag WITHOUT Shift, then press Shift mid-drag -> normal move (micro=0.2x), NOT Array!
        app.document_mut().objects[0].has_array = false;
        REQUIRE(app.sync_document_to_engine("Clear Array", true, false));
        {
            const auto fr2 = sdf_studio::compute_selection_world_frame(app.document(), app.selection(), sdf_studio::GizmoSpace::World);
            ImGuiIO& io = ImGui::GetIO();
            app.gizmo().begin_array_free_drag(cam_v, app.document(), app.selection(), c_px);
            app.gizmo().adjust_array_drag_count(3); // N=6
            REQUIRE(app.gizmo().array_drag_count() == 6u);
            app.gizmo().reset_drag();
            host.set_test_mouse_pos(c_px.x, c_px.y);
            host.clear_test_key_modifiers();
            REQUIRE(app.tick_frame(false, false));
            app.gizmo().begin_surface_drag(sdf_studio::GizmoHandle::SurfaceFreeMove, cam_v, app.document(), app.selection(), c_px);
            REQUIRE_FALSE(app.gizmo().is_array_dragging());
            host.set_test_key_modifiers(false, true, false); // Shift mid-drag
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            host.set_test_mouse_pos(c_px.x + 25.0f, c_px.y);
            REQUIRE(app.tick_frame(false, false));
            REQUIRE_FALSE(app.gizmo().is_array_dragging());
            REQUIRE_FALSE(app.document().objects[0].has_array);
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            host.clear_test_key_modifiers();
            host.clear_test_mouse_pos();
            REQUIRE(app.tick_frame(false, false));
        }

        // 3) GPU stress check: 5x5x5 = 125 instances with SmoothUnion Blend k = 1.8mm -> zero overflow, clean Bake & Undo!
        app.document_mut().objects[0].has_array = true;
        app.document_mut().objects[0].array.enabled = true;
        app.document_mut().objects[0].array.mode = sdf_studio::doc::ArrayMode::Grid3D;
        app.document_mut().objects[0].array.vector_step = false;
        app.document_mut().objects[0].array.count = {5u, 5u, 5u};
        app.document_mut().objects[0].array.spacing_mm = {9.0f, 9.0f, 9.0f};
        app.document_mut().objects[0].array.centered = true;
        app.document_mut().objects[0].array.blend_op = sdf_studio::doc::ArrayBlendOp::SmoothUnion;
        app.document_mut().objects[0].array.blend_k_mm = 1.8f;
        REQUIRE(app.sync_document_to_engine("5x5x5 Array", true, true));
        REQUIRE(host.engine().edit_count() == 125u);

        for (int f = 0; f < 6; ++f) REQUIRE(app.tick_frame(true, f == 0));
        host.engine().flush();
        const auto st = host.engine().stats();
        INFO("5x5x5 Smooth Array render_gpu_ms=" << st.render_gpu_ms
             << " select_overflow=" << st.select_overflow
             << " fell_back_to_full=" << st.fell_back_to_full);
        REQUIRE(st.select_overflow == 0u);
        REQUIRE(st.render_gpu_ms <= 6.0);

        // Pick array instance and Bake Array (Unique) -> 125 objects -> single Undo restores 1 object!
        REQUIRE(app.bake_selected_array(true));
        REQUIRE(app.document().objects.size() == 125u);
        REQUIRE(app.undo());
        REQUIRE(app.document().objects.size() == 1u);

        std::string verr;
        REQUIRE(sdf_studio::doc::validate_scene_document(app.document(), &verr));
        host.wait_gpu_idle();
        return 0;
    });
    REQUIRE(rc == 0);
}

TEST_CASE("P032 Step 5B.2: 2D/3D Tubes, curve control points, gizmo radius, presets, and pick_surface_excluding",
          "[sdf_studio][workflow][p032][tubes]") {
    const int rc = run_guarded_bench([](BenchGpuBudget& /*budget*/) -> int {
        sdf_studio::StudioHostOptions opts{};
        opts.width = 1280;
        opts.height = 800;
        opts.visible = false;
        opts.vsync = false;

        sdf_studio::StudioHost host(opts);
        sdf_studio::StudioApp app(host);
        app.set_use_os_clipboard(false);
        app.new_blank_document();

        auto& d = app.document_mut();
        REQUIRE(d.objects.size() == 1u);
        const uint32_t obj_id = d.objects[0].id;
        auto* grp = sdf_studio::doc::find_group_by_cid(d, d.objects[0].cid);
        REQUIRE(grp != nullptr);

        // Place target sphere at world (20, 0, 0) -> doc Z-up (20, 0, 0) with radius 6mm
        auto* base_sp = &grp->ops[0];
        base_sp->type = "sphere";
        base_sp->transform.t = {20.0f, 0.0f, 0.0f};
        base_sp->transform.s = {6.0f, 6.0f, 6.0f};

        // Add Tube, Pipe, and Rhombus ops
        const uint32_t tube_id = sdf_studio::doc::add_op_to_group(d, *grp, "tube", "");
        const uint32_t pipe_id = sdf_studio::doc::add_op_to_group(d, *grp, "pipe", "");
        const uint32_t rhmb_id = sdf_studio::doc::add_op_to_group(d, *grp, "rhombus", "");
        REQUIRE(tube_id != 0u);
        REQUIRE(pipe_id != 0u);
        REQUIRE(rhmb_id != 0u);

        auto* tube_op = sdf_studio::doc::find_op_recursive(grp->ops, tube_id);
        auto* pipe_op = sdf_studio::doc::find_op_recursive(grp->ops, pipe_id);
        auto* rhmb_op = sdf_studio::doc::find_op_recursive(grp->ops, rhmb_id);
        REQUIRE(tube_op != nullptr);
        REQUIRE(pipe_op != nullptr);
        REQUIRE(rhmb_op != nullptr);
        REQUIRE(sdf_studio::doc::is_curve_op_type(tube_op->type));
        REQUIRE(sdf_studio::doc::is_curve_op_type(pipe_op->type));
        REQUIRE_FALSE(sdf_studio::doc::is_curve_op_type(rhmb_op->type));

        rhmb_op->rhombus_y_mid = 0.45f;
        rhmb_op->round_pct = 0.25f;
        rhmb_op->has_round_pct = true;
        rhmb_op->transform.t = {-18.0f, 0.0f, 0.0f};

        tube_op->transform.t = {0.0f, 0.0f, 0.0f};
        sdf_studio::doc::apply_tube_preset(*tube_op, 1); // Corrugated Bellows
        sdf_studio::doc::TubeFittingSpec hex_fit{};
        hex_fit.kind = sdf_studio::doc::TubeFittingKind::HexNut;
        hex_fit.u = 0.5f;
        hex_fit.width_mm = 6.0f;
        hex_fit.radius_add_mm = 2.5f;
        tube_op->tube_fittings.push_back(hex_fit);

        REQUIRE(app.sync_document_to_engine("Setup Tubes and Rhombus", true, true));
        for (int f = 0; f < 4; ++f) REQUIRE(app.tick_frame(f == 0, f == 0));

        // 1) Select tube point 1 and verify world<->local inverse round-trip + gizmo translate (3D vs 2D Z-lock)
        app.select_object(obj_id, tube_id);
        app.set_shape_mode(true);
        app.selection_mut().curve_point_idx = 1;

        const auto p1_before = sdf_studio::doc::find_op_recursive(app.document().groups[0].ops, tube_id)->curve_points[1].pos;
        const auto fr_p1 = sdf_studio::compute_selection_world_frame(
            app.document(), app.selection(), sdf_studio::GizmoSpace::World);
        REQUIRE(fr_p1.valid);

        std::array<float, 3> world_chk{}, local_chk{};
        REQUIRE(sdf_studio::op_local_to_world_point(app.document(), obj_id, tube_id, p1_before, world_chk));
        REQUIRE(std::hypot(world_chk[0] - fr_p1.origin_world[0],
                           std::hypot(world_chk[1] - fr_p1.origin_world[1],
                                      world_chk[2] - fr_p1.origin_world[2])) < 1e-3f);
        REQUIRE(sdf_studio::world_to_op_local_point(app.document(), obj_id, tube_id, world_chk, local_chk));
        REQUIRE(std::hypot(local_chk[0] - p1_before[0],
                           std::hypot(local_chk[1] - p1_before[1],
                                      local_chk[2] - p1_before[2])) < 1e-3f);

        // In 3D mode, world +Y shifts doc +Z (and curve_points[1].pos[2])
        sdf_studio::doc::find_op_recursive(app.document_mut().groups[0].ops, tube_id)->curve_is_3d = true;
        REQUIRE(sdf_studio::apply_selection_world_translation(
            app.document_mut(), app.selection(), {2.5f, 4.0f, 0.0f}));
        const auto p1_3d = sdf_studio::doc::find_op_recursive(app.document().groups[0].ops, tube_id)->curve_points[1].pos;
        REQUIRE(std::abs((p1_3d[0] - p1_before[0]) - 2.5f) < 1e-3f);
        REQUIRE(std::abs((p1_3d[2] - p1_before[2]) - 4.0f) < 1e-3f);

        // In 2D mode, world +Y displacement along curve local Z MUST stay locked to pt0.pos[2]!
        auto& curve_mut = *sdf_studio::doc::find_op_recursive(app.document_mut().groups[0].ops, tube_id);
        curve_mut.curve_is_3d = false;
        const float z2d = curve_mut.curve_points[0].pos[2];
        curve_mut.curve_points[1].pos[2] = z2d;
        REQUIRE(sdf_studio::apply_selection_world_translation(
            app.document_mut(), app.selection(), {1.5f, 7.0f, 0.0f}));
        REQUIRE(std::abs(curve_mut.curve_points[1].pos[2] - z2d) < 1e-5f);

        // 2) Scale on selected curve point adjusts radius_mm, NOT op->transform.s
        const float r_before = curve_mut.curve_points[1].radius_mm;
        const auto s_before = curve_mut.transform.s;
        REQUIRE(sdf_studio::apply_selection_axis_scale(app.document_mut(), app.selection(), 0, 1.5f));
        REQUIRE(std::abs(curve_mut.curve_points[1].radius_mm - r_before * 1.5f) < 1e-3f);
        REQUIRE(curve_mut.transform.s == s_before);

        // 3) Shift+Drag on gizmo while editing curve point must NOT enter array drag
        {
            const auto vp = app.last_viewport_rect();
            const auto cam_v = app.camera().to_camera_view(host.engine().output_width(), host.engine().output_height());
            app.gizmo().set_tool(sdf_studio::GizmoTool::Translate);
            app.gizmo().set_space(sdf_studio::GizmoSpace::World);
            const auto fr_cur = sdf_studio::compute_selection_world_frame(
                app.document(), app.selection(), sdf_studio::GizmoSpace::World);
            ImVec2 c_px{}, hit_px{};
            if (sdf_studio::project_world_to_screen(cam_v, vp, fr_cur.origin_world, c_px)) {
                for (float dpx = 8.0f; dpx <= 90.0f; dpx += 4.0f) {
                    const ImVec2 cand{c_px.x + dpx, c_px.y};
                    if (app.gizmo().hit_test(fr_cur, cam_v, vp, cand.x, cand.y) == sdf_studio::GizmoHandle::AxisX) {
                        hit_px = cand;
                        break;
                    }
                }
                if (app.gizmo().hit_test(fr_cur, cam_v, vp, hit_px.x, hit_px.y) == sdf_studio::GizmoHandle::AxisX) {
                    ImGuiIO& io = ImGui::GetIO();
                    host.set_test_mouse_pos(hit_px.x, hit_px.y);
                    host.set_test_key_modifiers(false, true, false);
                    REQUIRE(app.tick_frame(false, false));
                    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
                    REQUIRE(app.tick_frame(false, false));
                    REQUIRE_FALSE(app.gizmo().is_array_dragging());
                    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
                    host.clear_test_key_modifiers();
                    host.clear_test_mouse_pos();
                    REQUIRE(app.tick_frame(false, false));
                }
            }
        }

        // 4) Delete Curve Point hotkey (Backspace) + Undo restores point count
        if (curve_mut.curve_points.size() <= 2u) {
            curve_mut.curve_points.push_back({{12.0f, 3.0f, 0.0f}, 3.5f, false, {}, {}, true});
        }
        const size_t n_pts_del = curve_mut.curve_points.size();
        REQUIRE(n_pts_del >= 3u);
        REQUIRE(app.sync_document_to_engine("Before Point Delete", true, false));
        {
            const auto vp = app.last_viewport_rect();
            host.set_test_mouse_pos(vp.x + 0.5f * vp.w, vp.y + 0.5f * vp.h);
            ImGuiIO& io = ImGui::GetIO();
            io.AddKeyEvent(ImGuiKey_Backspace, true);
            REQUIRE(app.tick_frame(true, false));
            io.AddKeyEvent(ImGuiKey_Backspace, false);
            host.clear_test_mouse_pos();
        }
        REQUIRE(sdf_studio::doc::find_op_recursive(app.document().groups[0].ops, tube_id)->curve_points.size() == n_pts_del - 1u);
        REQUIRE(app.undo());
        REQUIRE(sdf_studio::doc::find_op_recursive(app.document().groups[0].ops, tube_id)->curve_points.size() == n_pts_del);

        // 5) pick_surface_excluding ignores tube_id's edits and hits base sphere (20, 0, 0) R=6mm cleanly
        auto* tube_for_snap = sdf_studio::doc::find_op_recursive(app.document_mut().groups[0].ops, tube_id);
        REQUIRE(tube_for_snap != nullptr);
        tube_for_snap->curve_points[1].pos = {20.0f, 0.0f, 0.0f};
        tube_for_snap->curve_points[1].radius_mm = 7.5f; // overlaps sphere so ray hits tube first unless excluded!
        REQUIRE(app.sync_document_to_engine("Overlap Sphere", true, false));
        sdf_studio::StudioRay snap_ray{};
        snap_ray.o = {20.0f, 0.0f, -30.0f};
        snap_ray.d = {0.0f, 0.0f, 1.0f};
        std::array<float, 3> hit_w{}, n_w{};
        REQUIRE(app.pick_surface_excluding(snap_ray, tube_id, hit_w, n_w));
        // Sphere center (20,0,0), radius 6 => front hit along +Z at z = -6, normal ~ (0,0,-1)
        REQUIRE(std::abs(hit_w[0] - 20.0f) < 0.08f);
        REQUIRE(std::abs(hit_w[1] - 0.0f) < 0.08f);
        REQUIRE(std::abs(hit_w[2] + 6.0f) < 0.10f);
        REQUIRE(n_w[2] < -0.95f);

        std::string verr;
        REQUIRE(sdf_studio::doc::validate_scene_document(app.document(), &verr));
        host.wait_gpu_idle();
        return 0;
    });
    REQUIRE(rc == 0);
}

TEST_CASE("P032 Studio Demo Scenes for Array/Copy and 2D/3D Tubes/Rhombus",
          "[sdf_studio][workflow][p032][demo]") {
    const int rc = run_guarded_bench([](BenchGpuBudget& /*budget*/) -> int {
        sdf_studio::StudioHostOptions opts{};
        opts.width = 1600;
        opts.height = 900;
        opts.visible = false;
        opts.vsync = false;

        sdf_studio::StudioHost host(opts);
        sdf_studio::StudioApp app(host);
        app.set_use_os_clipboard(false);
        app.set_debug_view(sdf_engine::DebugView::Shaded);
        std::filesystem::create_directories(work_tmp_dir());

        auto verify_nonempty_frame = [&]() {
            std::vector<uint8_t> rgba;
            uint32_t cw = 0u, ch = 0u;
            REQUIRE(app.tick_frame(true, false, [&](const std::vector<uint8_t>& buf, uint32_t w, uint32_t h) {
                rgba = buf;
                cw = w;
                ch = h;
            }));
            REQUIRE(cw > 0u);
            REQUIRE(ch > 0u);
            size_t lit = 0u;
            for (size_t i = 0; i + 3u < rgba.size(); i += 16u) {
                if (rgba[i] > 65u || rgba[i + 1] > 65u || rgba[i + 2] > 65u) ++lit;
            }
            REQUIRE(lit > 500u);
            REQUIRE(host.engine().stats().select_overflow == 0u);
        };

        // --- Demo 1: Grid3D Smooth Array + Radial Array + Path Array + Paste Unique/Instance ---
        app.new_blank_document();
        {
            auto& d = app.document_mut();
            d.has_palette = true;
            d.palette.fill({160u, 170u, 185u});
            d.palette[0] = {75u, 130u, 210u};
            d.palette[1] = {235u, 125u, 45u};
            d.palette[2] = {60u, 200u, 175u};
            d.palette[3] = {225u, 195u, 75u};

            // Object 0: Grid3D Smooth Array (kept selected for Inspector display)
            const uint32_t obj_grid = d.objects[0].id;
            d.objects[0].name = "GridArray_Smooth";
            d.objects[0].transform.t = {-22.0f, -12.0f, 4.0f};
            d.objects[0].has_t = true;
            d.objects[0].has_array = true;
            d.objects[0].array.enabled = true;
            d.objects[0].array.mode = sdf_studio::doc::ArrayMode::Grid3D;
            d.objects[0].array.count = {4u, 2u, 2u};
            d.objects[0].array.spacing_mm = {5.5f, 5.5f, 5.5f};
            d.objects[0].array.centered = true;
            d.objects[0].array.blend_op = sdf_studio::doc::ArrayBlendOp::SmoothUnion;
            d.objects[0].array.blend_k_mm = 1.4f;
            auto* g_grid = sdf_studio::doc::find_group_by_cid(d, d.objects[0].cid);
            g_grid->ops[0].type = "cube";
            g_grid->ops[0].transform.s = {2.2f, 2.2f, 2.2f};
            g_grid->ops[0].round_pct = 0.28f;
            g_grid->ops[0].has_round_pct = true;
            g_grid->ops[0].has_rgb = true;
            g_grid->ops[0].rgb = {80u, 145u, 225u};

            // Object 1: Radial Array (8 blades, 360 deg without 0/360 overlap)
            uint32_t rad_op = 0u;
            const uint32_t obj_rad = sdf_studio::doc::add_object_with_primitive(d, "RadialArray_Rotor", "rhombus", &rad_op);
            auto* o_rad = sdf_studio::doc::find_object(d, obj_rad);
            o_rad->transform.t = {18.0f, -12.0f, 8.0f};
            o_rad->has_t = true;
            o_rad->has_array = true;
            o_rad->array.enabled = true;
            o_rad->array.mode = sdf_studio::doc::ArrayMode::Radial;
            o_rad->array.radial_count = 8u;
            o_rad->array.radial_arc_deg = 360.0f;
            o_rad->array.radial_axis = 2u;
            o_rad->array.radial_radius_mm = 10.0f;
            o_rad->array.radial_align_tangent = true;
            auto* op_rad_p = sdf_studio::doc::find_op_recursive(sdf_studio::doc::find_group_by_cid(d, o_rad->cid)->ops, rad_op);
            op_rad_p->transform.s = {3.2f, 1.8f, 4.5f};
            op_rad_p->rhombus_y_mid = 0.35f;
            op_rad_p->round_pct = 0.25f;
            op_rad_p->has_round_pct = true;
            op_rad_p->has_rgb = true;
            op_rad_p->rgb = {235u, 125u, 45u};

            // Object 2: Path Trajectory curve
            uint32_t path_op = 0u;
            const uint32_t obj_path = sdf_studio::doc::add_object_with_primitive(d, "TrajectoryGuide", "tube", &path_op);
            auto* o_path = sdf_studio::doc::find_object(d, obj_path);
            o_path->transform.t = {0.0f, 16.0f, 6.0f};
            o_path->has_t = true;
            auto* op_path_p = sdf_studio::doc::find_op_recursive(sdf_studio::doc::find_group_by_cid(d, o_path->cid)->ops, path_op);
            op_path_p->curve_is_3d = true;
            op_path_p->curve_mode = sdf_studio::doc::CurveInterpMode::CatmullRom;
            op_path_p->curve_points = {
                {{-26.0f, -6.0f, 0.0f}, 1.4f, false, {}, {}, true},
                {{-12.0f,  8.0f, 8.0f}, 1.4f, false, {}, {}, true},
                {{  0.0f, -4.0f, 12.0f}, 1.4f, false, {}, {}, true},
                {{ 14.0f,  8.0f, 6.0f}, 1.4f, false, {}, {}, true},
                {{ 26.0f, -2.0f, 0.0f}, 1.4f, false, {}, {}, true},
            };
            op_path_p->has_rgb = true;
            op_path_p->rgb = {60u, 200u, 175u};

            // Object 3: Path Array (9 collars aligned along TrajectoryGuide via Parallel Transport)
            uint32_t clamp_op = 0u;
            const uint32_t obj_pa = sdf_studio::doc::add_object_with_primitive(d, "PathArray_Clamps", "hex_prism", &clamp_op);
            auto* o_pa = sdf_studio::doc::find_object(d, obj_pa);
            o_pa->transform.t = {0.0f, 16.0f, 6.0f};
            o_pa->has_t = true;
            o_pa->has_array = true;
            o_pa->array.enabled = true;
            o_pa->array.mode = sdf_studio::doc::ArrayMode::Path;
            o_pa->array.path_object_id = obj_path;
            o_pa->array.path_op_id = path_op;
            o_pa->array.path_count = 9u;
            o_pa->array.path_align_tangent = true;
            auto* op_cl = sdf_studio::doc::find_op_recursive(sdf_studio::doc::find_group_by_cid(d, o_pa->cid)->ops, clamp_op);
            op_cl->transform.s = {3.2f, 3.2f, 1.5f};
            op_cl->has_rgb = true;
            op_cl->rgb = {225u, 195u, 75u};

            // Paste Unique + Paste Instance copies via StudioClipboard
            app.select_object(obj_rad, 0u);
            REQUIRE(app.copy_selected());
            REQUIRE(app.paste_clipboard(false, false));
            REQUIRE(sdf_studio::apply_selection_world_translation(app.document_mut(), app.selection(), {20.0f, 0.0f, 0.0f}));
            app.select_object(obj_grid, 0u);
            REQUIRE(app.copy_selected());
            REQUIRE(app.paste_clipboard(true, false));
            REQUIRE(sdf_studio::apply_selection_world_translation(app.document_mut(), app.selection(), {0.0f, 14.0f, 0.0f}));

            app.select_object(obj_grid, 0u);
            REQUIRE(app.sync_document_to_engine("Demo Array Scene", false, true));
            for (int f = 0; f < 6; ++f) REQUIRE(app.tick_frame(f == 0, f == 0));
            verify_nonempty_frame();
            REQUIRE(app.save_document_file(work_tmp_dir() / "demo_array.sdfdoc", true));
        }

        // --- Demo 2: 8-pt 3D Corrugated Bellows + Fittings, PipePath Elbow, Tapered Ellipse Hose & Kite Rhombus ---
        app.new_blank_document();
        {
            auto& d = app.document_mut();
            d.has_palette = true;
            d.palette.fill({180u, 190u, 200u});
            d.palette[0] = {230u, 110u, 35u};
            d.palette[1] = {150u, 175u, 195u};
            d.palette[2] = {225u, 185u, 55u}; // HexNut brass
            d.palette[3] = {215u, 220u, 230u}; // Flange chrome
            d.materials.resize(4);
            d.materials[2].metal = 0.85f;
            d.materials[2].rough = 0.25f;

            const uint32_t obj_id = d.objects[0].id;
            d.objects[0].name = "MechaHosesAndRhombus";
            auto* grp = sdf_studio::doc::find_group_by_cid(d, d.objects[0].cid);
            REQUIRE(grp != nullptr);

            // op[0]: 8-point 3D Corrugated Bellows with HexNut + Flange fittings (middle band, Z = 0..+8)
            auto& op0 = grp->ops[0];
            op0.type = "tube";
            op0.name = "Bellows3D_Main";
            op0.curve_is_3d = true;
            op0.curve_mode = sdf_studio::doc::CurveInterpMode::CatmullRom;
            op0.curve_points = {
                {{-28.0f,  0.0f,  0.0f}, 2.3f, false, {}, {}, true},
                {{-20.0f, -5.0f,  6.0f}, 2.3f, false, {}, {}, true},
                {{-11.0f,  4.0f,  2.0f}, 2.4f, false, {}, {}, true},
                {{ -3.0f, -4.0f,  8.0f}, 2.5f, false, {}, {}, true},
                {{  6.0f,  5.0f,  3.0f}, 2.4f, false, {}, {}, true},
                {{ 15.0f, -4.0f,  7.0f}, 2.3f, false, {}, {}, true},
                {{ 22.0f,  3.0f,  2.0f}, 2.2f, false, {}, {}, true},
                {{ 28.0f,  0.0f, -1.0f}, 2.2f, false, {}, {}, true},
            };
            op0.tube_corrugation.enabled = true;
            op0.tube_corrugation.style = sdf_studio::doc::TubeRibStyle::BellowsTrap;
            op0.tube_corrugation.period_mm = 3.2f;
            op0.tube_corrugation.amp_mm = 0.90f;
            op0.tube_corrugation.crest_duty = 0.45f;
            op0.tube_corrugation.smooth_joints = true;
            op0.tube_fittings = {
                {sdf_studio::doc::TubeFittingKind::HexNut, 0.12f, 4.5f, 2.2f, 0.5f, 2},
                {sdf_studio::doc::TubeFittingKind::Flange, 0.50f, 4.0f, 3.0f, 0.5f, 3},
                {sdf_studio::doc::TubeFittingKind::HexNut, 0.88f, 4.5f, 2.2f, 0.5f, 2},
            };
            op0.has_rgb = true;
            op0.rgb = {230u, 110u, 35u};

            // op[1]: PipePath (G1 TubeArc bent elbows + Collar fittings) — top tier Z = +14..+26
            const uint32_t id_pipe = sdf_studio::doc::add_op_to_group(d, *grp, "pipe", "");
            auto* op1 = sdf_studio::doc::find_op_recursive(grp->ops, id_pipe);
            op1->name = "PipeElbow_90";
            op1->curve_is_3d = true;
            op1->curve_mode = sdf_studio::doc::CurveInterpMode::PipePath;
            op1->pipe_fillet_mm = 6.5f;
            op1->tube_cap_start = 1u;
            op1->tube_cap_end = 1u;
            op1->curve_points = {
                {{-24.0f, -4.0f, 15.0f}, 2.1f, false, {}, {}, true},
                {{-24.0f, -4.0f, 26.0f}, 2.1f, false, {}, {}, true},
                {{  0.0f, -4.0f, 26.0f}, 2.1f, false, {}, {}, true},
                {{  0.0f,  6.0f, 26.0f}, 2.1f, false, {}, {}, true},
                {{ 24.0f,  6.0f, 16.0f}, 2.1f, false, {}, {}, true},
            };
            op1->tube_fittings = {
                {sdf_studio::doc::TubeFittingKind::Collar, 0.04f, 3.6f, 1.4f, 0.4f, 2},
                {sdf_studio::doc::TubeFittingKind::Collar, 0.96f, 3.6f, 1.4f, 0.4f, 2},
            };
            op1->has_rgb = true;
            op1->rgb = {145u, 175u, 200u};

            // op[2]: Tapered Elliptic Hose with mid-bulge — bottom-left tier Z = -18..-10
            const uint32_t id_taper = sdf_studio::doc::add_op_to_group(d, *grp, "tube", "");
            auto* op2 = sdf_studio::doc::find_op_recursive(grp->ops, id_taper);
            op2->name = "TaperedEllipticHose";
            op2->curve_is_3d = true;
            op2->curve_mode = sdf_studio::doc::CurveInterpMode::CatmullRom;
            op2->tube_section = sdf_studio::doc::TubeSectionKind::Ellipse;
            op2->tube_section_aspect = 1.45f;
            op2->tube_size_mode = sdf_studio::doc::TubeSizeMode::LinearTaper;
            op2->tube_profile.taper_start = 1.55f;
            op2->tube_profile.taper_end = 0.50f;
            op2->tube_profile.bulge_amp_mm = 1.65f;
            op2->tube_profile.bulge_pos_u = 0.50f;
            op2->tube_profile.bulge_width_u = 0.24f;
            op2->curve_points = {
                {{-28.0f,  0.0f, -15.0f}, 1.9f, false, {}, {}, true},
                {{-17.0f, -5.0f, -11.0f}, 1.9f, false, {}, {}, true},
                {{ -6.0f,  3.0f, -16.0f}, 1.9f, false, {}, {}, true},
                {{  6.0f, -4.0f, -12.0f}, 1.9f, false, {}, {}, true},
            };
            op2->has_rgb = true;
            op2->rgb = {45u, 185u, 200u};

            // op[3]: Rhombus / Kite (jt) armor plate standing upright facing camera (+90 deg around X)
            const uint32_t id_rhmb = sdf_studio::doc::add_op_to_group(d, *grp, "rhombus", "");
            auto* op3 = sdf_studio::doc::find_op_recursive(grp->ops, id_rhmb);
            op3->name = "KiteRhombusArmor";
            op3->transform.t = {20.0f, 0.0f, -14.0f};
            op3->transform.r = {1.0f, 0.0f, 0.0f,
                                0.0f, 0.0f, 1.0f,
                                0.0f, -1.0f, 0.0f};
            op3->transform.s = {11.0f, 11.0f, 3.2f};
            op3->rhombus_y_mid = 0.48f;
            op3->round_pct = 0.22f;
            op3->has_round_pct = true;
            op3->has_hole_pct = true;
            op3->hole_pct = 0.34f;
            op3->has_rgb = true;
            op3->rgb = {215u, 175u, 65u};

            app.select_object(obj_id, op0.id);
            app.set_shape_mode(true);
            REQUIRE(app.sync_document_to_engine("Demo Tubes Scene", false, true));
            for (int f = 0; f < 6; ++f) REQUIRE(app.tick_frame(f == 0, f == 0));
            verify_nonempty_frame();
            REQUIRE(app.save_document_file(work_tmp_dir() / "demo_tubes.sdfdoc", true));
        }

        std::string verr;
        REQUIRE(sdf_studio::doc::validate_scene_document(app.document(), &verr));
        host.wait_gpu_idle();
        return 0;
    });
    REQUIRE(rc == 0);
}

TEST_CASE("P-033.3 Procedural 1024x1024 icon atlas, slot #7 SRV, +Tri/+Poly/+BPoly UI & 960x640 layout",
          "[sdf_studio][workflow][icons][p033]") {
    const sdf_studio::IconAtlasData atlas = sdf_studio::generate_studio_icon_atlas();
    REQUIRE(atlas.width == 1024u);
    REQUIRE(atlas.height == 1024u);
    REQUIRE(atlas.mips[0].size() == 1024u * 1024u * 4u);
    REQUIRE(atlas.mips[1].size() == 512u * 512u * 4u);
    REQUIRE(atlas.mips[2].size() == 256u * 256u * 4u);
    REQUIRE(atlas.mips[3].size() == 128u * 128u * 4u);

    auto count_cell_alpha = [&](sdf_studio::StudioIconId id) {
        const uint32_t idx = static_cast<uint32_t>(id);
        const uint32_t gx = (idx % sdf_studio::kIconGridCols) * sdf_studio::kIconCellSize;
        const uint32_t gy = (idx / sdf_studio::kIconGridCols) * sdf_studio::kIconCellSize;
        uint32_t non_zero = 0u;
        for (uint32_t ly = 0; ly < sdf_studio::kIconCellSize; ++ly) {
            for (uint32_t lx = 0; lx < sdf_studio::kIconCellSize; ++lx) {
                const size_t i = (size_t(gy + ly) * atlas.width + (gx + lx)) * 4u;
                if (atlas.mips[0][i + 3] > 32u) ++non_zero;
            }
        }
        return non_zero;
    };
    const std::array<sdf_studio::StudioIconId, 10> sample_icons{{
        sdf_studio::StudioIconId::NewDoc,
        sdf_studio::StudioIconId::PrimBox,
        sdf_studio::StudioIconId::PrimTriangle,
        sdf_studio::StudioIconId::PrimPolygon,
        sdf_studio::StudioIconId::CsgUnion,
        sdf_studio::StudioIconId::ShellHollow,
        sdf_studio::StudioIconId::HoleBore,
        sdf_studio::StudioIconId::EyeOpen,
        sdf_studio::StudioIconId::CamPersp,
        sdf_studio::StudioIconId::ProfileRevolve,
    }};
    for (const auto id : sample_icons) {
        REQUIRE(count_cell_alpha(id) > 150u);
        const auto uv = sdf_studio::icon_uv_rect(id);
        REQUIRE(uv.u0 >= 0.0f);
        REQUIRE(uv.v0 >= 0.0f);
        REQUIRE(uv.u1 > uv.u0);
        REQUIRE(uv.v1 > uv.v0);
        REQUIRE(uv.u1 <= 1.0f);
        REQUIRE(uv.v1 <= 1.0f);
    }

    const int rc = run_guarded_bench([&](BenchGpuBudget& /*budget*/) -> int {
        sdf_studio::StudioHostOptions opts{};
        opts.width = 1280;
        opts.height = 720;
        opts.visible = false;
        opts.vsync = false;
        sdf_studio::StudioHost host(opts);
        sdf_studio::StudioApp app(host);

        REQUIRE(host.icon_atlas_texture_id() != 0);

        auto doc = sdf_studio::doc::make_blank_studio_document();
        doc.objects.clear();
        doc.groups.clear();
        const uint32_t oid = sdf_studio::doc::add_object_with_primitive(doc, "P33TestObj", "polygon");
        auto* obj = sdf_studio::doc::find_object(doc, oid);
        REQUIRE(obj != nullptr);
        auto* grp = sdf_studio::doc::find_group_by_cid(doc, obj->cid);
        REQUIRE(grp != nullptr);

        const uint32_t tri_id = sdf_studio::doc::add_op_to_group(doc, *grp, "triangle", "");
        const uint32_t bp_id = sdf_studio::doc::add_op_to_group(doc, *grp, "bpoly", "");
        REQUIRE(tri_id != 0u);
        REQUIRE(bp_id != 0u);

        grp->ops[0].has_star_pct = true;
        grp->ops[0].star_pct = 0.35f;
        grp->ops[0].has_shell_pct = true;
        grp->ops[0].shell_pct = 0.2f;
        grp->ops[0].has_cone_pct = true;
        grp->ops[0].cone_pct = 0.4f;
        grp->ops[0].has_lm = true;
        grp->ops[0].lm_mask = 4u;

        const auto tmp_doc = work_tmp_dir() / "p033_icons_test.sdfdoc";
        std::filesystem::create_directories(tmp_doc.parent_path());
        std::string serr;
        REQUIRE(sdf_studio::doc::save_document_file(doc, tmp_doc, true, &serr));
        REQUIRE(app.load_document_file(tmp_doc, &serr));
        REQUIRE(!app.document().objects.empty());
        const uint32_t loaded_oid = app.document().objects[0].id;
        const uint32_t loaded_op = app.document().groups[0].ops[0].id;

        app.select_object(loaded_oid, loaded_op);
        app.set_shape_mode(true);
        REQUIRE(app.sync_document_to_engine("P033 Shapes", true, true));

        std::vector<uint8_t> cap;
        uint32_t cw = 0, ch = 0;
        for (int f = 0; f < 4; ++f) {
            REQUIRE(app.tick_frame(f == 0, f == 0, f == 3 ? [&](const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h) {
                cap = rgba; cw = w; ch = h;
            } : std::function<void(const std::vector<uint8_t>&, uint32_t, uint32_t)>{}));
        }
        REQUIRE(cw == 1280u);
        REQUIRE(ch == 720u);
        REQUIRE(!cap.empty());

        // Check narrow 960x640 layout (left=180, right=200) renders cleanly without D3D12 errors
        host.handle_window_resize(960u, 640u);
        app.set_panel_widths(180.0f, 200.0f);
        for (int f = 0; f < 3; ++f) {
            REQUIRE(app.tick_frame(f == 0, f == 0));
        }
        REQUIRE(host.debug_error_and_warning_count() == 0ull);
        host.wait_gpu_idle();
        return 0;
    });
    REQUIRE(rc == 0);
}

namespace {
void save_studio_rgba_png(const std::filesystem::path& path, uint32_t w, uint32_t h, const std::vector<uint8_t>& rgba) {
    if (rgba.size() != size_t(w) * h * 4u) return;
    std::filesystem::create_directories(path.parent_path());
    auto write_be32 = [](std::vector<uint8_t>& out, uint32_t v) {
        out.push_back(uint8_t((v >> 24) & 0xffu));
        out.push_back(uint8_t((v >> 16) & 0xffu));
        out.push_back(uint8_t((v >> 8) & 0xffu));
        out.push_back(uint8_t(v & 0xffu));
    };
    auto crc32 = [](const uint8_t* p, size_t n) -> uint32_t {
        uint32_t c = 0xffffffffu;
        for (size_t i = 0; i < n; ++i) {
            c ^= p[i];
            for (int k = 0; k < 8; ++k) c = (c & 1u) ? (0xedb88320u ^ (c >> 1)) : (c >> 1);
        }
        return c ^ 0xffffffffu;
    };
    auto push_chunk = [&](std::vector<uint8_t>& dst, const char t[4], const std::vector<uint8_t>& pay) {
        write_be32(dst, static_cast<uint32_t>(pay.size()));
        const size_t s0 = dst.size();
        dst.insert(dst.end(), t, t + 4);
        dst.insert(dst.end(), pay.begin(), pay.end());
        write_be32(dst, crc32(dst.data() + s0, dst.size() - s0));
    };
    std::vector<uint8_t> raw;
    raw.reserve((size_t(w) * 4u + 1u) * h);
    for (uint32_t y = 0; y < h; ++y) {
        raw.push_back(0u);
        const uint8_t* r = rgba.data() + size_t(y) * w * 4u;
        raw.insert(raw.end(), r, r + size_t(w) * 4u);
    }
    std::vector<uint8_t> z = {0x78u, 0x01u};
    uint32_t s1 = 1u, s2 = 0u;
    for (uint8_t b : raw) { s1 = (s1 + b) % 65521u; s2 = (s2 + s1) % 65521u; }
    for (size_t off = 0; off < raw.size(); off += 65535u) {
        const size_t n = std::min<size_t>(65535u, raw.size() - off);
        z.push_back((off + n >= raw.size()) ? 0x01u : 0x00u);
        z.push_back(uint8_t(n & 0xffu)); z.push_back(uint8_t((n >> 8) & 0xffu));
        const uint16_t nlen = static_cast<uint16_t>(~uint16_t(n));
        z.push_back(uint8_t(nlen & 0xffu)); z.push_back(uint8_t((nlen >> 8) & 0xffu));
        z.insert(z.end(), raw.begin() + static_cast<ptrdiff_t>(off), raw.begin() + static_cast<ptrdiff_t>(off + n));
    }
    write_be32(z, (s2 << 16) | s1);
    std::vector<uint8_t> png = {137u, 80u, 78u, 71u, 13u, 10u, 26u, 10u};
    std::vector<uint8_t> ihdr;
    write_be32(ihdr, w); write_be32(ihdr, h);
    ihdr.push_back(8u); ihdr.push_back(6u); ihdr.push_back(0u); ihdr.push_back(0u); ihdr.push_back(0u);
    push_chunk(png, "IHDR", ihdr);
    push_chunk(png, "IDAT", z);
    push_chunk(png, "IEND", {});
    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
}
} // namespace

TEST_CASE("P034 Wave 1 Shaders Replace Tubes and Shapes UI Showcase",
          "[sdf_studio][workflow][p034][demo]") {
    const int rc = run_guarded_bench([](BenchGpuBudget& /*budget*/) -> int {
        sdf_studio::StudioHostOptions opts{};
        opts.width = 1600;
        opts.height = 900;
        opts.visible = false;
        opts.vsync = false;

        sdf_studio::StudioHost host(opts);
        sdf_studio::StudioApp app(host);
        app.set_debug_view(sdf_engine::DebugView::Shaded);
        app.set_ssao_enabled(true);
        app.set_hq_shadows_enabled(true);
        app.new_blank_document();

        auto& d = app.document_mut();
        d.objects.clear();
        d.groups.clear();
        d.materials.clear();
        d.materials.resize(8);

        // Slot 0: Carbon Checker base
        d.materials[0].name = "Carbon";
        d.materials[0].shader_type = 0u;
        d.materials[0].proc_mode = 2u; // Checker
        d.materials[0].flags = sdf_engine::SDF_MFLAG_TRIPLANAR | sdf_engine::SDF_MFLAG_BUMP | sdf_engine::SDF_MFLAG_DUAL_COLOR | sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
        d.materials[0].rough = 0.24f; d.materials[0].metal = 0.25f;
        d.materials[0].proc_scale = 0.35f; d.materials[0].proc_strength = 0.85f; d.materials[0].bump_strength = 0.24f;
        d.materials[0].albedo_rgb = {0.16f, 0.17f, 0.20f}; d.materials[0].albedo_override = 1.0f;
        d.materials[0].secondary_rgb = {0.06f, 0.07f, 0.09f};

        // Slot 1: CarPaint (Clearcoat red metallic)
        d.materials[1].name = "CarPaint";
        d.materials[1].shader_type = 1u;
        d.materials[1].rough = 0.22f; d.materials[1].metal = 0.35f;
        d.materials[1].coat_weight = 0.95f; d.materials[1].coat_rough = 0.04f;

        // Slot 2: Chrome (rough=0.02, metal=1.0)
        d.materials[2].name = "Chrome";
        d.materials[2].shader_type = 0u;
        d.materials[2].flags = sdf_engine::SDF_MFLAG_TRIPLANAR | sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
        d.materials[2].rough = 0.02f; d.materials[2].metal = 1.0f;
        d.materials[2].albedo_rgb = {0.93f, 0.95f, 0.98f}; d.materials[2].albedo_override = 1.0f;

        // Slot 3: Glass
        d.materials[3].name = "Glass";
        d.materials[3].shader_type = 2u;
        d.materials[3].rough = 0.03f; d.materials[3].ior = 1.52f; d.materials[3].coat_rough = 0.05f;
        d.materials[3].tint_rgb = {0.72f, 0.94f, 0.99f};

        // Slot 4: Wax/SSS Jade
        d.materials[4].name = "Wax/SSS";
        d.materials[4].shader_type = 3u;
        d.materials[4].rough = 0.38f; d.materials[4].sss_radius = 4.8f;
        d.materials[4].tint_rgb = {0.98f, 0.52f, 0.42f};

        // Slot 5: WearMtl
        d.materials[5].name = "WearMtl";
        d.materials[5].shader_type = 0u; d.materials[5].proc_mode = 1u;
        d.materials[5].flags = sdf_engine::SDF_MFLAG_TRIPLANAR | sdf_engine::SDF_MFLAG_EDGE_WEAR | sdf_engine::SDF_MFLAG_CAVITY | sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
        d.materials[5].rough = 0.32f; d.materials[5].metal = 0.78f; d.materials[5].edge_wear = 0.80f; d.materials[5].cavity_strength = 0.65f;
        d.materials[5].albedo_rgb = {0.25f, 0.35f, 0.28f}; d.materials[5].albedo_override = 0.90f;

        // Slot 6: Neon Cyan (for Rep inlay)
        d.materials[6].name = "Neon";
        d.materials[6].shader_type = 5u;
        d.materials[6].rough = 0.14f; d.materials[6].emit = 2.6f;

        // Slot 7: Brushed Gold
        d.materials[7].name = "Gold";
        d.materials[7].shader_type = 4u; d.materials[7].proc_mode = 3u;
        d.materials[7].flags = sdf_engine::SDF_MFLAG_TRIPLANAR | sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
        d.materials[7].rough = 0.14f; d.materials[7].metal = 1.0f; d.materials[7].coat_weight = 0.75f;
        d.materials[7].albedo_rgb = {0.96f, 0.76f, 0.32f}; d.materials[7].albedo_override = 1.0f;

        // 1. Mech Chassis Plinth (Carbon + Neon Rep inlay stripe)
        uint32_t base_op = 0u;
        const uint32_t obj_base = sdf_studio::doc::add_object_with_primitive(d, "Chassis_Replace", "cube", &base_op);
        auto* ob = sdf_studio::doc::find_object(d, obj_base);
        ob->mid = 0u;
        ob->transform.t = {0.0f, 0.0f, -6.0f}; ob->has_t = true;
        auto* gb = sdf_studio::doc::find_group_by_cid(d, ob->cid);
        gb->ops[0].transform.s = {34.0f, 22.0f, 3.0f};
        gb->ops[0].round_pct = 0.18f; gb->ops[0].has_round_pct = true;
        gb->ops[0].has_rgb = true; gb->ops[0].rgb = {45u, 48u, 54u};
        const uint32_t rep_id = sdf_studio::doc::add_op_to_group(d, *gb, "cube", "rep");
        auto* rop = sdf_studio::doc::find_op_recursive(gb->ops, rep_id);
        rop->transform.s = {36.0f, 4.0f, 3.4f};
        rop->transform.t = {0.0f, -11.0f, 0.0f};
        rop->has_rgb = true; rop->rgb = {45u, 225u, 255u};
        rop->extra_fields.push_back({"mtl", "6", false});

        // 2. Shader spheres showcase row (CarPaint, Chrome, Glass, SSS, WearMtl)
        auto add_sample = [&](const char* name, uint32_t mid, std::array<float, 3> pos, std::array<uint8_t, 3> col, const char* prim) -> uint32_t {
            uint32_t oid_op = 0u;
            const uint32_t oid = sdf_studio::doc::add_object_with_primitive(d, name, prim, &oid_op);
            auto* o = sdf_studio::doc::find_object(d, oid);
            o->mid = mid;
            o->transform.t = pos; o->has_t = true;
            auto* g = sdf_studio::doc::find_group_by_cid(d, o->cid);
            g->ops[0].transform.s = {5.5f, 5.5f, 5.5f};
            g->ops[0].has_rgb = true; g->ops[0].rgb = col;
            if (std::string_view(prim) == "cube") {
                g->ops[0].has_round_pct = true; g->ops[0].round_pct = 0.28f;
            }
            return oid;
        };
        add_sample("ClearcoatRed", 1u, {-22.0f, -6.0f, 6.0f}, {225u, 36u, 36u}, "sphere");
        const uint32_t obj_chrome = add_sample("ChromeBall",   2u, {-11.0f, -6.0f, 6.0f}, {235u, 240u, 245u}, "sphere");
        add_sample("GlassLens",    3u, {  0.0f, -6.0f, 6.0f}, {195u, 240u, 255u}, "sphere");
        add_sample("SSS_Jade",     4u, { 11.0f, -6.0f, 6.0f}, {135u, 230u, 175u}, "sphere");
        add_sample("WearBox",      5u, { 22.0f, -6.0f, 6.0f}, {90u, 115u, 95u}, "cube");

        // 3. Hydraulic Corrugated 3D Tube + Rhombus Pivot (selected in Shape mode with point 0!)
        uint32_t tube_op_id = 0u;
        const uint32_t obj_tube = sdf_studio::doc::add_object_with_primitive(d, "Hydraulic_Hose_3D", "tube", &tube_op_id);
        auto* ot = sdf_studio::doc::find_object(d, obj_tube);
        ot->mid = 7u; // Gold fittings/ribbed metal
        ot->transform.t = {0.0f, 10.0f, 6.0f}; ot->has_t = true;
        auto* gt = sdf_studio::doc::find_group_by_cid(d, ot->cid);
        auto& top = gt->ops[0];
        top.curve_points.clear();
        auto make_pt = [&](float x, float y, float z, float r) {
            auto& pt = top.curve_points.emplace_back();
            pt.pos = {x, y, z};
            pt.radius_mm = r;
        };
        make_pt(-22.0f, 0.0f, 0.0f, 2.2f);
        make_pt(-10.0f, 6.0f, 7.0f, 3.0f);
        make_pt(  0.0f,-4.0f,10.0f, 2.0f);
        make_pt( 11.0f, 5.0f, 6.0f, 3.2f);
        make_pt( 22.0f, 0.0f, 0.0f, 2.2f);
        top.tube_corrugation.enabled = true;
        top.tube_corrugation.period_mm = 2.4f;
        top.tube_corrugation.amp_mm = 0.55f;
        top.has_rgb = true; top.rgb = {240u, 195u, 75u};

        app.select_object(obj_tube, tube_op_id);
        app.set_shape_mode(true);
        app.selection_mut().curve_point_idx = 0;
        REQUIRE(app.sync_document_to_engine("P034 Wave 1 Showcase", true, true));

        // Frame slightly elevated 3/4 view so all shaders + Replace inlay + 3D tube are crisp
        app.camera().set_pose({0.0f, 0.0f, 2.0f}, 0.55f, 0.45f, 78.0f);
        for (int f = 0; f < 32; ++f) {
            REQUIRE(app.tick_frame(f == 0, f == 0));
        }
        std::vector<uint8_t> shot;
        uint32_t sw = 0, sh = 0;
        REQUIRE(app.tick_frame(false, false, [&](const std::vector<uint8_t>& buf, uint32_t w, uint32_t h) {
            shot = buf; sw = w; sh = h;
        }));
        REQUIRE(sw == 1600u);
        REQUIRE(sh == 900u);
        save_studio_rgba_png("engine/bench/results/p034-wave1/wave1_shaders_and_tubes_1600x900.png", sw, sh, shot);

        // Select ChromeBall (World mode) so Shader & Material Library presets panel is completely visible on right!
        app.set_shape_mode(false);
        app.select_object(obj_chrome, 0u);
        std::vector<uint8_t> shot2;
        for (int f = 0; f < 4; ++f) {
            REQUIRE(app.tick_frame(false, false, f == 3 ? [&](const std::vector<uint8_t>& buf, uint32_t w, uint32_t h) {
                shot2 = buf; sw = w; sh = h;
            } : std::function<void(const std::vector<uint8_t>&, uint32_t, uint32_t)>{}));
        }
        save_studio_rgba_png("engine/bench/results/p034-wave1/wave1_chrome_inspector_1600x900.png", sw, sh, shot2);

        // Verify zero-dirty sync_materials_only_to_engine (stats unchanged + subsequent sync_document_to_engine dirty == 0)
        const auto st_before = host.engine().stats();
        d.materials[2].rough = 0.05f;
        app.sync_materials_only_to_engine();
        REQUIRE(app.tick_frame(false, false));
        const auto st_mat = host.engine().stats();
        REQUIRE(st_mat.dirty_boxes == st_before.dirty_boxes);
        REQUIRE(st_mat.dirty_jobs == st_before.dirty_jobs);
        REQUIRE(st_mat.edit_to_ready_ms == st_before.edit_to_ready_ms);
        REQUIRE(app.sync_document_to_engine("", false, false));
        REQUIRE(host.engine().stats().dirty_boxes == 0u);
        REQUIRE(host.engine().stats().dirty_jobs == 0u);
        host.wait_gpu_idle();
        REQUIRE(host.debug_error_and_warning_count() == 0ull);
        return 0;
    });
    REQUIRE(rc == 0);
}

TEST_CASE("Studio workflow: Wave 2 Progressive Path Render, HDRI IBL, DOF, OIDN & 4 Render Tabs",
          "[sdf_studio][workflow][p034_wave2]") {
    const int rc = run_guarded_bench([](BenchGpuBudget& /*budget*/) -> int {
        sdf_studio::StudioHostOptions opts{};
        opts.width = 1600;
        opts.height = 900;
        opts.visible = false;
        opts.vsync = false;

        sdf_studio::StudioHost host(opts);
        sdf_studio::StudioApp app(host);
        app.set_panel_widths(260.0f, 340.0f);
        app.new_blank_document();
        auto& d = app.document_mut();
        d.objects.clear();
        d.groups.clear();
        d.materials.clear();
        d.materials.resize(7);

        // Slot 0: Checker Matte Backdrop & Floor
        d.materials[0].name = "CheckerStudio";
        d.materials[0].shader_type = 0u;
        d.materials[0].proc_mode = 2u; // Checker
        d.materials[0].flags = sdf_engine::SDF_MFLAG_TRIPLANAR | sdf_engine::SDF_MFLAG_DUAL_COLOR | sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
        d.materials[0].albedo_rgb = {0.88f, 0.20f, 0.18f};
        d.materials[0].secondary_rgb = {0.14f, 0.72f, 0.76f};
        d.materials[0].albedo_override = 1.0f;
        d.materials[0].proc_scale = 0.16f;
        d.materials[0].proc_strength = 0.85f;
        d.materials[0].rough = 0.42f;

        // Slot 1: Real Refractive Glass (IOR 1.52)
        d.materials[1].name = "Glass";
        d.materials[1].shader_type = 2u;
        d.materials[1].rough = 0.02f;
        d.materials[1].ior = 1.52f;
        d.materials[1].coat_rough = 0.01f;
        d.materials[1].tint_rgb = {0.88f, 0.96f, 1.0f};
        d.materials[1].flags = sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
        d.materials[1].albedo_rgb = {0.92f, 0.98f, 1.0f};
        d.materials[1].albedo_override = 1.0f;

        // Slot 2: Warm Gold Metallic
        d.materials[2].name = "Gold";
        d.materials[2].shader_type = 4u;
        d.materials[2].rough = 0.06f;
        d.materials[2].metal = 1.0f;
        d.materials[2].flags = sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
        d.materials[2].albedo_rgb = {0.98f, 0.78f, 0.34f};
        d.materials[2].albedo_override = 1.0f;

        // Slot 3: Subsurface Translucent Coral/Wax
        d.materials[3].name = "SSS_Wax";
        d.materials[3].shader_type = 3u;
        d.materials[3].rough = 0.26f;
        d.materials[3].sss_radius = 4.2f;
        d.materials[3].tint_rgb = {1.0f, 0.25f, 0.14f};
        d.materials[3].flags = sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
        d.materials[3].albedo_rgb = {0.96f, 0.62f, 0.52f};
        d.materials[3].albedo_override = 1.0f;

        // Slot 4: CarPaint Clearcoat Metallic Red
        d.materials[4].name = "CarPaint";
        d.materials[4].shader_type = 1u;
        d.materials[4].rough = 0.22f;
        d.materials[4].metal = 0.55f;
        d.materials[4].coat_weight = 1.0f;
        d.materials[4].coat_rough = 0.02f;
        d.materials[4].flags = sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
        d.materials[4].albedo_rgb = {0.82f, 0.08f, 0.14f};
        d.materials[4].albedo_override = 1.0f;

        // Slot 5: Emissive Neon Cyan
        d.materials[5].name = "Emissive";
        d.materials[5].shader_type = 5u;
        d.materials[5].emit = 3.2f;
        d.materials[5].flags = sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
        d.materials[5].albedo_rgb = {0.16f, 0.90f, 1.0f};
        d.materials[5].albedo_override = 1.0f;

        // Slot 6: Mirror Chrome
        d.materials[6].name = "Chrome";
        d.materials[6].shader_type = 4u;
        d.materials[6].rough = 0.02f;
        d.materials[6].metal = 1.0f;
        d.materials[6].flags = sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
        d.materials[6].albedo_rgb = {0.95f, 0.97f, 1.0f};
        d.materials[6].albedo_override = 1.0f;

        auto place = [&](const char* name, uint32_t mid, std::array<float, 3> t, std::array<float, 3> s, const char* prim) {
            uint32_t oid = sdf_studio::doc::add_object_with_primitive(d, name, prim, nullptr);
            auto* o = sdf_studio::doc::find_object(d, oid);
            o->mid = mid;
            o->transform.t = t; o->has_t = true;
            if (auto* g = sdf_studio::doc::find_group_by_cid(d, o->cid)) {
                g->ops[0].transform.s = s;
            }
            return oid;
        };

        // Checkered rear wall behind Glass lens to show Snell refraction clearly
        place("CheckerWall", 0u, {0.0f, 16.0f, 8.0f}, {32.0f, 2.0f, 14.0f}, "cube");
        const uint32_t obj_glass = place("GlassLens", 1u, {0.0f, 0.0f, 8.5f}, {7.5f, 7.5f, 7.5f}, "sphere");
        place("SSS_WaxBall",  3u, {-15.0f, 2.0f, 6.5f}, {6.0f, 6.0f, 6.0f}, "sphere");
        place("CarPaintBox",  4u, { 15.0f, 2.0f, 6.5f}, {5.2f, 5.2f, 5.2f}, "cube");
        place("GoldTorus",    2u, {-15.0f, -8.0f, 5.5f}, {3.8f, 3.8f, 3.8f}, "torus");
        place("ChromeBall",   6u, { 15.0f, -8.0f, 5.5f}, {4.2f, 4.2f, 4.2f}, "sphere");
        place("NeonRing",     5u, {  0.0f, 9.5f, 2.5f}, {9.0f, 1.5f, 1.5f}, "cube");

        app.select_object(obj_glass, 0u);
        REQUIRE(app.sync_document_to_engine("P034 Wave 2 Path Render", true, true));

        app.camera().set_pose({0.0f, 2.0f, 6.5f}, 0.18f, 0.28f, 52.0f);
        app.set_debug_view(sdf_engine::DebugView::PathRender);

        sdf_engine::RenderEnvDesc env = app.render_env();
        env.target_spp = 8u;
        env.max_bounces = 4u;
        env.use_oidn = 1u;
        env.enable_ground = 1u;
        env.auto_ground_z = 1u;
        env.ground_rough = 0.18f;
        env.bloom_intensity = 0.14f;
        env.exposure_ev = 0.15f;
        app.set_render_env(env);
        REQUIRE(app.load_ibl_preset(1)); // Venice Sunset HDRI

        // Run progressive samples (1..8) -> auto-OIDN runs at target_spp == 8
        for (int f = 0; f < 10; ++f) {
            REQUIRE(app.tick_frame(false, false));
        }
        REQUIRE(host.engine().path_sample_count() == 8u);
        if (host.engine().oidn_available()) {
            REQUIRE(host.engine().stats().oidn_applied);
        }

        // Verify Image tab render PNG export works cleanly
        const auto raw_render_png = std::filesystem::path("engine/bench/results/p034-wave2/wave2_viewport_raw_render.png");
        std::string rerr;
        REQUIRE(app.save_render_png(raw_render_png, &rerr));
        REQUIRE(std::filesystem::exists(raw_render_png));

        // Capture full Studio UI with Matter / Camera / Light tabs at 1600x900
        app.set_render_tab(1); // Light tab
        std::vector<uint8_t> ui_light;
        uint32_t cw = 0u, ch = 0u;
        REQUIRE(app.tick_frame(false, false, [&](const std::vector<uint8_t>& buf, uint32_t w, uint32_t h) {
            ui_light = buf; cw = w; ch = h;
        }));
        save_studio_rgba_png("engine/bench/results/p034-wave2/wave2_path_render_glass_oidn_1600x900.png", cw, ch, ui_light);

        // Also switch to Camera tab with shallow DOF on Glass sphere and check 4 SPP convergence
        env = app.render_env();
        env.aperture_mm = 0.85f;
        env.focus_dist_mm = 50.0f;
        env.target_spp = 4u;
        app.set_render_env(env);
        app.set_render_tab(2); // Camera tab
        for (int f = 0; f < 5; ++f) {
            REQUIRE(app.tick_frame(false, false));
        }
        std::vector<uint8_t> ui_cam;
        REQUIRE(app.tick_frame(false, false, [&](const std::vector<uint8_t>& buf, uint32_t w, uint32_t h) {
            ui_cam = buf; cw = w; ch = h;
        }));
        save_studio_rgba_png("engine/bench/results/p034-wave2/wave2_studio_tabs_camera_1600x900.png", cw, ch, ui_cam);

        host.wait_gpu_idle();
        REQUIRE(host.debug_error_and_warning_count() == 0ull);
        return 0;
    });
    REQUIRE(rc == 0);
}

TEST_CASE("Studio workflow: Wave 3 Contour2D (Chr, Svg, BPoly, Circle, jt_curved), Palette Drop, Align, Snap & Ref-D",
          "[sdf_studio][workflow][p034_wave3]") {
    const int rc = run_guarded_bench([](BenchGpuBudget& /*budget*/) -> int {
        // 1) Verify Row-5 procedural icons (83..88) are non-empty and properly mapped in atlas
        const auto atlas = sdf_studio::generate_studio_icon_atlas();
        REQUIRE(atlas.width == sdf_studio::kIconAtlasSize);
        REQUIRE(!atlas.mips[0].empty());
        const sdf_studio::StudioIconId row5_ids[6]{
            sdf_studio::StudioIconId::PrimChr,
            sdf_studio::StudioIconId::PrimSvg,
            sdf_studio::StudioIconId::PrimCircle,
            sdf_studio::StudioIconId::Ruler3D,
            sdf_studio::StudioIconId::WireframeMode,
            sdf_studio::StudioIconId::BrowserDocs,
        };
        for (const auto id : row5_ids) {
            const auto uv = sdf_studio::icon_uv_rect(id);
            REQUIRE(uv.u1 > uv.u0);
            REQUIRE(uv.v1 > uv.v0);
            const uint32_t x0 = static_cast<uint32_t>(std::floor(uv.u0 * float(atlas.width)));
            const uint32_t x1 = static_cast<uint32_t>(std::ceil(uv.u1 * float(atlas.width)));
            const uint32_t y0 = static_cast<uint32_t>(std::floor(uv.v0 * float(atlas.height)));
            const uint32_t y1 = static_cast<uint32_t>(std::ceil(uv.v1 * float(atlas.height)));
            uint32_t nonzero = 0u;
            for (uint32_t py = y0; py < std::min(y1, atlas.height); ++py) {
                for (uint32_t px = x0; px < std::min(x1, atlas.width); ++px) {
                    const uint8_t a = atlas.mips[0][(size_t(py) * atlas.width + px) * 4u + 3u];
                    if (a > 16u) ++nonzero;
                }
            }
            REQUIRE(nonzero > 40u);
        }

        sdf_studio::StudioHostOptions opts{};
        opts.width = 1600;
        opts.height = 900;
        opts.visible = false;
        opts.vsync = false;

        sdf_studio::StudioHost host(opts);
        sdf_studio::StudioApp app(host);
        app.set_panel_widths(260.0f, 340.0f);
        app.new_blank_document();
        auto& d = app.document_mut();
        d.objects.clear();
        d.groups.clear();
        d.materials.clear();
        d.materials.resize(6);

        // Slot 0: Dark Studio Graphite Checker
        d.materials[0].name = "GraphiteChecker";
        d.materials[0].shader_type = 0u;
        d.materials[0].proc_mode = 2u;
        d.materials[0].flags = sdf_engine::SDF_MFLAG_TRIPLANAR | sdf_engine::SDF_MFLAG_DUAL_COLOR | sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
        d.materials[0].albedo_rgb = {0.14f, 0.16f, 0.20f};
        d.materials[0].secondary_rgb = {0.22f, 0.25f, 0.30f};
        d.materials[0].albedo_override = 1.0f;
        d.materials[0].proc_scale = 0.18f;
        d.materials[0].proc_strength = 0.70f;
        d.materials[0].rough = 0.38f;

        // Slot 1: Brushed Gold Metal (Chr)
        d.materials[1].name = "GoldMetal";
        d.materials[1].shader_type = 4u;
        d.materials[1].metal = 1.0f;
        d.materials[1].rough = 0.14f;
        d.materials[1].flags = sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
        d.materials[1].albedo_rgb = {0.96f, 0.76f, 0.28f};
        d.materials[1].albedo_override = 1.0f;

        // Slot 2: Copper Badge (Svg)
        d.materials[2].name = "CopperMetal";
        d.materials[2].shader_type = 4u;
        d.materials[2].metal = 1.0f;
        d.materials[2].rough = 0.18f;
        d.materials[2].flags = sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
        d.materials[2].albedo_rgb = {0.90f, 0.45f, 0.24f};
        d.materials[2].albedo_override = 1.0f;

        // Slot 3: Emerald Lacquer (BPoly Fillet)
        d.materials[3].name = "EmeraldCarPaint";
        d.materials[3].shader_type = 1u;
        d.materials[3].metal = 0.25f;
        d.materials[3].rough = 0.16f;
        d.materials[3].coat_rough = 0.04f;
        d.materials[3].flags = sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
        d.materials[3].albedo_rgb = {0.12f, 0.72f, 0.46f};
        d.materials[3].albedo_override = 1.0f;

        // Slot 4: Cobalt Anodized (Circle Sector)
        d.materials[4].name = "CobaltBlue";
        d.materials[4].shader_type = 4u;
        d.materials[4].metal = 0.85f;
        d.materials[4].rough = 0.22f;
        d.materials[4].flags = sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
        d.materials[4].albedo_rgb = {0.22f, 0.56f, 0.96f};
        d.materials[4].albedo_override = 1.0f;

        // Slot 5: Translucent Ruby Glass (jt_curved)
        d.materials[5].name = "RubyGlass";
        d.materials[5].shader_type = 2u;
        d.materials[5].rough = 0.05f;
        d.materials[5].ior = 1.50f;
        d.materials[5].tint_rgb = {0.95f, 0.22f, 0.34f};
        d.materials[5].flags = sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
        d.materials[5].albedo_rgb = {0.98f, 0.28f, 0.38f};
        d.materials[5].albedo_override = 1.0f;

        auto set_extra = [](sdf_studio::doc::CsgOpNode& op, const char* key, const char* val) {
            for (auto& ef : op.extra_fields) {
                if (ef.key == key) {
                    ef.value = val;
                    ef.is_array_or_object = false;
                    return;
                }
            }
            op.extra_fields.push_back(sdf_studio::doc::ExtraField{key, val, false});
        };

        auto add_prim = [&](const char* name, uint32_t mid,
                            std::array<float, 3> obj_t,
                            std::array<float, 3> op_s,
                            const char* prim) -> std::pair<uint32_t, uint32_t> {
            uint32_t oid = sdf_studio::doc::add_object_with_primitive(d, name, prim, nullptr);
            auto* o = sdf_studio::doc::find_object(d, oid);
            o->mid = mid;
            o->transform.t = obj_t;
            o->has_t = true;
            uint32_t op_id = 0u;
            if (auto* g = sdf_studio::doc::find_group_by_cid(d, o->cid)) {
                g->ops[0].transform.s = op_s;
                op_id = g->ops[0].id;
            }
            return {oid, op_id};
        };

        // Base Floor Plinth (Z-up [0..4] so top surface sits at Z = +4)
        add_prim("FloorPlinth", 0u, {0.0f, 0.0f, 2.0f}, {28.0f, 18.0f, 2.0f}, "cube");

        // DirectWrite Text ("chr"): stand upright facing viewer (tilted slightly back for hero showcase)
        const auto [chr_oid, chr_opid] = add_prim("TitleChr", 1u, {-15.0f, 3.0f, 10.5f}, {9.0f, 6.0f, 1.8f}, "chr");
        {
            auto* o = sdf_studio::doc::find_object(d, chr_oid);
            o->has_r = true;
            // Rotate +90 deg around X so local XY extrude faces -Y (towards camera)
            o->transform.r = {1, 0, 0,  0, 0, 1,  0, -1, 0};
            auto* g = sdf_studio::doc::find_group_by_cid(d, o->cid);
            set_extra(g->ops[0], "chr", "SG");
            set_extra(g->ops[0], "font", "Segoe UI");
            set_extra(g->ops[0], "bold", "1");
            g->ops[0].bevel = 0.25f;
            g->ops[0].has_bevel = true;
        }

        // SVG pierced octagon badge ("svg") with central cutout hole
        const auto [svg_oid, svg_opid] = add_prim("BadgeSvg", 2u, {0.0f, 3.5f, 13.0f}, {7.5f, 7.5f, 1.8f}, "svg");
        {
            auto* o = sdf_studio::doc::find_object(d, svg_oid);
            o->has_r = true;
            o->transform.r = {1, 0, 0,  0, 0, 1,  0, -1, 0};
            auto* g = sdf_studio::doc::find_group_by_cid(d, o->cid);
            set_extra(g->ops[0], "svg",
                      "<svg viewBox='-12 -12 24 24'><path d='M -10 -4 L -4 -10 L 4 -10 L 10 -4 L 10 4 L 4 10 L -4 10 L -10 4 Z "
                      "M -4 -4 L 4 -4 L 4 4 L -4 4 Z'/></svg>");
        }

        // BPoly with per-vertex v_r filleting ("bpoly") facing -Y
        const auto [bpoly_oid, bpoly_opid] = add_prim("BracketBPoly", 3u, {15.0f, 3.0f, 10.5f}, {1.0f, 1.0f, 1.8f}, "bpoly");
        {
            auto* o = sdf_studio::doc::find_object(d, bpoly_oid);
            o->has_r = true;
            o->transform.r = {1, 0, 0,  0, 0, 1,  0, -1, 0};
            auto* g = sdf_studio::doc::find_group_by_cid(d, o->cid);
            set_extra(g->ops[0], "v_n", "5");
            set_extra(g->ops[0], "v", "-7 -5 7 -5 7 3 0 7 -7 3");
            set_extra(g->ops[0], "v_r", "2.0 0.6 2.5 1.8 1.2");
            g->ops[0].has_hole_pct = true;
            g->ops[0].hole_in_mm = true;
            g->ops[0].hole_v = 1.6f;
        }

        // Circle 270-degree sector ("circle") flat on left front plinth
        const auto [circ_oid, circ_opid] = add_prim("SectorCircle", 4u, {-10.5f, -7.5f, 6.0f}, {5.2f, 5.2f, 1.6f}, "circle");
        {
            auto* o = sdf_studio::doc::find_object(d, circ_oid);
            auto* g = sdf_studio::doc::find_group_by_cid(d, o->cid);
            set_extra(g->ops[0], "angle", "270");
            set_extra(g->ops[0], "start_deg", "25");
        }
        (void)circ_opid;

        // Curved Kite / Gothic Shield ("jt_curved") flat on right front plinth
        const auto [jt_oid, jt_opid] = add_prim("ShieldJtCurved", 5u, {10.5f, -7.5f, 6.0f}, {5.0f, 6.2f, 1.8f}, "jt");
        {
            auto* o = sdf_studio::doc::find_object(d, jt_oid);
            auto* g = sdf_studio::doc::find_group_by_cid(d, o->cid);
            g->ops[0].has_curved = true;
            g->ops[0].jt_curved = true;
            g->ops[0].rhombus_y_mid = 0.25f;
        }
        (void)jt_opid;

        // Helper prism to verify Align Cx, Snap Object onto FloorPlinth top (Y=4), and Ref-D 12mm
        const auto [snap_oid, snap_opid] = add_prim("SnapAlignBlock", 1u, {7.5f, -9.0f, 15.0f}, {3.0f, 2.0f, 1.2f}, "cube");
        (void)snap_opid;

        REQUIRE(app.sync_document_to_engine("P034 Wave 3 Initial", true, true));
        app.camera().set_pose({0.0f, 8.5f, 0.0f}, 0.14f, 0.44f, 64.0f);
        app.set_debug_view(sdf_engine::DebugView::Clay);
        app.set_ssao_enabled(true);
        app.set_hq_shadows_enabled(true);

        // Render initial frame so GPU output buffer has valid Surface/Depth for Pick & Palette Drop
        for (int f = 0; f < 3; ++f) {
            REQUIRE(app.tick_frame(false, false));
        }

        // 2) Verify Snap Object (onto FloorPlinth Y=4), Align Center X -> 0, and Ref-D uniform scale to 12.0mm
        app.select_object(snap_oid, 0u);
        REQUIRE(app.snap_object_to_floor_or_target());
        REQUIRE(app.align_selected(0, 0)); // Center X = 0
        app.set_uniform_scale_lock(true);
        app.set_lock_origin(true);
        REQUIRE(app.uniform_scale_lock());
        REQUIRE(app.lock_origin());
        REQUIRE(app.apply_ref_dimension(0, 12.0f));
        app.select_object(0u, 0u);
        {
            const auto* sn_obj = sdf_studio::doc::find_object(app.document(), snap_oid);
            REQUIRE(sn_obj != nullptr);
            // X center should be near 0.0 (object translation X ~ 0.0)
            REQUIRE(std::abs(sn_obj->transform.t[0]) < 0.05f);
            // Z floor min sat on top of FloorPlinth (Z_max = 4.0) -> object half_z*s = 1.5 * 2.0 = 3.0 -> center ~ 7.0
            REQUIRE(sn_obj->transform.t[2] > 5.0f);
            REQUIRE(sn_obj->transform.t[2] < 9.5f);
            // Scale ratio applied uniformly: original X width was 6.0 (2*3.0), scaled to 12.0 -> s.x == 2.0
            REQUIRE(std::abs(sn_obj->transform.s[0] - 2.0f) < 0.05f);
            REQUIRE(std::abs(sn_obj->transform.s[1] - 2.0f) < 0.05f);
            REQUIRE(std::abs(sn_obj->transform.s[2] - 2.0f) < 0.05f);
        }

        // 3) Verify Palette Surface Drag-and-Drop placement (scan bottom-center viewport ray onto FloorPlinth)
        const auto vp = app.last_viewport_rect();
        REQUIRE(vp.w > 100.0f);
        REQUIRE(vp.h > 100.0f);
        bool dropped = false;
        const size_t obj_count_before = app.document().objects.size();
        for (int dy = 40; dy <= 160 && !dropped; dy += 20) {
            const float mx = vp.x + vp.w * 0.36f;
            const float my = vp.y + vp.h * 0.72f + float(dy) - 80.0f;
            dropped = app.place_primitive_at_viewport_pos("sphere", "+", mx, my, false, false);
        }
        REQUIRE(dropped);
        REQUIRE(app.document().objects.size() == obj_count_before + 1u);
        {
            auto& drop_obj = app.document_mut().objects.back();
            drop_obj.mid = 4u;
            if (auto* g = sdf_studio::doc::find_group_by_cid(app.document_mut(), drop_obj.cid); g && !g->ops.empty()) {
                g->ops[0].transform.s = {2.2f, 2.2f, 2.2f};
            }
            REQUIRE(app.sync_document_to_engine("Resize Drop Stud", true, false));
        }

        // 4) Select BPoly in Shape Mode so Inspector shows Contour2D UI + Viewport shows BPoly vertex/fillet overlay
        app.select_object(bpoly_oid, bpoly_opid);
        app.selection_mut().shape_mode = true;
        app.set_selected_bpoly_vertex(2);

        std::filesystem::create_directories("engine/bench/results/p034-wave3");
        std::vector<uint8_t> ui_rgba;
        uint32_t cw = 0u, ch = 0u;
        for (int f = 0; f < 3; ++f) {
            REQUIRE(app.tick_frame(false, false, [&](const std::vector<uint8_t>& buf, uint32_t w, uint32_t h) {
                ui_rgba = buf; cw = w; ch = h;
            }));
        }
        save_studio_rgba_png("engine/bench/results/p034-wave3/wave3_contours_ui_1600x900.png", cw, ch, ui_rgba);

        // 5) Render HDR PathRender + OIDN 8 SPP showcase (clear selection for clean presentation beauty frame)
        app.select_object(0u, 0u);
        app.set_debug_view(sdf_engine::DebugView::PathRender);
        auto env = app.render_env();
        env.target_spp = 8u;
        env.max_bounces = 4u;
        env.use_oidn = 1u;
        env.enable_ground = 1u;
        env.auto_ground_z = 1u;
        env.ground_rough = 0.22f;
        env.bloom_intensity = 0.12f;
        app.set_render_env(env);
        REQUIRE(app.load_ibl_preset(1));
        for (int f = 0; f < 10; ++f) {
            REQUIRE(app.tick_frame(false, false));
        }
        REQUIRE(host.engine().path_sample_count() == 8u);
        std::vector<uint8_t> pr_rgba;
        REQUIRE(app.tick_frame(false, false, [&](const std::vector<uint8_t>& buf, uint32_t w, uint32_t h) {
            pr_rgba = buf; cw = w; ch = h;
        }));
        save_studio_rgba_png("engine/bench/results/p034-wave3/wave3_path_render_contours_1600x900.png", cw, ch, pr_rgba);

        (void)chr_opid;
        (void)svg_oid;
        (void)svg_opid;
        (void)circ_oid;
        (void)jt_oid;

        host.wait_gpu_idle();
        REQUIRE(host.debug_error_and_warning_count() == 0ull);
        return 0;
    });
    REQUIRE(rc == 0);
}

TEST_CASE("Studio workflow: Wave 4 View Cube, 3D Ruler, Wireframe/Mirror/Bounds HUD, 256+ SRVs & Project Browser",
          "[sdf_studio][workflow][p034_wave4]") {
    const int rc = run_guarded_bench([](BenchGpuBudget& /*budget*/) -> int {
        sdf_studio::StudioHostOptions opts{};
        opts.width = 1600;
        opts.height = 900;
        opts.visible = false;
        opts.vsync = false;

        sdf_studio::StudioHost host(opts);
        // 1) Verify expanded StudioHost SRV heap cap >= 256 descriptors
        REQUIRE(host.srv_heap_capacity() >= 256u);

        sdf_studio::StudioApp app(host);
        app.set_panel_widths(260.0f, 340.0f);
        app.new_blank_document();
        auto& d = app.document_mut();
        d.objects.clear();
        d.groups.clear();
        d.materials.clear();
        d.materials.resize(4);

        d.materials[0].name = "StudioPlate";
        d.materials[0].shader_type = 0u;
        d.materials[0].proc_mode = 2u;
        d.materials[0].flags = sdf_engine::SDF_MFLAG_TRIPLANAR | sdf_engine::SDF_MFLAG_DUAL_COLOR | sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
        d.materials[0].albedo_rgb = {0.16f, 0.19f, 0.24f};
        d.materials[0].secondary_rgb = {0.24f, 0.28f, 0.34f};
        d.materials[0].albedo_override = 1.0f;
        d.materials[0].proc_scale = 0.20f;
        d.materials[0].proc_strength = 0.55f;
        d.materials[0].rough = 0.42f;

        d.materials[1].name = "AnodizedTeal";
        d.materials[1].shader_type = 1u;
        d.materials[1].metal = 0.35f;
        d.materials[1].rough = 0.18f;
        d.materials[1].coat_rough = 0.04f;
        d.materials[1].flags = sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
        d.materials[1].albedo_rgb = {0.14f, 0.72f, 0.68f};
        d.materials[1].albedo_override = 1.0f;

        d.materials[2].name = "MechBrass";
        d.materials[2].shader_type = 4u;
        d.materials[2].metal = 1.0f;
        d.materials[2].rough = 0.16f;
        d.materials[2].flags = sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
        d.materials[2].albedo_rgb = {0.95f, 0.72f, 0.26f};
        d.materials[2].albedo_override = 1.0f;

        d.materials[3].name = "PrismGlass";
        d.materials[3].shader_type = 2u;
        d.materials[3].rough = 0.03f;
        d.materials[3].ior = 1.52f;
        d.materials[3].tint_rgb = {0.55f, 0.85f, 1.0f};
        d.materials[3].flags = sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
        d.materials[3].albedo_rgb = {0.75f, 0.92f, 1.0f};
        d.materials[3].albedo_override = 1.0f;

        // Plinth + Symmetric Mirror-X Mechanical Twin Pod + Glass Dome
        const uint32_t base_oid = sdf_studio::doc::add_object_with_primitive(d, "Worktable", "cube", nullptr);
        if (auto* o = sdf_studio::doc::find_object(d, base_oid)) {
            o->mid = 0u;
            o->transform.t = {0.0f, 0.0f, 1.5f}; o->has_t = true;
            if (auto* g = sdf_studio::doc::find_group_by_cid(d, o->cid)) {
                g->ops[0].transform.s = {26.0f, 18.0f, 1.5f};
            }
        }

        const uint32_t mir_oid = sdf_studio::doc::add_object_with_primitive(d, "MirrorTwinRotor", "cyl", nullptr);
        uint32_t mir_opid = 0u;
        if (auto* o = sdf_studio::doc::find_object(d, mir_oid)) {
            o->mid = 1u;
            o->transform.t = {0.0f, 0.0f, 8.0f}; o->has_t = true;
            if (auto* g = sdf_studio::doc::find_group_by_cid(d, o->cid)) {
                g->ops[0].transform.t = {10.0f, 0.0f, 0.0f};
                g->ops[0].transform.s = {5.5f, 5.5f, 5.0f};
                g->ops[0].bevel = 0.55f; g->ops[0].has_bevel = true;
                g->ops[0].m_flag = 1; // Mirror X across object origin X=0!
                g->ops[0].has_m_flag = true;
                mir_opid = g->ops[0].id;
            }
        }

        const uint32_t arch_oid = sdf_studio::doc::add_object_with_primitive(d, "BrassCore", "torus", nullptr);
        if (auto* o = sdf_studio::doc::find_object(d, arch_oid)) {
            o->mid = 2u;
            o->transform.t = {0.0f, 0.0f, 9.5f}; o->has_t = true;
            o->transform.r = {1, 0, 0,  0, 0, 1,  0, -1, 0}; o->has_r = true;
            if (auto* g = sdf_studio::doc::find_group_by_cid(d, o->cid)) {
                g->ops[0].transform.s = {7.0f, 7.0f, 2.2f};
            }
        }

        const uint32_t lens_oid = sdf_studio::doc::add_object_with_primitive(d, "LensSphere", "sphere", nullptr);
        if (auto* o = sdf_studio::doc::find_object(d, lens_oid)) {
            o->mid = 3u;
            o->transform.t = {0.0f, 0.0f, 9.5f}; o->has_t = true;
            if (auto* g = sdf_studio::doc::find_group_by_cid(d, o->cid)) {
                g->ops[0].transform.s = {3.8f, 3.8f, 3.8f};
            }
        }

        REQUIRE(app.sync_document_to_engine("P034 Wave 4 Initial", true, true));

        // 2) Verify gimbal-safe View Cube Top/Bottom + Front/ISO snapping
        app.camera().set_pose({0.0f, 6.0f, 0.0f}, 0.72f, 0.44f, 60.0f);
        const float saved_yaw = app.camera().yaw_rad();
        app.snap_camera_to_view_cube(4); // TOP -> preserves yaw, pitch near +90 deg without gimbal flip
        REQUIRE(std::abs(app.camera().yaw_rad() - saved_yaw) < 1e-4f);
        REQUIRE(app.camera().pitch_rad() > 1.50f);
        {
            const auto cv_top = app.camera().to_camera_view(980u, 820u);
            const float dot_ru = cv_top.right[0] * cv_top.up[0] + cv_top.right[1] * cv_top.up[1] + cv_top.right[2] * cv_top.up[2];
            const float r_len = std::sqrt(cv_top.right[0]*cv_top.right[0] + cv_top.right[1]*cv_top.right[1] + cv_top.right[2]*cv_top.right[2]);
            REQUIRE(std::abs(dot_ru) < 1e-4f);
            REQUIRE(std::abs(r_len - 1.0f) < 1e-4f);
        }
        app.snap_camera_to_view_cube(5); // BOTTOM -> preserves yaw, pitch near -90 deg
        REQUIRE(std::abs(app.camera().yaw_rad() - saved_yaw) < 1e-4f);
        REQUIRE(app.camera().pitch_rad() < -1.50f);
        app.snap_camera_to_view_cube(0); // FRONT
        REQUIRE(std::abs(app.camera().yaw_rad()) < 1e-4f);
        app.snap_camera_to_view_cube(6); // ISO showcase angle
        app.camera().set_pose({0.0f, 6.5f, 0.0f}, 0.58f, 0.40f, 58.0f);

        // 3) Enable Render Mode Overlays (rm_wire, rm_mir, rm_gd, rm_bo) and open Project Browser tab
        app.select_object(mir_oid, mir_opid);
        app.set_debug_view(sdf_engine::DebugView::Clay);
        app.set_ssao_enabled(true);
        app.set_hq_shadows_enabled(true);
        app.set_show_wireframe(true);
        app.set_show_mirror_planes(true);
        app.set_show_grid(true);
        app.set_show_bounds_outline(true);
        REQUIRE(app.show_wireframe());
        REQUIRE(app.show_mirror_planes());
        REQUIRE(app.show_grid());
        REQUIRE(app.show_bounds_outline());

        app.set_project_browser_open(true);
        REQUIRE(app.project_browser_open());
        REQUIRE(!app.project_browser_entries().empty());

        for (int f = 0; f < 3; ++f) {
            REQUIRE(app.tick_frame(false, false));
        }

        // 4) Measure distance across left-right MirrorTwinRotor pods using 3D Ruler
        const auto vp = app.last_viewport_rect();
        app.set_ruler_active(true);
        REQUIRE(app.ruler_active());
        REQUIRE(app.pick_ruler_point_at_viewport_pos(vp.x + vp.w * 0.34f, vp.y + vp.h * 0.52f));
        REQUIRE(app.ruler_stage() == 1u);
        REQUIRE(app.pick_ruler_point_at_viewport_pos(vp.x + vp.w * 0.66f, vp.y + vp.h * 0.52f));
        REQUIRE(app.ruler_stage() == 2u);
        REQUIRE(app.ruler_distance_mm() > 10.0f);

        std::filesystem::create_directories("engine/bench/results/p034-wave4");
        std::vector<uint8_t> ui_rgba;
        uint32_t cw = 0u, ch = 0u;
        REQUIRE(app.tick_frame(false, false, [&](const std::vector<uint8_t>& buf, uint32_t w, uint32_t h) {
            ui_rgba = buf; cw = w; ch = h;
        }));
        save_studio_rgba_png("engine/bench/results/p034-wave4/wave4_full_studio_1600x900.png", cw, ch, ui_rgba);

        // 5) Beauty PathRender pass (verify 3D gizmo hides cleanly in PathRender)
        app.set_ruler_active(false);
        app.set_show_wireframe(false);
        app.set_show_bounds_outline(false);
        app.set_debug_view(sdf_engine::DebugView::PathRender);
        auto env = app.render_env();
        env.target_spp = 8u;
        env.max_bounces = 4u;
        env.use_oidn = 1u;
        env.enable_ground = 1u;
        env.auto_ground_z = 1u;
        env.ground_rough = 0.18f;
        env.bloom_intensity = 0.14f;
        app.set_render_env(env);
        REQUIRE(app.load_ibl_preset(1));
        for (int f = 0; f < 10; ++f) {
            REQUIRE(app.tick_frame(false, false));
        }
        REQUIRE(host.engine().path_sample_count() == 8u);
        std::vector<uint8_t> pr_rgba;
        REQUIRE(app.tick_frame(false, false, [&](const std::vector<uint8_t>& buf, uint32_t w, uint32_t h) {
            pr_rgba = buf; cw = w; ch = h;
        }));
        save_studio_rgba_png("engine/bench/results/p034-wave4/wave4_render_beauty_1600x900.png", cw, ch, pr_rgba);

        host.wait_gpu_idle();
        REQUIRE(host.debug_error_and_warning_count() == 0ull);
        return 0;
    });
    REQUIRE(rc == 0);
}

TEST_CASE("P-035 Multi-element seamless tubes, custom profiles/segments, coil/wire bundle & clean UI tabs",
          "[sdf_studio][workflow][p035_tubes_ui]") {
    const int rc = run_guarded_bench([](BenchGpuBudget& /*budget*/) -> int {
        sdf_studio::StudioHostOptions opts{};
        opts.width = 1600;
        opts.height = 900;
        opts.visible = false;
        opts.vsync = false;

        sdf_studio::StudioHost host(opts);
        sdf_studio::StudioApp app(host);
        app.set_panel_widths(260.0f, 340.0f);
        app.new_blank_document();
        auto& d = app.document_mut();
        d.objects.clear();
        d.groups.clear();
        d.materials.clear();
        d.materials.resize(5);

        d.materials[0].name = "DarkBasePlate";
        d.materials[0].shader_type = 0u;
        d.materials[0].proc_mode = 2u;
        d.materials[0].flags = sdf_engine::SDF_MFLAG_TRIPLANAR | sdf_engine::SDF_MFLAG_DUAL_COLOR | sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
        d.materials[0].albedo_rgb = {0.15f, 0.17f, 0.21f};
        d.materials[0].secondary_rgb = {0.20f, 0.23f, 0.28f};
        d.materials[0].albedo_override = 1.0f;
        d.materials[0].proc_scale = 0.18f;
        d.materials[0].proc_strength = 0.50f;
        d.materials[0].rough = 0.45f;

        d.materials[1].name = "TealRubberCoat";
        d.materials[1].shader_type = 1u; // Clearcoat
        d.materials[1].metal = 0.12f;
        d.materials[1].rough = 0.26f;
        d.materials[1].coat_weight = 0.80f;
        d.materials[1].coat_rough = 0.06f;
        d.materials[1].edge_wear = 0.25f;
        d.materials[1].flags = sdf_engine::SDF_MFLAG_EDGE_WEAR | sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
        d.materials[1].albedo_rgb = {0.10f, 0.68f, 0.66f};
        d.materials[1].secondary_rgb = {0.42f, 0.78f, 0.76f};
        d.materials[1].albedo_override = 1.0f;

        d.materials[2].name = "BrushedSteel";
        d.materials[2].shader_type = 4u; // AnisoMetal
        d.materials[2].metal = 0.94f;
        d.materials[2].rough = 0.22f;
        d.materials[2].flags = sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
        d.materials[2].albedo_rgb = {0.78f, 0.82f, 0.86f};
        d.materials[2].albedo_override = 1.0f;

        d.materials[3].name = "CopperWiring";
        d.materials[3].shader_type = 4u; // AnisoMetal
        d.materials[3].metal = 0.96f;
        d.materials[3].rough = 0.18f;
        d.materials[3].flags = sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
        d.materials[3].albedo_rgb = {0.92f, 0.52f, 0.26f};
        d.materials[3].albedo_override = 1.0f;

        d.materials[4].name = "IndustrialAmber";
        d.materials[4].shader_type = 0u;
        d.materials[4].metal = 0.35f;
        d.materials[4].rough = 0.25f;
        d.materials[4].edge_wear = 0.45f;
        d.materials[4].flags = sdf_engine::SDF_MFLAG_EDGE_WEAR | sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
        d.materials[4].albedo_rgb = {0.94f, 0.60f, 0.14f};
        d.materials[4].secondary_rgb = {0.98f, 0.84f, 0.55f};
        d.materials[4].albedo_override = 1.0f;

        // 0) Base Plate
        const uint32_t base_oid = sdf_studio::doc::add_object_with_primitive(d, "BenchPlate", "cube", nullptr);
        if (auto* o = sdf_studio::doc::find_object(d, base_oid)) {
            o->mid = 0u;
            o->transform.t = {0.0f, 0.0f, 1.2f}; o->has_t = true;
            if (auto* g = sdf_studio::doc::find_group_by_cid(d, o->cid)) {
                g->ops[0].transform.s = {42.0f, 22.0f, 1.2f};
            }
        }

        // 1) Seamless Curved Corrugated Bellows S-Bend (zero tears/gaps!)
        const uint32_t bellows_oid = sdf_studio::doc::add_object_with_primitive(d, "CorrugatedBellows", "tube", nullptr);
        if (auto* o = sdf_studio::doc::find_object(d, bellows_oid)) {
            o->mid = 1u;
            o->transform.t = {-22.0f, -2.0f, 9.0f}; o->has_t = true;
            if (auto* g = sdf_studio::doc::find_group_by_cid(d, o->cid)) {
                auto& op = g->ops[0];
                sdf_studio::doc::apply_tube_preset(op, 1);
                op.curve_points = {
                    {{-12.0f, -6.0f, -3.5f}, 3.8f, false, {}, {}, true},
                    {{-4.0f,   5.0f,  5.5f}, 4.0f, false, {}, {}, true},
                    {{ 4.0f,  -5.0f,  7.5f}, 4.0f, false, {}, {}, true},
                    {{ 12.0f,  5.0f, -2.5f}, 3.6f, false, {}, {}, true},
                };
            }
        }

        // 2) Rail Tie (I-Beam) Curved Structural Arch (preset 4 = Rail Tie / I-Beam!)
        const uint32_t rail_oid = sdf_studio::doc::add_object_with_primitive(d, "RailTieBeam", "tube", nullptr);
        uint32_t rail_opid = 0u;
        if (auto* o = sdf_studio::doc::find_object(d, rail_oid)) {
            o->mid = 2u;
            o->transform.t = {0.0f, 6.0f, 19.0f}; o->has_t = true;
            if (auto* g = sdf_studio::doc::find_group_by_cid(d, o->cid)) {
                auto& op = g->ops[0];
                rail_opid = op.id;
                sdf_studio::doc::apply_tube_preset(op, 4);
                op.curve_points = {
                    {{-18.0f, -2.0f, -3.0f}, 3.6f, false, {}, {}, true},
                    {{ -6.0f,  2.5f,  4.0f}, 3.6f, false, {}, {}, true},
                    {{  6.0f,  2.5f,  4.0f}, 3.6f, false, {}, {}, true},
                    {{ 18.0f, -2.0f, -3.0f}, 3.6f, false, {}, {}, true},
                };
            }
        }

        // 3) Hollow Square Pipe Conduit (section preset 2 = Hollow Square Pipe!)
        const uint32_t hpipe_oid = sdf_studio::doc::add_object_with_primitive(d, "HollowSqPipe", "tube", nullptr);
        if (auto* o = sdf_studio::doc::find_object(d, hpipe_oid)) {
            o->mid = 1u;
            o->transform.t = {-6.0f, 4.0f, 8.0f}; o->has_t = true;
            if (auto* g = sdf_studio::doc::find_group_by_cid(d, o->cid)) {
                auto& op = g->ops[0];
                op.curve_mode = sdf_studio::doc::CurveInterpMode::PipePath;
                op.pipe_fillet_mm = 7.0f;
                sdf_studio::doc::apply_tube_section_preset(op, 2); // Hollow Square Pipe
                op.tube_section_wall_mm = 1.4f;
                op.tube_cap_start = 1u;
                op.tube_cap_end = 1u;
                op.curve_points = {
                    {{-7.0f,  4.0f, -2.5f}, 3.6f, false, {}, {}, true},
                    {{-5.0f,  4.0f,  4.5f}, 3.6f, false, {}, {}, true},
                    {{ 2.0f, -4.0f,  4.5f}, 3.6f, false, {}, {}, true},
                };
            }
        }

        // 4) CustomProfile Dovetail Ribs Hose (segment preset 7 = Dovetail Ribs!)
        const uint32_t dove_oid = sdf_studio::doc::add_object_with_primitive(d, "DovetailHose", "tube", nullptr);
        if (auto* o = sdf_studio::doc::find_object(d, dove_oid)) {
            o->mid = 4u;
            o->transform.t = {24.0f, -2.0f, 8.5f}; o->has_t = true;
            if (auto* g = sdf_studio::doc::find_group_by_cid(d, o->cid)) {
                auto& op = g->ops[0];
                op.curve_mode = sdf_studio::doc::CurveInterpMode::BezierCubic;
                sdf_studio::doc::apply_tube_segment_preset(op, 7); // Dovetail Ribs
                op.tube_corrugation.period_mm = 5.5f;
                op.tube_corrugation.amp_mm = 1.15f;
                op.curve_points = {
                    {{-9.0f, -5.0f, -3.0f}, 3.2f, false, {}, {}, true},
                    {{-2.0f,  4.0f,  5.0f}, 3.6f, false, {}, {}, true},
                    {{ 5.0f, -4.0f,  6.0f}, 3.5f, false, {}, {}, true},
                    {{11.0f,  3.0f, -2.0f}, 3.0f, false, {}, {}, true},
                };
            }
        }

        // 5) Coil Spring Shock Absorber (preset 6 = Coil Spring Round!)
        const uint32_t coil_oid = sdf_studio::doc::add_object_with_primitive(d, "CoilShock", "tube", nullptr);
        if (auto* o = sdf_studio::doc::find_object(d, coil_oid)) {
            o->mid = 2u;
            o->transform.t = {9.5f, -7.0f, 3.0f}; o->has_t = true;
            if (auto* g = sdf_studio::doc::find_group_by_cid(d, o->cid)) {
                auto& op = g->ops[0];
                sdf_studio::doc::apply_tube_preset(op, 6);
                op.tube_coil_pitch_mm = 5.2f;
                op.tube_coil_wire_r_mm = 1.0f;
                op.tube_coil_flat_ends = true;
                op.curve_points = {
                    {{0.0f, 0.0f, 0.0f}, 4.5f, false, {}, {}, true},
                    {{0.0f, 0.0f, 18.0f}, 4.5f, false, {}, {}, true},
                };
            }
        }

        // 6) Wire Bundle 7x Harness (preset 8 = Wire Bundle 7x, smooth bend radius >= 12mm!)
        const uint32_t bnd_oid = sdf_studio::doc::add_object_with_primitive(d, "WireHarness7x", "tube", nullptr);
        if (auto* o = sdf_studio::doc::find_object(d, bnd_oid)) {
            o->mid = 3u;
            o->transform.t = {-6.0f, -9.0f, 6.0f}; o->has_t = true;
            if (auto* g = sdf_studio::doc::find_group_by_cid(d, o->cid)) {
                auto& op = g->ops[0];
                sdf_studio::doc::apply_tube_preset(op, 8);
                op.tube_bundle_count = 7u;
                op.tube_bundle_layout = 1u;
                op.tube_bundle_twist_mm = 42.0f;
                op.tube_bundle_gap_mm = 0.35f;
                op.curve_points = {
                    {{-16.0f, -2.0f, -1.0f}, 2.9f, false, {}, {}, true},
                    {{ -5.5f,  2.5f,  2.5f}, 2.9f, false, {}, {}, true},
                    {{  5.5f, -1.5f,  2.5f}, 2.9f, false, {}, {}, true},
                    {{ 16.0f,  1.5f, -1.0f}, 2.9f, false, {}, {}, true},
                };
            }
        }

        REQUIRE(app.sync_document_to_engine("P035 Tube Profiles Scene", true, true));

        // Verify refactored LeftPanel 5-tabs and RightModel 3-tabs
        app.select_object(rail_oid, rail_opid);
        app.set_shape_mode(true);
        for (auto lt : {sdf_studio::LeftPanelTab::Create,
                        sdf_studio::LeftPanelTab::Sculpt,
                        sdf_studio::LeftPanelTab::View,
                        sdf_studio::LeftPanelTab::Browser,
                        sdf_studio::LeftPanelTab::Scene}) {
            app.set_left_tab(lt);
            REQUIRE(app.tick_frame(false, false));
            REQUIRE(app.tick_frame(false, false));
            REQUIRE(app.left_tab() == lt);
        }
        for (auto rt : {sdf_studio::RightModelTab::Transform,
                        sdf_studio::RightModelTab::Shader,
                        sdf_studio::RightModelTab::Shape}) {
            app.set_right_model_tab(rt);
            REQUIRE(app.tick_frame(false, false));
            REQUIRE(app.right_model_tab() == rt);
        }

        // Test Profile & Segment Editor tabs + Snap Grid + Vertex edit
        app.set_profile_grid_snap(true, 0.25f);
        REQUIRE(app.profile_grid_snap());
        app.set_profile_editor_open(true, 1);
        REQUIRE(app.profile_editor_open());
        REQUIRE(app.tick_frame(false, false));
        app.set_profile_editor_open(true, 0);
        REQUIRE(app.tick_frame(false, false));

        app.set_debug_view(sdf_engine::DebugView::Shaded);
        app.set_ssao_enabled(true);
        app.set_hq_shadows_enabled(true);
        app.camera().set_pose({0.0f, 8.5f, 0.0f}, 0.42f, 0.38f, 78.0f);
        for (int f = 0; f < 2; ++f) REQUIRE(app.tick_frame(false, false));

        std::filesystem::create_directories("engine/bench/results/p035-tube-profiles-ui");
        std::vector<uint8_t> rgba;
        uint32_t cw = 0u, ch = 0u;
        REQUIRE(app.tick_frame(false, false, [&](const std::vector<uint8_t>& buf, uint32_t w, uint32_t h) {
            rgba = buf; cw = w; ch = h;
        }));
        save_studio_rgba_png("engine/bench/results/p035-tube-profiles-ui/p035_ui_editor_1600x900.png", cw, ch, rgba);

        // Close editor and take close-up viewport shot of seamless corrugated bellows & specialized tubes
        app.set_profile_editor_open(false);
        app.camera().set_pose({-10.0f, 8.5f, 1.0f}, 0.35f, 0.34f, 36.0f);
        for (int f = 0; f < 2; ++f) REQUIRE(app.tick_frame(false, false));
        REQUIRE(app.tick_frame(false, false, [&](const std::vector<uint8_t>& buf, uint32_t w, uint32_t h) {
            rgba = buf; cw = w; ch = h;
        }));
        save_studio_rgba_png("engine/bench/results/p035-tube-profiles-ui/p035_tubes_closeup_1600x900.png", cw, ch, rgba);

        // PathRender 4 SPP OIDN beauty pass
        app.set_debug_view(sdf_engine::DebugView::PathRender);
        auto env = app.render_env();
        env.target_spp = 4u;
        env.max_bounces = 2u;
        env.use_oidn = 1u;
        env.enable_ground = 1u;
        env.auto_ground_z = 1u;
        env.ground_rough = 0.20f;
        env.bloom_intensity = 0.12f;
        app.set_render_env(env);
        app.camera().set_pose({0.0f, 8.5f, 0.0f}, 0.44f, 0.36f, 68.0f);
        REQUIRE(app.load_ibl_preset(1));
        for (int f = 0; f < 6; ++f) REQUIRE(app.tick_frame(false, false));
        REQUIRE(host.engine().path_sample_count() == 4u);
        REQUIRE(app.tick_frame(false, false, [&](const std::vector<uint8_t>& buf, uint32_t w, uint32_t h) {
            rgba = buf; cw = w; ch = h;
        }));
        save_studio_rgba_png("engine/bench/results/p035-tube-profiles-ui/p035_tubes_beauty_1600x900.png", cw, ch, rgba);

        // Export OBJ verification
        sdf_engine::ExportObjOptions exp_opt{};
        exp_opt.spacing_mm = 0.35f;
        const auto obj_res = host.engine().export_obj(".work/tmp/p035_tubes_showcase.obj", exp_opt);
        REQUIRE(obj_res.ok());
        REQUIRE(obj_res.value().triangle_count > 5000u);
        REQUIRE(obj_res.value().vertex_count > 2500u);

        host.wait_gpu_idle();
        REQUIRE(host.debug_error_and_warning_count() == 0ull);
        return 0;
    });
    REQUIRE(rc == 0);
}

TEST_CASE("P-036 Kitbash Library, Parametric Gear Elements, Scaling & SteelWireRope/PlumbingPipe Workflow",
          "[sdf_studio][workflow][p036_kitbash_assembly]") {
    const int rc = run_guarded_bench([](BenchGpuBudget& /*budget*/) -> int {
        sdf_studio::StudioHostOptions opts{};
        opts.width = 1600;
        opts.height = 900;
        opts.visible = false;
        opts.enable_debug_layer = true;
        opts.vsync = false;

        sdf_studio::StudioHost host(opts);
        sdf_studio::StudioApp app(host);
        app.set_panel_widths(260.0f, 340.0f);

        // 1) Verify hierarchical Kitbash Library & GPU-rendered thumbnails cache
        const auto& kb_assets = app.kitbash().assets();
        REQUIRE(kb_assets.size() >= 34u);

        auto has_cat = [&](const std::string& cat_prefix) -> bool {
            for (const auto& a : kb_assets) {
                if (a.meta.category_path == cat_prefix) return true;
            }
            return false;
        };
        REQUIRE(has_cat("Механика/Фурнитура"));
        REQUIRE(has_cat("Механика/Шестерни"));
        REQUIRE(has_cat("Механика/Подшипники"));
        REQUIRE(has_cat("Механика/Пружины"));
        REQUIRE(has_cat("Механика/Несущие конструкции"));
        REQUIRE(has_cat("Робототехника/Суставы и приводы"));
        REQUIRE(has_cat("Робототехника/Гидравлика"));
        REQUIRE(has_cat("Робототехника/Броня и щитки"));
        REQUIRE(has_cat("Робототехника/Сенсоры и оптика"));

        try {
            app.kitbash().ensure_all_thumbnails(host);
        } catch (const std::exception& ex) {
            std::fprintf(stderr, "THUMB_FAIL: %s\n", ex.what());
            for (const auto& msg : host.drain_debug_messages()) {
                std::fprintf(stderr, "D3D12: %s\n", msg.c_str());
            }
            throw;
        }
        for (const auto& a : kb_assets) {
            INFO("Asset thumbnail failed: " << a.meta.id);
            REQUIRE(a.thumb_ready);
            REQUIRE_FALSE(a.thumb_failed);
            REQUIRE(a.thumb_tex != 0);
        }
        REQUIRE(host.srv_heap_capacity() >= 256u);

        // Count PNG files cached in .work/kitbash_cache
        size_t png_cache_count = 0u;
        if (std::filesystem::exists(app.kitbash().cache_dir())) {
            for (const auto& entry : std::filesystem::directory_iterator(app.kitbash().cache_dir())) {
                if (entry.path().extension() == ".png" && entry.file_size() > 100u) {
                    ++png_cache_count;
                }
            }
        }
        REQUIRE(png_cache_count >= kb_assets.size());

        // 2) Assemble modular Robot Actuator & Structural Unit from Kitbash parts
        app.new_blank_document();
        auto& d = app.document_mut();
        d.objects.clear();
        d.groups.clear();
        d.materials.resize(1);

        auto find_idx = [&](const std::string& id) -> size_t {
            const int idx = app.kitbash().find_index_by_id(id);
            INFO("Missing built-in kitbash asset: " << id);
            REQUIRE(idx >= 0);
            return static_cast<size_t>(idx);
        };

        auto insert_placed = [&](const std::string& id, float scale_val, bool target_mm,
                                 std::array<float, 3> pos_yup, uint32_t* out_op = nullptr) -> uint32_t {
            const uint32_t prev_count = static_cast<uint32_t>(d.objects.size());
            REQUIRE(app.insert_kitbash_asset(find_idx(id), true, scale_val, target_mm, false));
            REQUIRE(d.objects.size() == prev_count + 1u);
            auto& obj = d.objects.back();
            obj.transform.t = pos_yup;
            obj.has_t = true;
            if (out_op) {
                if (auto* g = sdf_studio::doc::find_group_by_cid(d, obj.cid); g && !g->ops.empty()) {
                    *out_op = g->ops[0].id;
                }
            }
            return obj.id;
        };

        // Structural I-beam base chassis + truss + armor deck on Z=0 plane (Z-up)
        insert_placed("kb_ibeam", 1.30f, false, {0.0f, 34.0f, 5.0f});
        insert_placed("kb_truss_beam", 1.15f, false, {0.0f, 50.0f, 12.0f});
        insert_placed("kb_armor_plate", 1.10f, false, {-26.0f, -6.0f, 0.0f});

        REQUIRE(app.sync_document_to_engine("P036 Kitbash Robot Assembly", true, true));
        app.set_debug_view(sdf_engine::DebugView::Shaded);
        app.set_ssao_enabled(true);
        app.set_hq_shadows_enabled(true);
        // Frame camera squarely onto the ArmorPlate top surface (engine Y-up = {x, z_up, -y})
        app.camera().set_pose({-26.0f, 3.0f, 6.0f}, 0.12f, 0.72f, 36.0f);
        for (int f = 0; f < 2; ++f) REQUIRE(app.tick_frame(false, false));

        // Test raycast Drag-and-Drop surface placement on armor plate (normal oriented)
        const auto vp = app.last_viewport_rect();
        REQUIRE(vp.valid());
        const size_t before_drop = d.objects.size();
        REQUIRE(app.place_kitbash_asset_at_viewport_pos(find_idx("kb_optical_visor"),
                                                        vp.x + vp.w * 0.50f, vp.y + vp.h * 0.48f));
        REQUIRE(d.objects.size() == before_drop + 1u);
        REQUIRE(app.place_kitbash_asset_at_viewport_pos(find_idx("kb_hex_nut_m8"),
                                                        vp.x + vp.w * 0.39f, vp.y + vp.h * 0.56f));
        REQUIRE(d.objects.size() == before_drop + 2u);

        // Parametric Gears & Radial Assemblies (test Target mm scaling + UniformOnly policy)
        uint32_t spur_op = 0u;
        const uint32_t spur_oid = insert_placed("kb_gear_spur_z18", 28.0f, true, {-8.0f, 12.0f, 0.0f}, &spur_op);
        insert_placed("kb_gear_helical_z24", 32.0f, true, {22.0f, 12.0f, 0.0f});
        insert_placed("kb_gear_herringbone_z20", 1.0f, false, {-2.0f, -15.0f, 0.0f});
        insert_placed("kb_gear_internal_z32", 1.0f, false, {56.0f, 8.0f, 0.0f});
        const uint32_t bearing_oid = insert_placed("kb_ball_bearing_6204", 1.15f, false, {-32.0f, -24.0f, 7.0f});

        // Verify UniformOnly enforcement on bearing & gear object-scale drag
        if (const auto* bo = sdf_studio::doc::find_object(d, bearing_oid)) {
            REQUIRE(bo->scale_policy == sdf_studio::doc::KitbashScalePolicy::UniformOnly);
            REQUIRE(std::abs(bo->transform.s[0] - 1.0f) < 1e-4f);
            REQUIRE(std::abs(bo->transform.s[1] - 1.0f) < 1e-4f);
            REQUIRE(std::abs(bo->transform.s[2] - 1.0f) < 1e-4f);
            sdf_studio::doc::SelectionState bsel{};
            bsel.object_id = bearing_oid;
            bsel.shape_mode = false;
            REQUIRE(sdf_studio::apply_selection_axis_scale(d, bsel, 0, 1.12f));
            REQUIRE(std::abs(bo->transform.s[0] - 1.12f) < 0.02f);
            REQUIRE(std::abs(bo->transform.s[1] - 1.12f) < 0.02f);
            REQUIRE(std::abs(bo->transform.s[2] - 1.12f) < 0.02f);
        }

        // Robotics joints, actuator, spring, and new TubeCurve subclasses (SteelWireRope 7x7 + PlumbingPipe)
        insert_placed("kb_pillow_block", 1.0f, false, {-42.0f, 20.0f, 0.0f});
        insert_placed("kb_planetary_servo", 1.05f, false, {52.0f, 34.0f, 0.0f});
        insert_placed("kb_hydraulic_cyl", 1.05f, false, {-54.0f, -4.0f, 14.0f});
        insert_placed("kb_spring_coil", 1.15f, false, {56.0f, -20.0f, 11.0f});
        insert_placed("kb_lidar_turret", 1.0f, false, {24.0f, 36.0f, 0.0f});
        insert_placed("kb_steel_rope_7x7", 1.10f, false, {-10.0f, -42.0f, 5.5f});
        insert_placed("kb_plumbing_pipe", 1.0f, false, {34.0f, -38.0f, 6.0f});

        // 3) User Kitbash Save -> Reload -> Scaled Re-Insert -> Delete verification
        app.select_object(spur_oid, spur_op);
        sdf_studio::doc::KitbashMeta user_meta{};
        user_meta.name = "P036 Custom Spur Gear";
        user_meta.category_path = "Механика/Пользовательские";
        user_meta.description = "Тестовый пользовательский китбаш";
        user_meta.tags = {"test", "gear", "p036"};
        user_meta.scale_policy = sdf_studio::doc::KitbashScalePolicy::UniformOnly;
        user_meta.pivot_kind = sdf_studio::doc::KitbashPivotKind::BaseCenter;
        std::string saved_user_id;
        REQUIRE(app.save_selection_to_kitbash(user_meta, false, &saved_user_id));
        REQUIRE_FALSE(saved_user_id.empty());

        const int saved_idx = app.kitbash().find_index_by_id(saved_user_id);
        REQUIRE(saved_idx >= 0);
        const auto saved_file = app.kitbash().assets()[static_cast<size_t>(saved_idx)].file_path;
        REQUIRE(std::filesystem::exists(saved_file));
        app.kitbash().ensure_all_thumbnails(host);
        REQUIRE(app.kitbash().assets()[static_cast<size_t>(saved_idx)].thumb_ready);
        REQUIRE(app.insert_kitbash_asset(static_cast<size_t>(saved_idx), true, 0.85f, false, false));
        d.objects.back().transform.t = {-28.0f, 34.0f, 0.0f};
        d.objects.back().has_t = true;

        // 4) UI + Floating Kitbash Menu + Parametric Gear Inspector screenshot
        app.select_object(spur_oid, spur_op);
        app.set_shape_mode(true);
        app.set_right_model_tab(sdf_studio::RightModelTab::Shape);
        app.set_kitbash_library_open(true);
        REQUIRE(app.kitbash_library_open());
        REQUIRE(app.sync_document_to_engine("P036 Kitbash Robot Assembly Full", true, true));

        app.camera().set_pose({-14.0f, 5.0f, 4.0f}, 0.34f, 0.56f, 128.0f);
        for (int f = 0; f < 3; ++f) REQUIRE(app.tick_frame(false, false));

        std::filesystem::create_directories("engine/bench/results/p036-kitbash-gears-tubes");
        std::vector<uint8_t> rgba;
        uint32_t cw = 0u, ch = 0u;
        REQUIRE(app.tick_frame(false, false, [&](const std::vector<uint8_t>& buf, uint32_t w, uint32_t h) {
            rgba = buf; cw = w; ch = h;
        }));
        save_studio_rgba_png("engine/bench/results/p036-kitbash-gears-tubes/p036_kitbash_ui_1600x900.png", cw, ch, rgba);

        // 5) Close-up screenshot: Gears + Bearing + 7x7 WireRope + Hollow PlumbingPipe
        app.set_kitbash_library_open(false);
        app.camera().set_pose({6.0f, 4.5f, 14.0f}, 0.26f, 0.58f, 68.0f);
        for (int f = 0; f < 2; ++f) REQUIRE(app.tick_frame(false, false));
        REQUIRE(app.tick_frame(false, false, [&](const std::vector<uint8_t>& buf, uint32_t w, uint32_t h) {
            rgba = buf; cw = w; ch = h;
        }));
        save_studio_rgba_png("engine/bench/results/p036-kitbash-gears-tubes/p036_gears_bearings_closeup_1600x900.png", cw, ch, rgba);

        // 6) PathRender 4 SPP OIDN beauty pass
        app.set_debug_view(sdf_engine::DebugView::PathRender);
        auto env = app.render_env();
        env.target_spp = 4u;
        env.max_bounces = 3u;
        env.use_oidn = 1u;
        env.enable_ground = 1u;
        env.auto_ground_z = 1u;
        env.ground_rough = 0.22f;
        env.bloom_intensity = 0.14f;
        app.set_render_env(env);
        app.camera().set_pose({4.0f, 5.0f, 6.0f}, 0.36f, 0.52f, 102.0f);
        REQUIRE(app.load_ibl_preset(1));
        for (int f = 0; f < 6; ++f) REQUIRE(app.tick_frame(false, false));
        REQUIRE(host.engine().path_sample_count() == 4u);
        REQUIRE(app.tick_frame(false, false, [&](const std::vector<uint8_t>& buf, uint32_t w, uint32_t h) {
            rgba = buf; cw = w; ch = h;
        }));
        save_studio_rgba_png("engine/bench/results/p036-kitbash-gears-tubes/p036_robot_assembly_beauty_1600x900.png", cw, ch, rgba);

        // 7) Cleanup user test asset so repo stays clean + OBJ export + Debug Layer zero-error gate
        REQUIRE(app.kitbash().delete_user_asset(saved_user_id));
        REQUIRE(app.kitbash().find_index_by_id(saved_user_id) < 0);
        REQUIRE_FALSE(std::filesystem::exists(saved_file));

        sdf_engine::ExportObjOptions exp_opt{};
        exp_opt.spacing_mm = 0.35f;
        const auto obj_res = host.engine().export_obj(".work/tmp/p036_kitbash_assembly.obj", exp_opt);
        REQUIRE(obj_res.ok());
        REQUIRE(obj_res.value().triangle_count > 10000u);
        REQUIRE(obj_res.value().vertex_count > 5000u);

        host.wait_gpu_idle();
        REQUIRE(host.debug_error_and_warning_count() == 0ull);
        return 0;
    });
    REQUIRE(rc == 0);
}


TEST_CASE("P-037 MODO-Hybrid UI/UX Overhaul, Workspaces F1-F4, 0-Loss Layout & Multi-Res Audit",
          "[p037_ui_overhaul][sdf_studio][workflow]") {
    std::filesystem::create_directories("engine/bench/results/p037-ui-ux-overhaul");

    // 1) Compact 960x640 & 1280x720 responsiveness + clamped floating Kitbash & Transform+ RGB screenshot
    {
        const int rc_narrow = run_guarded_bench([](BenchGpuBudget& /*budget*/) -> int {
            sdf_studio::StudioHostOptions opts{};
            opts.width = 960;
            opts.height = 640;
            opts.visible = false;
            opts.vsync = false;
            opts.enable_debug_layer = true;
            sdf_studio::StudioHost host(opts);
            sdf_studio::StudioApp app(host);
            app.set_panel_widths(180.0f, 200.0f);
            app.set_profile_editor_open(true, 0);
            app.set_kitbash_library_open(true);
            for (auto lt : {sdf_studio::LeftPanelTab::Scene,
                            sdf_studio::LeftPanelTab::Create,
                            sdf_studio::LeftPanelTab::Sculpt,
                            sdf_studio::LeftPanelTab::View,
                            sdf_studio::LeftPanelTab::Browser}) {
                app.set_left_tab(lt);
                REQUIRE(app.tick_frame(true, true));
                REQUIRE(app.left_tab() == lt);
            }
            REQUIRE(host.active_viewport_width() > 300u);
            REQUIRE(host.active_viewport_height() > 300u);
            host.wait_gpu_idle();
            REQUIRE(host.debug_error_and_warning_count() == 0ull);
            return 0;
        });
        REQUIRE(rc_narrow == 0);
    }

    // 1b) 1280x720 compact laptop layout with Transform+ RGB axes, View tab & clamped Kitbash
    {
        const int rc_720 = run_guarded_bench([](BenchGpuBudget& /*budget*/) -> int {
            sdf_studio::StudioHostOptions opts{};
            opts.width = 1280;
            opts.height = 720;
            opts.visible = false;
            opts.vsync = false;
            opts.enable_debug_layer = true;
            sdf_studio::StudioHost host(opts);
            sdf_studio::StudioApp app(host);
            app.set_panel_widths(260.0f, 275.0f);
            app.set_profile_editor_open(false);
            app.set_kitbash_library_open(true);
            app.set_left_tab(sdf_studio::LeftPanelTab::View);
            app.set_right_model_tab(sdf_studio::RightModelTab::Transform);
            app.set_debug_view(sdf_engine::DebugView::Shaded);
            app.camera().set_pose({0.0f, 4.0f, 0.0f}, 0.55f, 0.42f, 82.0f);
            std::vector<uint8_t> rgba;
            uint32_t cw = 0u, ch = 0u;
            for (int f = 0; f < 3; ++f) {
                REQUIRE(app.tick_frame(true, true, [&](const std::vector<uint8_t>& buf, uint32_t w, uint32_t h) {
                    rgba = buf; cw = w; ch = h;
                }));
            }
            REQUIRE(cw == 1280u);
            REQUIRE(ch == 720u);
            REQUIRE(host.active_viewport_width() > 300u);
            REQUIRE(host.active_viewport_height() > 300u);
            save_studio_rgba_png("engine/bench/results/p037-ui-ux-overhaul/p037_720p_compact_1280x720.png", cw, ch, rgba);

            host.wait_gpu_idle();
            REQUIRE(host.debug_error_and_warning_count() == 0ull);
            return 0;
        });
        REQUIRE(rc_720 == 0);
    }

    // 2) Full 1600x900 Desktop MODO-Hybrid Workflow Audit (Model / +Add Dual-Pane + Sculpt HUD / Render Studio)
    const int rc = run_guarded_bench([](BenchGpuBudget& /*budget*/) -> int {
        sdf_studio::StudioHostOptions opts{};
        opts.width = 1600;
        opts.height = 900;
        opts.visible = false;
        opts.vsync = false;
        opts.enable_debug_layer = true;
        sdf_studio::StudioHost host(opts);
        sdf_studio::StudioApp app(host);
        app.set_use_os_clipboard(false);
        app.new_blank_document();
        app.set_panel_widths(325.0f, 325.0f);

        auto& d = app.document_mut();
        auto* chassis_grp = sdf_studio::doc::find_group_by_cid(d, d.objects[0].cid);
        REQUIRE(chassis_grp != nullptr);
        d.objects[0].name = "Шасси Меха";
        d.objects[0].res = 112u;
        chassis_grp->ops[0].name = "CoreHull";
        chassis_grp->ops[0].transform.s = {18.0f, 14.0f, 12.0f};
        chassis_grp->ops[0].has_round_pct = true;
        chassis_grp->ops[0].round_pct = 0.22f;
        chassis_grp->ops[0].has_bevel_pct = true;
        chassis_grp->ops[0].bevel_pct = 0.12f;
        chassis_grp->ops[0].has_blend = true;
        chassis_grp->ops[0].blend = 2.0f;
        chassis_grp->ops[0].rgb = {92u, 118u, 152u};
        chassis_grp->ops[0].has_rgb = true;

        // Add all 5 CSG boolean modes so ConjureSDF stack colors & tags (incl. "rep") are verified & visible
        const uint32_t sub_cyl = sdf_studio::doc::add_op_to_group(d, *chassis_grp, "cylinder", "sub");
        if (auto* op = sdf_studio::doc::find_op_recursive(chassis_grp->ops, sub_cyl)) {
            op->name = "IntakeCut";
            op->transform.t = {0.0f, -11.0f, 4.0f};
            op->transform.s = {7.0f, 8.0f, 5.5f};
            op->has_blend = true; op->blend = 1.5f;
        }
        const uint32_t int_tor = sdf_studio::doc::add_op_to_group(d, *chassis_grp, "cylinder", "intersect");
        if (auto* op = sdf_studio::doc::find_op_recursive(chassis_grp->ops, int_tor)) {
            op->name = "ArmorClamp";
            op->transform.s = {21.0f, 16.5f, 12.5f};
            op->has_round_pct = true; op->round_pct = 0.20f;
            op->rgb = {215u, 145u, 48u}; op->has_rgb = true;
        }
        const uint32_t ins_cap = sdf_studio::doc::add_op_to_group(d, *chassis_grp, "capsule", "inset");
        if (auto* op = sdf_studio::doc::find_op_recursive(chassis_grp->ops, ins_cap)) {
            op->name = "VentSeam";
            op->transform.t = {0.0f, 0.0f, 11.5f};
            op->transform.s = {8.5f, 3.5f, 3.0f};
            op->has_blend = true; op->blend = 1.2f; op->blend_style = 1u; op->blend_chamfer = true;
        }
        const uint32_t rep_sph = sdf_studio::doc::add_op_to_group(d, *chassis_grp, "sphere", "rep");
        if (auto* op = sdf_studio::doc::find_op_recursive(chassis_grp->ops, rep_sph)) {
            op->name = "SensorCap";
            op->transform.t = {10.0f, -10.5f, 3.0f};
            op->transform.s = {4.2f, 4.2f, 4.2f};
            op->rgb = {48u, 195u, 152u}; op->has_rgb = true;
        }

        // Second object: Parametric Gear Z20
        uint32_t gear_op = 0u;
        const uint32_t gear_oid = sdf_studio::doc::add_object_with_primitive(d, "Шестерня Z20", "gear", &gear_op);
        d.objects.back().transform.t = {28.0f, 0.0f, 0.0f};
        d.objects.back().has_t = true;
        if (auto* ggrp = sdf_studio::doc::find_group_by_cid(d, d.objects.back().cid)) {
            if (auto* gop = sdf_studio::doc::find_op_recursive(ggrp->ops, gear_op)) {
                gop->name = "SpurZ20";
                gop->gear.teeth = 20u;
                gop->gear.pitch_radius_mm = 13.0f;
                gop->gear.tooth_height_mm = 2.6f;
                gop->gear.thickness_mm = 6.5f;
                gop->gear.bore_radius_mm = 3.5f;
                gop->gear.has_hub = true;
                gop->gear.lighten_holes = 6u;
                gop->rgb = {188u, 196u, 208u};
                gop->has_rgb = true;
            }
        }

        // Third object: Corrugated Tube Hydraulic Line
        uint32_t tube_op = 0u;
        sdf_studio::doc::add_object_with_primitive(d, "Гидролиния", "tube", &tube_op);
        d.objects.back().transform.t = {-28.0f, 0.0f, 4.0f};
        d.objects.back().has_t = true;
        if (auto* tgrp = sdf_studio::doc::find_group_by_cid(d, d.objects.back().cid)) {
            if (auto* top = sdf_studio::doc::find_op_recursive(tgrp->ops, tube_op)) {
                sdf_studio::doc::apply_tube_preset(*top, 1); // Corrugated Bellows
                top->name = "HydraulicHose";
                top->rgb = {210u, 85u, 62u};
                top->has_rgb = true;
            }
        }

        REQUIRE(app.sync_document_to_engine("P-037 UI Overhaul Scene", true, true));

        // Verify Workspace state transitions F1..F4
        app.set_workspace(sdf_studio::StudioWorkspace::Sculpt);
        REQUIRE(app.workspace() == sdf_studio::StudioWorkspace::Sculpt);
        REQUIRE(app.pen_machine().config().enabled);
        REQUIRE(app.tick_frame(true, true));
        REQUIRE(app.left_tab() == sdf_studio::LeftPanelTab::Sculpt);

        // Regression test: eyedropper_armed_ MUST win LMB before Pen draws strokes when Pen is active!
        app.set_eyedropper_armed(true);
        const auto vp_ed = app.last_viewport_rect();
        const uint32_t stamps_before = host.engine().paint_stamp_count();
        const auto* cg_before = sdf_studio::doc::find_group_by_cid(d, d.objects[0].cid);
        REQUIRE(cg_before != nullptr);
        const size_t ops_before = cg_before->ops.size();
        {
            ImGuiIO& io = ImGui::GetIO();
            host.set_test_mouse_pos(vp_ed.x + vp_ed.w * 0.5f, vp_ed.y + vp_ed.h * 0.5f);
            REQUIRE(app.tick_frame(false, false));
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            REQUIRE(app.tick_frame(false, false));
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            REQUIRE(app.tick_frame(false, false));
            host.clear_test_mouse_pos();
        }
        REQUIRE_FALSE(app.eyedropper_armed());
        REQUIRE(host.engine().paint_stamp_count() == stamps_before);
        const auto* cg_after = sdf_studio::doc::find_group_by_cid(d, d.objects[0].cid);
        REQUIRE(cg_after != nullptr);
        REQUIRE(cg_after->ops.size() == ops_before);

        app.set_workspace(sdf_studio::StudioWorkspace::Rig);
        REQUIRE(app.workspace() == sdf_studio::StudioWorkspace::Rig);
        REQUIRE_FALSE(app.pen_machine().config().enabled);
        REQUIRE(app.tick_frame(false, false));
        REQUIRE(app.left_tab() == sdf_studio::LeftPanelTab::Create);
        REQUIRE(app.right_model_tab() == sdf_studio::RightModelTab::Transform);

        // Capture Shot 1: Model Workspace + Scene Rail + Quick Add + ConjureSDF Stack + 2-Col MODO Shape Inspector
        app.set_workspace(sdf_studio::StudioWorkspace::Model);
        REQUIRE(app.workspace() == sdf_studio::StudioWorkspace::Model);
        app.select_object(d.objects[0].id, ins_cap);
        app.set_shape_mode(true);
        app.set_debug_view(sdf_engine::DebugView::Shaded);
        app.set_ssao_enabled(true);
        app.set_hq_shadows_enabled(true);
        app.camera().set_pose({0.0f, 3.0f, 0.0f}, 0.48f, 0.44f, 88.0f);
        std::vector<uint8_t> rgba;
        uint32_t cw = 0u, ch = 0u;
        for (int f = 0; f < 3; ++f) {
            REQUIRE(app.tick_frame(true, true, [&](const std::vector<uint8_t>& buf, uint32_t w, uint32_t h) {
                rgba = buf; cw = w; ch = h;
            }));
        }
        save_studio_rgba_png("engine/bench/results/p037-ui-ux-overhaul/p037_model_scene_1600x900.png", cw, ch, rgba);

        // Capture Shot 2: Dual-Pane +Add Palette + Live Stack + Paired Gear Inspector + Sculpt Quick HUD
        app.set_left_tab(sdf_studio::LeftPanelTab::Create);
        app.select_object(gear_oid, gear_op);
        app.set_shape_mode(true);
        app.set_right_model_tab(sdf_studio::RightModelTab::Shape);
        app.pen_machine().config().enabled = true; // Verify Sculpt Quick HUD appears cleanly bottom-center
        for (int f = 0; f < 2; ++f) {
            REQUIRE(app.tick_frame(true, true, [&](const std::vector<uint8_t>& buf, uint32_t w, uint32_t h) {
                rgba = buf; cw = w; ch = h;
            }));
        }
        save_studio_rgba_png("engine/bench/results/p037-ui-ux-overhaul/p037_create_gear_sculpt_1600x900.png", cw, ch, rgba);

        // Verify Browser & Shader tabs also render cleanly without errors
        app.pen_machine().config().enabled = false;
        app.set_project_browser_open(true);
        app.set_right_model_tab(sdf_studio::RightModelTab::Shader);
        for (int f = 0; f < 2; ++f) REQUIRE(app.tick_frame(true, true));
        REQUIRE(app.project_browser_open());

        // Capture Shot 3: Render Workspace (4 SPP PathRender + OIDN + RenderStudio Quick Action Bar)
        app.set_workspace(sdf_studio::StudioWorkspace::Render);
        REQUIRE(app.workspace() == sdf_studio::StudioWorkspace::Render);
        app.set_render_tab(1); // Light tab visible
        auto env = app.render_env();
        env.target_spp = 4u;
        env.max_bounces = 3u;
        env.use_oidn = 1u;
        env.enable_ground = 1u;
        env.auto_ground_z = 1u;
        app.set_render_env(env);
        REQUIRE(app.load_ibl_preset(1));
        for (int f = 0; f < 5; ++f) REQUIRE(app.tick_frame(false, false));
        REQUIRE(host.engine().path_sample_count() == 4u);
        REQUIRE(app.tick_frame(false, false, [&](const std::vector<uint8_t>& buf, uint32_t w, uint32_t h) {
            rgba = buf; cw = w; ch = h;
        }));
        save_studio_rgba_png("engine/bench/results/p037-ui-ux-overhaul/p037_render_workspace_1600x900.png", cw, ch, rgba);

        host.wait_gpu_idle();
        REQUIRE(host.debug_error_and_warning_count() == 0ull);
        return 0;
    });
    REQUIRE(rc == 0);
}

TEST_CASE("P-039 Studio P0/P1/P2 Fixes: Gizmo Click Priority, Focus Guard, DragFloat Stability, --no-dialogs, Numbering, Y-Up Ground & OIDN",
          "[sdf_studio][workflow][p039_overhaul]") {
    const int rc = run_guarded_bench([](BenchGpuBudget&) -> int {
        using namespace sdf_studio;
        StudioHostOptions opts{};
        opts.width = 1600;
        opts.height = 900;
        opts.visible = false;
        opts.enable_debug_layer = true;
        opts.vsync = false;

        StudioHost host(opts);
        StudioApp app(host);
        app.set_os_dialogs_disabled(true);
        REQUIRE(app.os_dialogs_disabled());
        REQUIRE_FALSE(app.history().is_dirty());

        // 1) Unique auto-numbering helper + preservation of explicit C++ object names
        {
            doc::SceneDocument nd = doc::make_blank_studio_document();
            REQUIRE(std::string(doc::default_object_prefix_for_primitive("cube")) == "BoxObj");
            REQUIRE(std::string(doc::default_object_prefix_for_primitive("tube")) == "TubeObj");
            REQUIRE(std::string(doc::default_object_prefix_for_primitive("gear")) == "GearObj");
            const std::string n1 = doc::make_unique_numbered_object_name(nd, "BoxObj");
            REQUIRE(n1 == "BoxObj_01");
            doc::add_object_with_primitive(nd, n1, "cube");
            const std::string n2 = doc::make_unique_numbered_object_name(nd, "BoxObj");
            REQUIRE(n2 == "BoxObj_02");
            doc::add_object_with_primitive(nd, n2, "cube");
            doc::add_object_with_primitive(nd, "CustomHull", "sphere");
            REQUIRE(nd.objects.back().name == "CustomHull");
        }

        // 2) Dirty tracking + save_document_file clears dirty flag
        {
            const uint32_t new_oid = doc::add_object_with_primitive(
                app.document_mut(),
                doc::make_unique_numbered_object_name(app.document(), "BoxObj"),
                "cube");
            app.select_object(new_oid, 0);
            REQUIRE(app.sync_document_to_engine("Add BoxObj_01", true, false));
            REQUIRE(app.history().is_dirty());
            const std::filesystem::path tmp_doc = std::filesystem::path(SDF_WORK_TMP_DIR) / "p039_dirty_check.sdfdoc";
            std::filesystem::create_directories(tmp_doc.parent_path());
            REQUIRE(app.save_document_file(tmp_doc, true));
            REQUIRE_FALSE(app.history().is_dirty());
            std::error_code ec;
            std::filesystem::remove(tmp_doc, ec);
        }

        for (int f = 0; f < 3; ++f) REQUIRE(app.tick_frame(true, true));
        const auto vp = app.last_viewport_rect();
        REQUIRE(vp.valid());

        // 3) Enlarged Gizmo Scale hitbox (11.5px off tip cube) + unconditional capture on click frame without prior hover frame
        {
            app.gizmo().set_tool(GizmoTool::Scale);
            const auto cam_view = app.camera().to_camera_view(host.engine().output_width(), host.engine().output_height());
            const auto frame = compute_selection_world_frame(app.document(), app.selection(), GizmoSpace::Local);
            REQUIRE(frame.valid);
            const float dist = std::hypot(frame.origin_world[0] - cam_view.eye[0],
                                          std::hypot(frame.origin_world[1] - cam_view.eye[1], frame.origin_world[2] - cam_view.eye[2]));
            const float axis_len = std::max(4.0f, 0.24f * dist * cam_view.proj_scale_y);
            ImVec2 tip_px{};
            REQUIRE(project_world_to_screen(
                cam_view, vp,
                {frame.origin_world[0] + frame.axes_world[0][0] * axis_len,
                 frame.origin_world[1] + frame.axes_world[0][1] * axis_len,
                 frame.origin_world[2] + frame.axes_world[0][2] * axis_len},
                tip_px));

            host.set_test_mouse_pos(vp.x + 20.0f, vp.y + 120.0f);
            REQUIRE(app.tick_frame(false, false));
            REQUIRE_FALSE(app.gizmo().is_dragging());

            // Jump 11.5 px off the Scale X tip cube and click immediately in the same frame -> must grab Scale X!
            const auto direct_hit = app.gizmo().hit_test(frame, cam_view, vp, tip_px.x, tip_px.y + 11.5f);
            INFO("ScaleX tip_px=(" << tip_px.x << "," << tip_px.y << ") vp=(" << vp.x << "," << vp.y << "," << vp.w << "," << vp.h
                 << ") direct_hit=" << int(direct_hit) << " cam_w=" << host.engine().output_width() << "x" << host.engine().output_height());
            REQUIRE(direct_hit == GizmoHandle::AxisX);

            host.set_test_mouse_pos(tip_px.x, tip_px.y + 11.5f);
            ImGuiIO& io = ImGui::GetIO();
            io.AddMousePosEvent(tip_px.x, tip_px.y + 11.5f);
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            REQUIRE(app.tick_frame(false, false));
            INFO("After click without hover: is_dragging=" << app.gizmo().is_dragging()
                 << " hovered_handle=" << int(app.gizmo().hovered_handle())
                 << " active_handle=" << int(app.gizmo().active_handle())
                 << " ioMouse=(" << io.MousePos.x << "," << io.MousePos.y << ") clicked=" << ImGui::IsMouseClicked(ImGuiMouseButton_Left));
            REQUIRE(app.gizmo().is_dragging());
            REQUIRE(app.gizmo().hovered_handle() == GizmoHandle::AxisX);
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            host.clear_test_mouse_pos();
            REQUIRE(app.tick_frame(false, false));
            REQUIRE_FALSE(app.gizmo().is_dragging());
        }

        // 4) Keyboard focus returns to viewport after Enter from InputText + rapid DragFloat never falls into InputText
        {
            struct HookCap {
                ImGuiID filter_id = 0u;
                ImRect filter_bb{};
                ImGuiID trpos_id = 0u;
                ImRect trpos_bb{};
                std::unordered_map<ImGuiID, ImRect> rects;
            } cap{};

            auto on_add = [](ImGuiContext*, ImGuiID id, const ImRect& bb, const ImGuiLastItemData*, void* ud) {
                static_cast<HookCap*>(ud)->rects[id] = bb;
            };
            auto on_info = [](ImGuiContext*, ImGuiID id, const char* label, ImGuiItemStatusFlags, void* ud) {
                if (!label) return;
                auto* hc = static_cast<HookCap*>(ud);
                if (std::string_view(label) == "##Filter") {
                    hc->filter_id = id;
                    auto it = hc->rects.find(id);
                    if (it != hc->rects.end()) hc->filter_bb = it->second;
                } else if (std::string_view(label) == "##trPos" && hc->trpos_id == 0u) {
                    hc->trpos_id = id;
                    auto it = hc->rects.find(id);
                    if (it != hc->rects.end()) hc->trpos_bb = it->second;
                }
            };
            if (ImGuiContext* ctx = ImGui::GetCurrentContext()) {
                ctx->TestEngineHookItems = true;
            }
            sdf_imgui_hooks::set_callbacks(on_add, on_info, &cap);

            app.set_left_tab(LeftPanelTab::Scene);
            app.set_right_model_tab(RightModelTab::Transform);
            app.set_shape_mode(false);
            REQUIRE(app.tick_frame(false, false));
            REQUIRE(cap.filter_id != 0u);
            REQUIRE(cap.filter_bb.GetWidth() > 20.0f);
            REQUIRE(cap.trpos_id != 0u);
            REQUIRE(cap.trpos_bb.GetWidth() > 20.0f);

            ImGuiIO& io = ImGui::GetIO();
            const ImVec2 fc = cap.filter_bb.GetCenter();
            host.set_test_mouse_pos(fc.x, fc.y);
            REQUIRE(app.tick_frame(false, false));
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            REQUIRE(app.tick_frame(false, false));
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            REQUIRE(app.tick_frame(false, false));
            REQUIRE(io.WantTextInput);

            // While WantTextInput is active, Tab MUST NOT steal focus or toggle shape_mode
            const bool sm_before = app.selection().shape_mode;
            io.AddKeyEvent(ImGuiKey_Tab, true);
            REQUIRE(app.tick_frame(false, false));
            io.AddKeyEvent(ImGuiKey_Tab, false);
            REQUIRE(app.selection().shape_mode == sm_before);

            // Pressing Enter ends InputText cleanly and returns focus to Viewport on next frame
            io.AddKeyEvent(ImGuiKey_Enter, true);
            REQUIRE(app.tick_frame(false, false));
            io.AddKeyEvent(ImGuiKey_Enter, false);
            REQUIRE(app.tick_frame(false, false));
            REQUIRE_FALSE(io.WantTextInput);
            REQUIRE(app.focus_scope() == FocusScope::Viewport);

            io.AddKeyEvent(ImGuiKey_Tab, true);
            REQUIRE(app.tick_frame(false, false));
            io.AddKeyEvent(ImGuiKey_Tab, false);
            REQUIRE(app.selection().shape_mode != sm_before);

            // Rapid second DragFloat grab within double-click window + horizontal drag >= 14px MUST adjust value and NEVER open InputText
            app.set_shape_mode(false);
            const ImVec2 pc = cap.trpos_bb.GetCenter();
            const float x0 = app.document().objects.back().transform.t[0];
            host.set_test_mouse_pos(pc.x, pc.y);
            REQUIRE(app.tick_frame(false, false));
            // Quick drag #1
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            REQUIRE(app.tick_frame(false, false));
            host.set_test_mouse_pos(pc.x + 8.0f, pc.y);
            REQUIRE(app.tick_frame(false, false));
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            REQUIRE(app.tick_frame(false, false));
            // Immediate drag #2 (MouseClickedCount == 2) + move -> must stay drag, not InputText!
            host.set_test_mouse_pos(pc.x, pc.y);
            REQUIRE(app.tick_frame(false, false));
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            REQUIRE(app.tick_frame(false, false));
            host.set_test_mouse_pos(pc.x + 16.0f, pc.y);
            REQUIRE(app.tick_frame(false, false));
            REQUIRE_FALSE(io.WantTextInput);
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            REQUIRE(app.tick_frame(false, false));
            REQUIRE_FALSE(io.WantTextInput);
            REQUIRE(app.document().objects.back().transform.t[0] > x0 + 1.0f);

            host.clear_test_mouse_pos();
            sdf_imgui_hooks::set_callbacks(nullptr, nullptr, nullptr);
            if (ImGuiContext* ctx = ImGui::GetCurrentContext()) {
                ctx->TestEngineHookItems = false;
            }
        }

        // 5) Y-up Studio Ground Plane at low camera angle (pitch <= 0) + Auto-OIDN at Target SPP=1 & 8 after camera move
        {
            app.set_workspace(StudioWorkspace::Render);
            auto env = app.render_env();
            REQUIRE(env.ground_axis == 1u);
            env.env_mode = 1u;
            env.enable_ground = 1u;
            env.auto_ground_z = 1u;
            env.target_spp = 1u;
            env.use_oidn = 1u;
            app.set_render_env(env);
            REQUIRE(app.load_ibl_preset(2)); // River Road
            app.camera().set_pose({0.0f, 8.0f, 0.0f}, 0.65f, -0.14f, 70.0f);

            std::vector<uint8_t> rgba;
            uint32_t cw = 0u, ch = 0u;
            REQUIRE(app.tick_frame(false, false));
            REQUIRE(app.tick_frame(false, false, [&](const std::vector<uint8_t>& buf, uint32_t w, uint32_t h) {
                rgba = buf; cw = w; ch = h;
            }));
            REQUIRE(host.engine().path_sample_count() == 1u);
            REQUIRE(host.engine().stats().oidn_applied);

            // Change camera & bump Target SPP to 8 -> oidn_last_attempted_spp_ resets & OIDN runs again at 8 SPP
            app.camera().set_pose({0.0f, 8.0f, 0.0f}, 0.85f, -0.12f, 70.0f);
            env.target_spp = 8u;
            app.set_render_env(env);
            for (int f = 0; f < 9; ++f) REQUIRE(app.tick_frame(false, false));
            REQUIRE(host.engine().path_sample_count() == 8u);
            REQUIRE(host.engine().stats().oidn_applied);

            REQUIRE(app.tick_frame(false, false, [&](const std::vector<uint8_t>& buf, uint32_t w, uint32_t h) {
                rgba = buf; cw = w; ch = h;
            }));
            REQUIRE(rgba.size() == size_t(cw) * size_t(ch) * 4u);
            double sum_lum = 0.0;
            size_t cnt = 0u;
            for (uint32_t y = ch * 72u / 100u; y < ch * 84u / 100u; y += 2u) {
                for (uint32_t x = cw * 35u / 100u; x < cw * 65u / 100u; x += 2u) {
                    const size_t k = (size_t(y) * size_t(cw) + size_t(x)) * 4u;
                    sum_lum += 0.2126 * rgba[k] + 0.7152 * rgba[k + 1] + 0.0722 * rgba[k + 2];
                    ++cnt;
                }
            }
            const double avg_ground_lum = sum_lum / std::max<size_t>(1u, cnt);
            INFO("P-039 Y-up ground low-pitch avg_lum=" << avg_ground_lum);
            REQUIRE(avg_ground_lum < 235.0);
        }

        host.wait_gpu_idle();
        REQUIRE(host.debug_error_and_warning_count() == 0ull);
        return 0;
    });
    REQUIRE(rc == 0);
}
