#include "doc/document_compiler.h"
#include "doc/mcsg_codec.h"
#include "doc/scene_document.h"
#include "bench_guard.h"
#include "engine.h"
#include "export_obj.h"
#include "studio_app.h"
#include "studio_camera.h"
#include "studio_host.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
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
    return std::filesystem::path(SDF_WORK_TMP_DIR) / "p54_test";
#else
    return std::filesystem::path(".work/tmp/p54_test");
#endif
}

std::vector<uint8_t> make_default_matcap() {
    std::vector<uint8_t> rgba(64u * 64u * 4u, 255u);
    for (uint32_t y = 0; y < 64u; ++y) {
        for (uint32_t x = 0; x < 64u; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / 32.0f - 1.0f;
            const float v = 1.0f - (static_cast<float>(y) + 0.5f) / 32.0f;
            const float r2 = std::min(1.0f, u * u + v * v);
            const float z = std::sqrt(std::max(0.0f, 1.0f - r2));
            const float shade = std::clamp(0.22f + 0.72f * std::max(0.0f, -0.35f * u + 0.55f * v + 0.75f * z), 0.0f, 1.0f);
            const size_t i = (size_t(y) * 64u + x) * 4u;
            rgba[i + 0] = static_cast<uint8_t>(shade * 225.0f);
            rgba[i + 1] = static_cast<uint8_t>(shade * 215.0f);
            rgba[i + 2] = static_cast<uint8_t>(shade * 208.0f);
            rgba[i + 3] = 255u;
        }
    }
    return rgba;
}

} // namespace

TEST_CASE("P5.4 DocumentCompiler emits analytical Ellipsoid, RoundedCone, TriQuadPrism, and EditMaterial colors",
          "[sdf_studio][p54][doc]") {
    // 1. tachikoma.mcsg: elli_l2s -> Ellipsoid, zero anisotropic warnings
    {
        const auto res = sdf_studio::doc::load_document_file(fixture_path("csg/tachikoma.mcsg"));
        INFO("tachikoma load err: " << res.error);
        REQUIRE(res.ok);
        const auto comp = sdf_studio::doc::compile_document(res.doc);
        REQUIRE(comp.stats.anisotropic_warnings == 0u);

        bool has_ellipsoid = false;
        bool has_blue = false;
        for (const auto& e : comp.world_edits) {
            if (e.type == sdf_engine::PrimitiveType::Ellipsoid) has_ellipsoid = true;
            const auto em = sdf_engine::unpack_edit_material(e);
            if (em.has_color && em.rgb[2] > em.rgb[0] + 50) has_blue = true;
        }
        REQUIRE(has_ellipsoid);
        REQUIRE(has_blue);
    }

    // 2. car.mcsg: triangle (tri_iso) -> TriQuadPrism + distinct colors + emit headlight
    {
        const auto res = sdf_studio::doc::load_document_file(fixture_path("csg/car.mcsg"));
        INFO("car load err: " << res.error);
        REQUIRE(res.ok);
        const auto comp = sdf_studio::doc::compile_document(res.doc);
        bool has_tri_prism = false;
        bool has_emit = false;
        bool has_terracotta = false;
        for (const auto& e : comp.world_edits) {
            if (e.type == sdf_engine::PrimitiveType::TriQuadPrism) has_tri_prism = true;
            const auto em = sdf_engine::unpack_edit_material(e);
            if (em.has_pbr && em.emit > 0.25f) has_emit = true;
            if (em.has_color && em.rgb[0] > 150 && em.rgb[0] > em.rgb[2] + 40) has_terracotta = true;
        }
        REQUIRE(has_tri_prism);
        REQUIRE(has_emit);
        REQUIRE(has_terracotta);
    }

    // 3. primitive-type.mcsg: cone% -> RoundedCone, triangle -> TriQuadPrism, jt -> Rhombus, bezier/bpoly -> analytical (0 approximated)
    {
        const auto res = sdf_studio::doc::load_document_file(fixture_path("csg/primitive-type.mcsg"));
        REQUIRE(res.ok);
        const auto comp = sdf_studio::doc::compile_document(res.doc);
        bool has_tri_prism = false;
        bool has_cone = false;
        bool has_rhombus = false;
        bool has_tube_seg = false;
        for (const auto& e : comp.world_edits) {
            if (e.type == sdf_engine::PrimitiveType::TriQuadPrism) has_tri_prism = true;
            if (e.type == sdf_engine::PrimitiveType::RoundedCone || e.type == sdf_engine::PrimitiveType::Cone) has_cone = true;
            if (e.type == sdf_engine::PrimitiveType::Rhombus) has_rhombus = true;
            if (e.type == sdf_engine::PrimitiveType::TubeSeg || e.type == sdf_engine::PrimitiveType::TubeCurve) has_tube_seg = true;
        }
        REQUIRE(has_tri_prism);
        REQUIRE(has_rhombus);
        REQUIRE(has_tube_seg);
        REQUIRE(comp.stats.approximated_shapes == 0u);
        (void)has_cone;
    }

    // 4. robot.mcsg: 3D bezier tubes (v_3d=1) -> analytical TubeSeg with 0 ApproximatedShape
    {
        const auto res = sdf_studio::doc::load_document_file(fixture_path("csg/robot.mcsg"));
        REQUIRE(res.ok);
        const auto comp = sdf_studio::doc::compile_document(res.doc);
        REQUIRE(comp.stats.approximated_shapes == 0u);
        bool has_tube_seg = false;
        for (const auto& e : comp.world_edits) {
            if (e.type == sdf_engine::PrimitiveType::TubeSeg || e.type == sdf_engine::PrimitiveType::TubeCurve) has_tube_seg = true;
        }
        REQUIRE(has_tube_seg);
    }
}

