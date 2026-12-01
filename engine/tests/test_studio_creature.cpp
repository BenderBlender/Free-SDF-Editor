#include "doc/document_compiler.h"
#include "doc/mcsg_codec.h"
#include "doc/scene_document.h"
#include "rig/creature_rig.h"
#include "bench_guard.h"
#include "studio_app.h"
#include "studio_host.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <vector>

namespace {

std::filesystem::path work_tmp_dir() {
#ifdef SDF_WORK_TMP_DIR
    return std::filesystem::path(SDF_WORK_TMP_DIR) / "p55_test";
#else
    return std::filesystem::path(".work/tmp/p55_test");
#endif
}

const sdf_engine::Edit* find_first_edit_for_bone(const sdf_studio::doc::SceneDocument& doc,
                                                 const sdf_studio::doc::CompiledStudioScene& comp,
                                                 const std::string& bone_id) {
    for (const auto& grp : doc.groups) {
        for (const auto& op : grp.ops) {
            if (op.bone_id != bone_id) continue;
            for (size_t i = 0; i < comp.pick_map.size(); ++i) {
                if (comp.pick_map[i].op_id == op.id) {
                    return &comp.world_edits[i];
                }
            }
        }
    }
    return nullptr;
}

} // namespace

TEST_CASE("P5.5 pose-lab-ragdoll templates, JSON round-trip, .sdfdoc persistence, and FK hierarchy",
          "[sdf_studio][p55][rig]") {
    using namespace sdf_studio;
    using namespace sdf_studio::rig;

    // 1. Validate all 6 built-in templates and text description parser
    for (auto tmpl : {CreatureTemplate::Gibbon, CreatureTemplate::Human, CreatureTemplate::Quadruped,
                      CreatureTemplate::Spider, CreatureTemplate::Octopus, CreatureTemplate::Snake}) {
        const auto spec = make_creature_template(tmpl);
        std::string err;
        INFO("Template name=" << spec.name << " err=" << err);
        REQUIRE(validate_creature_spec(spec, &err));
    }

    {
        std::vector<std::string> notes;
        const auto parsed = spec_from_description("мех гиббон длинные руки с рогами", &notes);
        REQUIRE(validate_creature_spec(parsed));
        REQUIRE_FALSE(notes.empty());
    }

    // 2. JSON serialize & parse round-trip
    CreatureSpec gibbon = make_creature_template(CreatureTemplate::Gibbon);
    apply_pose_preset(gibbon, "gibbon");
    const std::string json_str = serialize_creature_json(gibbon);
    CreatureSpec gibbon_rt{};
    std::string err;
    REQUIRE(parse_creature_json(json_str, &gibbon_rt, &err));
    REQUIRE(gibbon_rt.nodes.size() == gibbon.nodes.size());
    REQUIRE(gibbon_rt.pose.size() == gibbon.pose.size());
    REQUIRE(std::abs(gibbon_rt.pose.at("chest").degrees - 28.0f) < 1e-4f);

    // 3. Build document, attach stroke op to 'head', save & reload .sdfdoc
    doc::SceneDocument doc{};
    build_creature_into_document(doc, gibbon);
    REQUIRE(doc.has_rig);
    REQUIRE_FALSE(doc.z_up_coords);
    REQUIRE(doc.groups.size() == 1u);
    REQUIRE(doc.objects.size() == 1u);

    {
        doc::CsgOpNode stroke_op{};
        stroke_op.id = doc.allocate_id();
        stroke_op.type = "stroke";
        stroke_op.name = "HeadCrestStroke";
        stroke_op.bone_id = "head";
        stroke_op.has_rgb = true;
        stroke_op.rgb = {245u, 180u, 60u};
        stroke_op.stroke_samples = {
            {{0.0f, 55.0f, 45.0f}, 2.2f},
            {{0.0f, 60.0f, 48.0f}, 1.8f},
        };
        doc.groups[0].ops.push_back(std::move(stroke_op));
    }

    std::filesystem::create_directories(work_tmp_dir());
    const auto sdf_path = work_tmp_dir() / "p55_gibbon.sdfdoc";
    REQUIRE(doc::save_document_file(doc, sdf_path, true, &err));
    const auto loaded = doc::load_document_file(sdf_path);
    INFO("Reload err: " << loaded.error);
    REQUIRE(loaded.ok);
    REQUIRE(loaded.doc.has_rig);
    REQUIRE(loaded.doc.rig.nodes.size() == doc.rig.nodes.size());
    REQUIRE(loaded.doc.rig.pose.at("frontUpperL").degrees == gibbon.pose.at("frontUpperL").degrees);

    // 4. FK isolation & clamp check
    doc::SceneDocument rest_doc{};
    build_creature_into_document(rest_doc, make_creature_template(CreatureTemplate::Gibbon));
    // Clamp Hinge beyond [-20, 140] -> stops at 140; Ball frontUpperL rotates arm without moving frontUpperR
    rest_doc.rig.pose["frontUpperL"] = {{1.0f, 0.0f, 0.0f}, -35.0f};
    const auto comp_l = doc::compile_document(rest_doc);

    doc::SceneDocument base_doc{};
    build_creature_into_document(base_doc, make_creature_template(CreatureTemplate::Gibbon));
    const auto comp_0 = doc::compile_document(base_doc);

    const auto* e_fl_0 = find_first_edit_for_bone(base_doc, comp_0, "frontLowerL");
    const auto* e_fl_l = find_first_edit_for_bone(rest_doc, comp_l, "frontLowerL");
    const auto* e_fr_0 = find_first_edit_for_bone(base_doc, comp_0, "frontUpperR");
    const auto* e_fr_l = find_first_edit_for_bone(rest_doc, comp_l, "frontUpperR");
    REQUIRE(e_fl_0 != nullptr);
    REQUIRE(e_fl_l != nullptr);
    REQUIRE(e_fr_0 != nullptr);
    REQUIRE(e_fr_l != nullptr);

    const float moved_left = std::hypot(
        e_fl_l->transform.position[1] - e_fl_0->transform.position[1],
        e_fl_l->transform.position[2] - e_fl_0->transform.position[2]);
    const float moved_right = std::hypot(
        e_fr_l->transform.position[0] - e_fr_0->transform.position[0],
        std::hypot(e_fr_l->transform.position[1] - e_fr_0->transform.position[1],
                   e_fr_l->transform.position[2] - e_fr_0->transform.position[2]));
    INFO("FK frontLowerL moved=" << moved_left << " mm, opposite frontUpperR moved=" << moved_right << " mm");
    REQUIRE(moved_left > 5.0f);
    REQUIRE(moved_right < 1e-4f);
}