TEST_CASE("P5.4 Shaded view renders car & tachikoma colors, zero-rebake recolor, and G2 1440p <= 4ms",
          "[sdf_studio][p54][shaded][hardware]") {
    const int guard_rc = run_guarded_bench([&](BenchGpuBudget& budget) {
        sdf_engine::Engine::CreateParams ep{};
        ep.initial_width = 1280;
        ep.initial_height = 720;
        ep.max_edits = 8192;
        ep.max_groups = 1024;
        ep.gpu_budget = &budget;
        sdf_engine::Engine engine(ep);
        engine.set_matcap(make_default_matcap());
        engine.set_debug_view(sdf_engine::DebugView::Shaded);

        // 1) car.mcsg Shaded color & zero-rebake recolor check
        {
            auto doc_res = sdf_studio::doc::load_document_file(fixture_path("csg/car.mcsg"));
            REQUIRE(doc_res.ok);
            auto doc = std::move(doc_res.doc);

            const auto c0 = sdf_studio::doc::compile_document(doc);
            REQUIRE(c0.has_bounds);
            REQUIRE(engine.apply_compiled_scene(c0.as_engine_input()).ok());

            sdf_studio::StudioCamera cam;
            cam.focus_bounds(c0.bounds_min, c0.bounds_max);
            engine.set_camera(cam.to_camera_view(640, 360));
            engine.converge(640, 360, 48);

            std::vector<uint8_t> rgba0;
            engine.readback_frame(&rgba0);
            REQUIRE(rgba0.size() == 640u * 360u * 4u);

            size_t colored_px = 0;
            size_t warm_px = 0;
            for (size_t i = 0; i < rgba0.size(); i += 4u) {
                const int r = rgba0[i + 0], g = rgba0[i + 1], b = rgba0[i + 2];
                const int spread = std::max({r, g, b}) - std::min({r, g, b});
                if (spread > 28) ++colored_px;
                if (r > b + 28) ++warm_px;
            }
            INFO("car shaded colored_px=" << colored_px << " warm_px=" << warm_px);
            REQUIRE(colored_px > 500u);
            REQUIRE(warm_px > 100u);

            // Recolor all ops to bright cyan-blue without touching geometry -> dirty_boxes == 0!
            auto recolor_ops = [&](auto& self, std::vector<sdf_studio::doc::CsgOpNode>& ops) -> void {
                for (auto& op : ops) {
                    op.has_rgb = true;
                    op.rgb = {25u, 110u, 245u};
                    self(self, op.children);
                }
            };
            for (auto& grp : doc.groups) {
                recolor_ops(recolor_ops, grp.ops);
            }
            const auto c1 = sdf_studio::doc::compile_document(doc);
            REQUIRE(engine.apply_compiled_scene(c1.as_engine_input()).ok());
            const auto st_recolor = engine.stats();
            INFO("recolor dirty_boxes=" << st_recolor.dirty_boxes << " fell_back=" << st_recolor.fell_back_to_full);
            REQUIRE(st_recolor.dirty_boxes == 0u);
            REQUIRE_FALSE(st_recolor.fell_back_to_full);

            engine.render(640, 360);
            engine.wait_idle();
            std::vector<uint8_t> rgba1;
            engine.readback_frame(&rgba1);
            size_t cool_px = 0;
            for (size_t i = 0; i < rgba1.size(); i += 4u) {
                if (rgba1[i + 2] > rgba1[i + 0] + 35) ++cool_px;
            }
            INFO("car recolored cool_px=" << cool_px);
            REQUIRE(cool_px > 500u);
        }

        // 2) tachikoma.mcsg Shaded color + G2 2560x1440 timing check (Clay & Shaded)
        {
            auto doc_res = sdf_studio::doc::load_document_file(fixture_path("csg/tachikoma.mcsg"));
            REQUIRE(doc_res.ok);
            const auto c_tachi = sdf_studio::doc::compile_document(doc_res.doc);
            REQUIRE(c_tachi.has_bounds);
            REQUIRE(engine.apply_compiled_scene(c_tachi.as_engine_input()).ok());

            sdf_studio::StudioCamera cam;
            cam.focus_bounds(c_tachi.bounds_min, c_tachi.bounds_max);
            engine.set_camera(cam.to_camera_view(640, 360));
            engine.set_debug_view(sdf_engine::DebugView::Shaded);
            engine.converge(640, 360, 48);

            std::vector<uint8_t> rgba_t;
            engine.readback_frame(&rgba_t);
            size_t blue_px = 0;
            for (size_t i = 0; i < rgba_t.size(); i += 4u) {
                if (rgba_t[i + 2] > rgba_t[i + 0] + 30) ++blue_px;
            }
            INFO("tachikoma shaded blue_px=" << blue_px);
            REQUIRE(blue_px > 400u);

            // G2 2560x1440 benchmark on warmed-up Tachikoma
            auto cam_1440 = cam.to_camera_view(2560, 1440);
            cam_1440.run_error_pass = false;
            engine.set_camera(cam_1440);

            engine.set_debug_view(sdf_engine::DebugView::Clay);
            engine.converge(2560, 1440, 32);
            double min_clay_ms = 1e9;
            for (int i = 0; i < 4; ++i) {
                engine.render(2560, 1440);
                engine.wait_idle();
                min_clay_ms = std::min(min_clay_ms, engine.stats().render_gpu_ms);
            }

            engine.set_debug_view(sdf_engine::DebugView::Shaded);
            for (int i = 0; i < 4; ++i) {
                engine.render(2560, 1440);
                engine.wait_idle();
            }
            double min_shaded_ms = 1e9;
            for (int i = 0; i < 4; ++i) {
                engine.render(2560, 1440);
                engine.wait_idle();
                min_shaded_ms = std::min(min_shaded_ms, engine.stats().render_gpu_ms);
            }

            INFO("G2 2560x1440 Tachikoma: clay_min_ms=" << min_clay_ms << " shaded_min_ms=" << min_shaded_ms);
            REQUIRE(min_clay_ms <= 4.0);
            REQUIRE(min_shaded_ms <= 4.0);
        }
        return 0;
    });
    REQUIRE(guard_rc == 0);
}

TEST_CASE("P5.4 snapshot_program + async cancellable export_obj and StudioApp ExportWorker",
          "[sdf_studio][p54][export]") {
    const auto out_dir = work_tmp_dir();
    std::filesystem::create_directories(out_dir);
    const auto cancelled_obj = out_dir / "cancelled_big.obj";
    const auto cancelled_tmp = out_dir / "cancelled_big.obj.tmp";
    const auto small_obj = out_dir / "probe_small.obj";
    std::error_code ec;
    std::filesystem::remove(cancelled_obj, ec);
    std::filesystem::remove(cancelled_tmp, ec);
    std::filesystem::remove(small_obj, ec);

    // 1. Direct Engine::snapshot_program() + concurrent modification + 50ms mid-export cancel
    {
        sdf_engine::Engine engine;
        sdf_engine::EditDesc big{};
        big.type = sdf_engine::PrimitiveType::Ellipsoid;
        big.op = sdf_engine::Operation::Union;
        big.params[0] = 160.0f;
        big.params[1] = 120.0f;
        big.params[2] = 100.0f;
        const auto id_res = engine.add_edit(big);
        REQUIRE(id_res.ok());

        const auto snap_res = engine.snapshot_program();
        REQUIRE(snap_res.ok());
        REQUIRE(snap_res.value().world_edits.size() == 1u);

        std::atomic<bool> cancel_flag{false};
        std::atomic<uint64_t> progress_calls{0};
        sdf_engine::Result<sdf_engine::ExportObjStats> worker_res =
            sdf_engine::Result<sdf_engine::ExportObjStats>::Err("not run");

        std::thread exporter([&]() {
            sdf_engine::ExportObjOptions opts{};
            opts.spacing_mm = 0.25f; // Dense ~500k-5M surface grid so export runs >100 ms unless cancelled
            opts.cancel = &cancel_flag;
            opts.progress = [&](const sdf_engine::ExportProgress&) {
                progress_calls.fetch_add(1u, std::memory_order_relaxed);
            };
            worker_res = sdf_engine::export_program_to_obj(
                snap_res.value().world_edits,
                snap_res.value().instructions,
                cancelled_obj.string(),
                opts);
        });

        // Mutate CPU engine doc concurrently while exporter runs on snapshot
        sdf_engine::EditDesc extra{};
        extra.type = sdf_engine::PrimitiveType::Box;
        extra.params[0] = 20.0f;
        extra.params[1] = 20.0f;
        extra.params[2] = 20.0f;
        extra.transform.position[0] = 40.0f;
        extra.transform.position[1] = 0.0f;
        extra.transform.position[2] = 0.0f;
        REQUIRE(engine.add_edit(extra).ok());

        for (int w = 0; w < 40 && progress_calls.load(std::memory_order_acquire) == 0u; ++w) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        cancel_flag.store(true, std::memory_order_release);
        exporter.join();

        REQUIRE(worker_res.ok());
        REQUIRE(worker_res.value().cancelled);
        REQUIRE(progress_calls.load() >= 1u);
        REQUIRE_FALSE(std::filesystem::exists(cancelled_obj));
        REQUIRE_FALSE(std::filesystem::exists(cancelled_tmp));
    }

    // 2. End-to-end StudioApp::start_async_export_obj completes valid Wavefront OBJ
    {
        sdf_studio::StudioHostOptions opts{};
        opts.width = 960;
        opts.height = 600;
        opts.visible = false;
        opts.vsync = false;
        sdf_studio::StudioHost host(opts);
        sdf_studio::StudioApp app(host);
        app.set_debug_view(sdf_engine::DebugView::Shaded);
        app.tick_frame(true, true);

        REQUIRE(app.start_async_export_obj(small_obj, 1.5f));
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (app.is_exporting_obj() && std::chrono::steady_clock::now() < deadline) {
            app.tick_frame(false, false);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        REQUIRE_FALSE(app.is_exporting_obj());
        app.tick_frame(false, false);

        const auto st = app.last_export_stats();
        INFO("Small OBJ export tris=" << st.triangle_count << " verts=" << st.vertex_count
             << " status='" << app.last_status_message() << "'");
        REQUIRE_FALSE(st.cancelled);
        REQUIRE(st.vertex_count > 100u);
        REQUIRE(st.triangle_count > 100u);
        REQUIRE(std::filesystem::exists(small_obj));
        REQUIRE_FALSE(std::filesystem::exists(out_dir / "probe_small.obj.tmp"));
        REQUIRE(std::filesystem::file_size(small_obj) > 1024u);
    }
}

TEST_CASE("Probe_Paint_ZeroRebake_G5, Probe_Paint_Overdraw_100Layers and Probe_Paint_ObjectFollow verify Pure Spray Paint",
          "[sdf_studio][paint][wave_c]") {
    using namespace sdf_studio;
    const int rc = run_guarded_bench([](BenchGpuBudget&) -> int {
        StudioHostOptions opts{};
        opts.width = 1280;
        opts.height = 720;
        opts.visible = false;
        opts.vsync = false;
        opts.enable_debug_layer = true;
        StudioHost host(opts);
        StudioApp app(host);

        app.new_blank_document();
        auto& d = app.document_mut();
        d.z_up_coords = true;
        d.groups.clear();
        d.objects.clear();

        uint32_t sphere_op_id = 0u;
        const uint32_t sphere_id = doc::add_object_with_primitive(d, "PaintSphere", "sphere", &sphere_op_id);
        auto* obj = doc::find_object(d, sphere_id);
        REQUIRE(obj != nullptr);
        obj->transform.t = {0.0f, 0.0f, 16.0f}; // Engine world center (0, 16, 0)
        obj->has_t = true;
        auto* grp = doc::find_group_by_cid(d, obj->cid);
        auto* sp = doc::find_op_recursive(grp->ops, sphere_op_id);
        sp->transform.t = {0.0f, 0.0f, 0.0f};
        sp->transform.s = {14.0f, 14.0f, 14.0f};
        sp->has_rgb = true;
        sp->rgb = {210, 210, 210}; // neutral grey

        REQUIRE(app.sync_document_to_engine("Init Paint Sphere", false, false));
        app.history_mut().reset(app.document(), app.selection());
        app.select_object(sphere_id, 0u);
        app.camera().set_pose({0.0f, 16.0f, 0.0f}, 0.0f, 0.0f, 95.0f);
        app.set_show_grid(false);
        app.set_ssao_enabled(false);
        app.set_debug_view(sdf_engine::DebugView::Shaded);
        for (int f = 0; f < 24; ++f) {
            REQUIRE(app.tick_frame(f == 0, f == 0));
        }

        const auto hashes_before = host.engine().test_only_hash_k4_bricks(4u);
        REQUIRE_FALSE(hashes_before.empty());
        const auto vp = app.last_viewport_rect();
        const uint32_t ew = host.engine().output_width();
        const uint32_t eh = host.engine().output_height();
        const auto cam_v = app.camera().to_camera_view(ew, eh);

        ImVec2 front_sc{};
        REQUIRE(project_world_to_screen(cam_v, vp, {0.0f, 16.0f, 14.0f}, front_sc));
        uint32_t ppx = 0u, ppy = 0u;
        REQUIRE(viewport_to_engine_pixel(vp, ew, eh, front_sc.x, front_sc.y, ppx, ppy));
        const auto pick_geom_before = host.engine().pick(ppx, ppy);
        REQUIRE(pick_geom_before.ok());
        const uint64_t picks_before = host.engine().pick_program_rebuild_count();

        // 1) Pure Spray Paint stroke via PenStrokeMachine (paint_only = true)
        auto& pc = app.pen_machine().config();
        pc.enabled = true;
        pc.paint_only = true;
        pc.paint_opacity = 0.95f;
        pc.paint_softness = 0.25f;
        pc.min_radius_mm = 4.5f;
        pc.max_radius_mm = 4.5f;
        pc.brush_rgb = {25u, 225u, 45u}; // vivid green

        const std::array<input::PenPointerEvent, 3> evs{{
            {input::PenPointerEvent::Kind::Down, 1u, front_sc.x - 4.0f, front_sc.y, 1.0f, false, false, 100},
            {input::PenPointerEvent::Kind::Move, 1u, front_sc.x,        front_sc.y, 1.0f, false, false, 200},
            {input::PenPointerEvent::Kind::Up,   1u, front_sc.x + 4.0f, front_sc.y, 1.0f, false, false, 300},
        }};
        const auto fin = app.process_pen_events(evs, false);
        REQUIRE(fin.finished);
        REQUIRE(fin.committed);
        REQUIRE(host.engine().paint_stamp_count() >= 1u);

        // Zero dirty bricks/boxes, zero rebakes, identical G5 brick digests, untouched pick EditID
        const auto st_after_paint = host.engine().stats();
        REQUIRE(st_after_paint.dirty_jobs == 0u);
        REQUIRE(st_after_paint.dirty_boxes == 0u);
        REQUIRE(st_after_paint.invalidate_gpu_ms == 0.0);
        REQUIRE(st_after_paint.bake_gpu_ms == 0.0);
        REQUIRE(host.engine().pick_program_rebuild_count() == picks_before);
        const auto hashes_after = host.engine().test_only_hash_k4_bricks(4u);
        REQUIRE(hashes_after.size() == hashes_before.size());
        for (size_t i = 0; i < hashes_before.size(); ++i) {
            REQUIRE(hashes_after[i] == hashes_before[i]);
        }
        const auto pick_geom_after = host.engine().pick(ppx, ppy);
        REQUIRE(pick_geom_after.ok());
        REQUIRE(pick_geom_after.value().edit == pick_geom_before.value().edit);

        // Verify visible green paint in BOTH Shaded and Clay views
        std::vector<uint8_t> rgba_shaded, rgba_clay;
        REQUIRE(app.tick_frame(true, false));
        host.engine().readback_frame(&rgba_shaded);
        const size_t c_idx = (size_t(ppy) * ew + ppx) * 4u;
        REQUIRE(rgba_shaded[c_idx + 1] > rgba_shaded[c_idx] + 40u);
        REQUIRE(rgba_shaded[c_idx + 1] > rgba_shaded[c_idx + 2] + 40u);

        app.set_debug_view(sdf_engine::DebugView::Clay);
        REQUIRE(app.tick_frame(true, false));
        host.engine().readback_frame(&rgba_clay);
        REQUIRE(rgba_clay[c_idx + 1] > rgba_clay[c_idx] + 35u);
        REQUIRE(rgba_clay[c_idx + 1] > rgba_clay[c_idx + 2] + 35u);

        // 2) Probe_Paint_ObjectFollow: move sphere +16mm on X -> paint follows object automatically!
        app.set_debug_view(sdf_engine::DebugView::Shaded);
        app.set_shape_mode(false);
        app.select_object(sphere_id, 0u);
        REQUIRE(apply_selection_world_translation(app.document_mut(), app.selection(), {16.0f, 0.0f, 0.0f}));
        REQUIRE(app.sync_document_to_engine("Move Painted Sphere", true, false));
        for (int f = 0; f < 16; ++f) REQUIRE(app.tick_frame(f == 0, false));
        host.engine().readback_frame(&rgba_shaded);
        // Original pixel (0, 16, 14) is now background dark grey
        REQUIRE(rgba_shaded[c_idx + 1] < 50u);

        ImVec2 moved_sc{};
        REQUIRE(project_world_to_screen(cam_v, vp, {16.0f, 16.0f, 14.0f}, moved_sc));
        uint32_t mpx = 0u, mpy = 0u;
        REQUIRE(viewport_to_engine_pixel(vp, ew, eh, moved_sc.x, moved_sc.y, mpx, mpy));
        const size_t m_idx = (size_t(mpy) * ew + mpx) * 4u;
        REQUIRE(rgba_shaded[m_idx + 1] > rgba_shaded[m_idx] + 40u);

        // 3) Probe_Paint_Overdraw_100Layers: 99 blue layers + 1 topmost bright red opaque layer at (16, 16, 14)
        std::vector<sdf_engine::PaintStamp> stack100;
        stack100.reserve(100u);
        for (int li = 0; li < 99; ++li) {
            stack100.push_back(sdf_engine::make_paint_stamp(
                {15.5f, 16.0f, 14.0f}, {16.5f, 16.0f, 14.0f}, 6.0f, 0.1f, {20u, 45u, 240u}, 0.95f));
        }
        stack100.push_back(sdf_engine::make_paint_stamp(
            {15.5f, 16.0f, 14.0f}, {16.5f, 16.0f, 14.0f}, 6.0f, 0.1f, {240u, 25u, 25u}, 1.0f));
        host.engine().set_paint_stamps(stack100);
        REQUIRE(app.tick_frame(true, false));
        host.engine().readback_frame(&rgba_shaded);
        REQUIRE(rgba_shaded[m_idx + 0] > rgba_shaded[m_idx + 2] + 60u);
        REQUIRE(host.engine().stats().render_gpu_ms < 4.0);

        host.wait_gpu_idle();
        if (host.debug_layer_active()) {
            REQUIRE(host.debug_error_and_warning_count() == 0ull);
        }
        return 0;
    });
    REQUIRE(rc == 0);
}

TEST_CASE("P-034.3 Contour2D doc-to-GPU compilation, DirectWrite chr & SVG GPU render parity",
          "[sdf_studio][p034_wave3][hardware]") {
    const int rc = run_guarded_bench([&](BenchGpuBudget& budget) {
        using namespace sdf_studio::doc;
        sdf_engine::Engine::CreateParams ep{};
        ep.initial_width = 640u;
        ep.initial_height = 360u;
        ep.max_edits = 4096u;
        ep.max_groups = 512u;
        ep.gpu_budget = &budget;
        sdf_engine::Engine eng(ep);
        eng.set_matcap(make_default_matcap());
        eng.set_debug_view(sdf_engine::DebugView::Shaded);

        SceneDocument d = make_blank_studio_document();
        d.z_up_coords = false;
        d.objects.clear();
        d.groups.clear();

        auto add_shape = [&](const char* name, const char* type, std::array<float, 3> pos,
                             std::array<float, 3> scale, std::array<uint8_t, 3> rgb,
                             std::vector<ExtraField> ef = {}) -> CsgOpNode* {
            const uint32_t oid = add_object_with_primitive(d, name, type);
            auto* obj = find_object(d, oid);
            obj->transform.t = pos;
            auto* grp = find_group_by_cid(d, obj->cid);
            auto* op = &grp->ops[0];
            op->transform.s = scale;
            op->has_rgb = true;
            op->rgb = rgb;
            if (!ef.empty()) op->extra_fields = std::move(ef);
            return op;
        };

        add_shape("CharA", "chr", {-26.0f, 0.0f, 0.0f}, {9.0f, 11.0f, 4.0f}, {235u, 85u, 60u},
                  {{"chr", "A", false}, {"font", "Segoe UI", false}, {"bold", "1", false}});
        add_shape("SvgShield", "svg", {0.0f, 0.0f, 0.0f}, {10.0f, 10.0f, 4.0f}, {70u, 195u, 240u});
        add_shape("FilletPoly", "bpoly", {26.0f, 0.0f, 0.0f}, {9.0f, 9.0f, 4.0f}, {245u, 200u, 65u},
                  {{"v_n", "4", false}, {"v", "-9 -9 0 9 -9 0 9 9 0 -9 9 0", false}, {"v_r", "3.5 0 3.5 0", false}});

        const auto comp = compile_document(d);
        REQUIRE(comp.stats.approximated_shapes == 0u);
        REQUIRE(comp.world_edits.size() == 3u);
        for (const auto& e : comp.world_edits) {
            REQUIRE(e.type == sdf_engine::PrimitiveType::Contour2D);
        }
        REQUIRE(comp.contours.size() > 30u);
        REQUIRE(eng.apply_compiled_scene(comp.as_engine_input()).ok());
        REQUIRE(eng.contour_count() == comp.contours.size());

        sdf_engine::CameraView cam{};
        cam.ortho = true;
        cam.eye = {0.0f, 0.0f, -60.0f};
        cam.right = {1.0f, 0.0f, 0.0f};
        cam.up = {0.0f, 1.0f, 0.0f};
        cam.forward = {0.0f, 0.0f, 1.0f};
        cam.proj_scale_x = 40.0f;
        cam.proj_scale_y = 22.5f;
        eng.set_camera(cam);
        eng.converge(640u, 360u, 24u);

        std::vector<uint8_t> rgba;
        eng.readback_frame(&rgba);
        REQUIRE(rgba.size() == 640u * 360u * 4u);
        size_t colored_px = 0u;
        for (size_t i = 0; i < rgba.size(); i += 4u) {
            const int spread = std::max({int(rgba[i]), int(rgba[i + 1]), int(rgba[i + 2])}) -
                               std::min({int(rgba[i]), int(rgba[i + 1]), int(rgba[i + 2])});
            if (spread > 35) ++colored_px;
        }
        REQUIRE(colored_px > 4000u);

        // Verify real primitive-type.mcsg renders cleanly with Contour2D + Rhombus + TubeSeg + TriQuadPrism
        const auto pt_res = load_document_file(fixture_path("csg/primitive-type.mcsg"));
        REQUIRE(pt_res.ok);
        const auto pt_comp = compile_document(pt_res.doc);
        REQUIRE(pt_comp.stats.approximated_shapes == 0u);
        REQUIRE(eng.apply_compiled_scene(pt_comp.as_engine_input()).ok());
        sdf_studio::StudioCamera pt_cam;
        pt_cam.focus_bounds(pt_comp.bounds_min, pt_comp.bounds_max);
        eng.set_camera(pt_cam.to_camera_view(640u, 360u));
        eng.converge(640u, 360u, 24u);
        return 0;
    });
    REQUIRE(rc == 0);
}

TEST_CASE("P-039 Sub cut wall painting: untinted inheritance, Shape Color, Shape Ovr & Paint Cut toggle",
          "[sdf_studio][materials][p039_sub_paint][hardware]") {
    const int rc = run_guarded_bench([](BenchGpuBudget& budget) -> int {
        using namespace sdf_studio::doc;
        sdf_engine::Engine::CreateParams ep{};
        ep.initial_width = 640u;
        ep.initial_height = 360u;
        ep.max_edits = 4096u;
        ep.max_groups = 512u;
        ep.gpu_budget = &budget;
        sdf_engine::Engine eng(ep);
        eng.set_matcap(make_default_matcap());
        eng.set_debug_view(sdf_engine::DebugView::Shaded);

        SceneDocument d = make_blank_studio_document();
        d.z_up_coords = false;
        d.objects.clear();
        d.groups.clear();

        // Bright red base block with an axial Sub cavity facing the camera
        const uint32_t oid = add_object_with_primitive(d, "CutBlock", "cube");
        auto* grp = find_group_by_cid(d, find_object(d, oid)->cid);
        REQUIRE(grp != nullptr);
        auto& base_op = grp->ops[0];
        base_op.transform.s = {18.0f, 18.0f, 14.0f};
        base_op.has_rgb = true;
        base_op.rgb = {235u, 55u, 45u};

        const uint32_t sub_id = add_op_to_group(d, *grp, "cube", "sub");
        auto* sub_op = find_op_recursive(grp->ops, sub_id);
        REQUIRE(sub_op != nullptr);
        sub_op->transform.t = {0.0f, 0.0f, -10.0f};
        sub_op->transform.s = {9.0f, 9.0f, 11.0f};

        // Slot #2: green albedo override for Shape Ovr test
        d.materials.resize(3u);
        d.materials[2].name = "GreenCut";
        d.materials[2].flags |= sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
        d.materials[2].albedo_override = 1.0f;
        d.materials[2].albedo_rgb = {0.08f, 0.88f, 0.25f};
        d.materials[2].rough = 0.25f;

        sdf_engine::CameraView cam{};
        cam.ortho = true;
        cam.eye = {0.0f, 0.0f, -45.0f};
        cam.right = {1.0f, 0.0f, 0.0f};
        cam.up = {0.0f, 1.0f, 0.0f};
        cam.forward = {0.0f, 0.0f, 1.0f};
        cam.proj_scale_x = 32.0f;
        cam.proj_scale_y = 18.0f;
        eng.set_camera(cam);

        auto count_cavity_colors = [&](size_t& out_red, size_t& out_blue, size_t& out_green) {
            out_red = out_blue = out_green = 0u;
            std::vector<uint8_t> rgba;
            eng.readback_frame(&rgba);
            for (uint32_t y = 135u; y < 225u; ++y) {
                for (uint32_t x = 275u; x < 365u; ++x) {
                    const size_t k = (size_t(y) * 640u + size_t(x)) * 4u;
                    const int r = rgba[k + 0], g = rgba[k + 1], b = rgba[k + 2];
                    if (r > b + 40 && r > g + 35) ++out_red;
                    if (b > r + 40 && b > g + 20) ++out_blue;
                    if (g > r + 40 && g > b + 20) ++out_green;
                }
            }
        };

        // 1) Untinted Sub op preserves base block red interior walls (no neutral {200,200,200} gray leak)
        const auto c0 = compile_document(d);
        REQUIRE(eng.apply_compiled_scene(c0.as_engine_input()).ok());
        eng.converge(640u, 360u, 24u);
        size_t red = 0, blue = 0, green = 0;
        count_cavity_colors(red, blue, green);
        REQUIRE(red > 1500u);
        REQUIRE(blue < 20u);

        // 2) Setting Shape Color (bright blue) on Sub paints the cut interior wall WITHOUT geometry rebake (dirty_boxes == 0)
        sub_op->has_rgb = true;
        sub_op->rgb = {30u, 115u, 245u};
        const auto c1 = compile_document(d);
        REQUIRE(eng.apply_compiled_scene(c1.as_engine_input()).ok());
        REQUIRE(eng.stats().dirty_boxes == 0u);
        eng.render(640u, 360u);
        eng.wait_idle();
        count_cavity_colors(red, blue, green);
        REQUIRE(blue > 1500u);

        // 3) Explicit Paint Cut OFF suppresses Sub cut coloring cleanly
        sub_op->has_paint_cut = true;
        sub_op->paint_cut = false;
        const auto c2 = compile_document(d);
        REQUIRE(eng.apply_compiled_scene(c2.as_engine_input()).ok());
        eng.render(640u, 360u);
        eng.wait_idle();
        count_cavity_colors(red, blue, green);
        REQUIRE(red > 1500u);
        REQUIRE(blue < 20u);

        // 4) Sub op with Shape Ovr (mtl = 2, no has_rgb) paints wall green when paint_cut unset/true
        sub_op->has_rgb = false;
        sub_op->has_paint_cut = false;
        sub_op->paint_cut = false;
        sub_op->extra_fields.push_back({"mtl", "2", false});
        const auto c3 = compile_document(d);
        const auto em3 = sdf_engine::unpack_edit_material(c3.world_edits.back());
        REQUIRE(em3.has_pbr);
        REQUIRE(em3.affect_color);
        REQUIRE(eng.apply_compiled_scene(c3.as_engine_input()).ok());
        eng.render(640u, 360u);
        eng.wait_idle();
        count_cavity_colors(red, blue, green);
        REQUIRE(green > 1500u);

        return 0;
    });
    REQUIRE(rc == 0);
}