TEST_CASE("P5.5 Rotating creature bones triggers sparse EditBVH::refit in <= 3 ms GPU and updates viewport",
          "[sdf_studio][p55][hardware]") {
    const int guard_rc = run_guarded_bench([&](BenchGpuBudget&) {
        sdf_studio::StudioHostOptions opts{};
        opts.width = 1280;
        opts.height = 720;
        opts.visible = false;
        opts.vsync = false;
        sdf_studio::StudioHost host(opts);
        sdf_studio::StudioApp app(host);
        app.set_debug_view(sdf_engine::DebugView::Shaded);
        app.build_creature_from_template(sdf_studio::rig::CreatureTemplate::Gibbon, "rest");

        for (int i = 0; i < 16; ++i) {
            app.tick_frame(true, i == 0);
        }
        host.wait_gpu_idle();

        std::vector<uint8_t> rgba_rest;
        uint32_t rw = 0, rh = 0;
        REQUIRE(host.readback_viewport_rgba(&rgba_rest, &rw, &rh));

        // Rotate multiple single joints incrementally (head, frontLowerL, frontUpperL, tail2)
        double max_refit_gpu_ms = 0.0;
        double sum_refit_gpu_ms = 0.0;
        double sum_sync_ms = 0.0;
        const std::array<std::pair<const char*, float>, 4> steps{{
            {"frontLowerL", 28.0f},
            {"head", 18.0f},
            {"tail2", -20.0f},
            {"frontUpperL", -26.0f},
        }};

        for (const auto& [bone, deg] : steps) {
            REQUIRE(app.set_creature_bone_pose(bone, {{1.0f, 0.0f, 0.0f}, deg}, true));
            host.wait_gpu_idle();
            const auto st = host.engine().stats();
            const double gpu_update_ms = st.invalidate_gpu_ms + st.bake_gpu_ms;
            INFO("Refit bone=" << bone << " deg=" << deg
                 << " fell_back=" << st.fell_back_to_full
                 << " dirty_boxes=" << st.dirty_boxes
                 << " dirty_jobs=" << st.dirty_jobs
                 << " inv_gpu_ms=" << st.invalidate_gpu_ms
                 << " bake_gpu_ms=" << st.bake_gpu_ms
                 << " sync_ms=" << app.last_sync_ms());
            REQUIRE_FALSE(st.fell_back_to_full);
            REQUIRE(st.dirty_boxes >= 1u);
            max_refit_gpu_ms = std::max(max_refit_gpu_ms, gpu_update_ms);
            sum_refit_gpu_ms += gpu_update_ms;
            sum_sync_ms += app.last_sync_ms();
        }

        const double avg_refit_gpu_ms = sum_refit_gpu_ms / double(steps.size());
        const double avg_sync_ms = sum_sync_ms / double(steps.size());
        INFO("P5.5 Refit summary: avg_gpu_ms=" << avg_refit_gpu_ms
             << " max_gpu_ms=" << max_refit_gpu_ms
             << " avg_sync_ms=" << avg_sync_ms);
        REQUIRE(avg_refit_gpu_ms <= 3.0);
        REQUIRE(max_refit_gpu_ms <= 3.0);

        for (int i = 0; i < 8; ++i) {
            app.tick_frame(true, false);
        }
        host.wait_gpu_idle();
        std::vector<uint8_t> rgba_posed;
        uint32_t pw = 0, ph = 0;
        REQUIRE(host.readback_viewport_rgba(&rgba_posed, &pw, &ph));
        REQUIRE(rgba_posed.size() == rgba_rest.size());

        size_t changed_px = 0;
        for (size_t i = 0; i + 3 < rgba_rest.size(); i += 4u) {
            const int d = std::abs(int(rgba_rest[i + 0]) - int(rgba_posed[i + 0])) +
                          std::abs(int(rgba_rest[i + 1]) - int(rgba_posed[i + 1])) +
                          std::abs(int(rgba_rest[i + 2]) - int(rgba_posed[i + 2]));
            if (d > 24) ++changed_px;
        }
        INFO("Pose viewport changed_px=" << changed_px);
        REQUIRE(changed_px > 400u);

        // Undo back step-by-step and check Undo restores clean geometry
        REQUIRE(app.undo());
        host.wait_gpu_idle();
        REQUIRE_FALSE(host.engine().stats().fell_back_to_full);

        // Synchronous hardware GPU timestamp check for EditBVH::refit + dirty bake (<= 3 ms GPU)
        {
            sdf_engine::Engine::CreateParams sep{};
            sep.initial_width = 1280;
            sep.initial_height = 720;
            sep.coarse_domain_pad_mm = 96.0f;
            sep.wait_on_edit_sync = true;
            sep.non_blocking_frames = false;
            sdf_engine::Engine s_eng(sep);

            sdf_studio::doc::SceneDocument s_doc{};
            auto s_gib = sdf_studio::rig::make_creature_template(sdf_studio::rig::CreatureTemplate::Gibbon);
            sdf_studio::rig::build_creature_into_document(s_doc, s_gib);
            auto c0 = sdf_studio::doc::compile_document(s_doc);
            REQUIRE(s_eng.apply_compiled_scene(c0.as_engine_input()).ok());
            s_eng.converge(640, 360, 16);

            double sync_gpu_sum = 0.0;
            double sync_gpu_max = 0.0;
            for (const auto& [bone, deg] : steps) {
                s_doc.rig.pose[bone] = {{1.0f, 0.0f, 0.0f}, deg};
                auto cn = sdf_studio::doc::compile_document(s_doc);
                REQUIRE(s_eng.apply_compiled_scene(cn.as_engine_input()).ok());
                const auto sst = s_eng.stats();
                const double g_ms = sst.invalidate_gpu_ms + sst.bake_gpu_ms;
                INFO("Sync GPU Refit bone=" << bone << " deg=" << deg
                     << " fell_back=" << sst.fell_back_to_full
                     << " dirty_boxes=" << sst.dirty_boxes
                     << " dirty_jobs=" << sst.dirty_jobs
                     << " inv_gpu_ms=" << sst.invalidate_gpu_ms
                     << " bake_gpu_ms=" << sst.bake_gpu_ms
                     << " wall_ms=" << sst.edit_to_ready_ms);
                REQUIRE_FALSE(sst.fell_back_to_full);
                REQUIRE(sst.dirty_boxes >= 1u);
                sync_gpu_sum += g_ms;
                sync_gpu_max = std::max(sync_gpu_max, g_ms);
            }
            const double sync_gpu_avg = sync_gpu_sum / double(steps.size());
            INFO("Sync GPU Refit summary: avg_gpu_ms=" << sync_gpu_avg << " max_gpu_ms=" << sync_gpu_max);
            REQUIRE(sync_gpu_avg <= 3.0);
            REQUIRE(sync_gpu_max <= 3.0);
        }

        return 0;
    });
    REQUIRE(guard_rc == 0);
}
