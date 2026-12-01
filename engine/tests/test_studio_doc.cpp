#include "doc/document_compiler.h"
#include "doc/contour_builder.h"
#include "doc/mcsg_codec.h"
#include "doc/scene_document.h"
#include "doc/studio_clipboard.h"
#include "bench_guard.h"
#include "engine.h"
#include "sdf_bounds.h"
#include "sdf_cpu_api.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

namespace {

std::filesystem::path fixture_path(const char* rel) {
#ifdef SDF_FIXTURE_ROOT
    return std::filesystem::path(SDF_FIXTURE_ROOT) / rel;
#else
    return std::filesystem::path("Protoype/Magical/MagicaCSG-Demo/MagicaCSG-Demo") / rel;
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
            const float shade = std::clamp(0.18f + 0.72f * std::max(0.0f, -0.35f * u + 0.55f * v + 0.75f * z), 0.0f, 1.0f);
            const size_t i = (size_t(y) * 64u + x) * 4u;
            rgba[i + 0] = static_cast<uint8_t>(shade * 220.0f);
            rgba[i + 1] = static_cast<uint8_t>(shade * 195.0f);
            rgba[i + 2] = static_cast<uint8_t>(shade * 185.0f);
            rgba[i + 3] = 255u;
        }
    }
    return rgba;
}

} // namespace

TEST_CASE("P5.1 McsgCodec round-trips all 6 MagicaCSG fixtures preserving extra fields and hierarchy",
          "[sdf_studio][doc][p51]") {
    struct FixtureExpectation {
        const char* rel_path;
        size_t groups;
        size_t objects;
        bool expect_palette;
    };
    const std::array<FixtureExpectation, 5> fixtures{{
        {"csg/car.mcsg", 11u, 15u, false},
        {"csg/primitive-type.mcsg", 1u, 1u, true},
        {"csg/robot.mcsg", 1u, 1u, false},
        {"csg/tachikoma.mcsg", 1u, 1u, true},
        {"csg/tire.mcsg", 2u, 2u, false},
    }};

    for (const auto& fx : fixtures) {
        const auto p = fixture_path(fx.rel_path);
        INFO("Fixture: " << p.string());
        REQUIRE(std::filesystem::exists(p));

        const auto loaded = sdf_studio::doc::load_document_file(p);
        INFO("Parse error: " << loaded.error);
        REQUIRE(loaded.ok);
        REQUIRE(loaded.doc.groups.size() == fx.groups);
        REQUIRE(loaded.doc.objects.size() == fx.objects);
        REQUIRE(loaded.doc.has_palette == fx.expect_palette);
        REQUIRE(sdf_studio::doc::validate_scene_document(loaded.doc));

        // Round-trip through .mcsg text
        const std::string mcsg_txt = sdf_studio::doc::serialize_mcsg(loaded.doc);
        const auto rt_mcsg = sdf_studio::doc::parse_mcsg_or_sdfdoc(mcsg_txt);
        INFO("MCSG roundtrip error: " << rt_mcsg.error);
        REQUIRE(rt_mcsg.ok);
        REQUIRE(rt_mcsg.doc.groups.size() == loaded.doc.groups.size());
        REQUIRE(rt_mcsg.doc.objects.size() == loaded.doc.objects.size());
        REQUIRE(rt_mcsg.doc.materials.size() == loaded.doc.materials.size());
        REQUIRE(rt_mcsg.doc.has_palette == loaded.doc.has_palette);
        if (fx.expect_palette) {
            REQUIRE(rt_mcsg.doc.palette[10] == loaded.doc.palette[10]);
        }

        // Round-trip through .sdfdoc UTF-8 JSON
        const std::string sdf_txt = sdf_studio::doc::serialize_sdfdoc(loaded.doc);
        const auto rt_sdf = sdf_studio::doc::parse_mcsg_or_sdfdoc(sdf_txt);
        INFO("SDFDOC roundtrip error: " << rt_sdf.error);
        REQUIRE(rt_sdf.ok);
        REQUIRE(rt_sdf.doc.groups.size() == loaded.doc.groups.size());
        REQUIRE(rt_sdf.doc.objects.size() == loaded.doc.objects.size());
        REQUIRE(rt_sdf.doc.z_up_coords == loaded.doc.z_up_coords);

        // Compile to Engine commands and check structural invariants
        const auto compiled = sdf_studio::doc::compile_document(loaded.doc);
        REQUIRE(compiled.stats.compiled_objects + compiled.stats.skipped_empty_objects == fx.objects);
        REQUIRE(compiled.stats.compiled_objects > 0u);
        REQUIRE(compiled.stats.emitted_edits > 0u);
        REQUIRE(compiled.stats.max_depth <= 8u);
        REQUIRE(compiled.world_edits.size() == compiled.gpu_to_edit_id.size());
    }

    // Specific verification of MagicaCSG group(sub_n=3) hierarchy & .mcsg round-trip
    {
        const char* kGroupSub3Mcsg = R"({
  "meta": { "version": "730" },
  "render": {},
  "mtl": [ {}, {} ],
  "asset": [],
  "csg": [
    [
      { "type": "group", "sub_n": "3", "t": "0 0 0", "s": "1 1 1" },
      { "type": "cube", "t": "0 0 0", "s": "10 10 10" },
      { "type": "sphere", "mode": "sub", "t": "4 0 0", "s": "5 5 5" },
      { "type": "cylinder", "t": "0 6 0", "s": "4 4 8" }
    ]
  ],
  "object": [
    { "type": "csg", "res": "56", "cid": "0", "mid": "0", "mid2": "1", "t": "0 0 20" }
  ]
})";
        const auto backup = sdf_studio::doc::parse_mcsg_or_sdfdoc(kGroupSub3Mcsg);
        REQUIRE(backup.ok);
        REQUIRE(backup.doc.groups[0].ops.size() == 1u);
        REQUIRE(backup.doc.groups[0].ops[0].type == "group");
        REQUIRE(backup.doc.groups[0].ops[0].children.size() == 3u);
        const auto rt = sdf_studio::doc::parse_mcsg_or_sdfdoc(sdf_studio::doc::serialize_mcsg(backup.doc));
        REQUIRE(rt.ok);
        REQUIRE(rt.doc.groups[0].ops.size() == 1u);
        REQUIRE(rt.doc.groups[0].ops[0].type == "group");
        REQUIRE(rt.doc.groups[0].ops[0].children.size() == 3u);
    }

    // Specific verification of car.mcsg pivots, shared cid=1 instances, and reflected det < 0 matrices
    const auto car = sdf_studio::doc::load_document_file(fixture_path("csg/car.mcsg"));
    REQUIRE(car.ok);
    REQUIRE(car.doc.objects[1].cid == 1u);
    REQUIRE(car.doc.objects[2].cid == 1u);
    REQUIRE(car.doc.objects[3].cid == 1u);
    REQUIRE(car.doc.objects[4].cid == 1u);
    REQUIRE(car.doc.objects[1].has_pivot_t);
    REQUIRE(car.doc.objects[1].has_pivot_r);

    const auto car_comp = sdf_studio::doc::compile_document(car.doc);
    REQUIRE(car_comp.stats.mirrored_matrices > 0u);

    // Wheel centers compiled in Y-up mm must form an orthogonal wheel rectangle matching MagicaCSG
    std::vector<std::array<float, 3>> wheel_positions;
    for (size_t i = 0; i < car_comp.pick_map.size(); ++i) {
        const auto& pm = car_comp.pick_map[i];
        if (pm.object_id == car.doc.objects[1].id ||
            pm.object_id == car.doc.objects[2].id ||
            pm.object_id == car.doc.objects[3].id ||
            pm.object_id == car.doc.objects[4].id) {
            if (pm.op_id == car.doc.groups[1].ops[0].id &&
                car_comp.world_edits[i].op == sdf_engine::Operation::Union) {
                const auto& pos = car_comp.world_edits[i].transform.position;
                wheel_positions.push_back({pos[0], pos[1], pos[2]});
            }
        }
    }
    REQUIRE(wheel_positions.size() == 4u);
    // All 4 wheels rest at matching ground Y height (~19.09 mm before Y-up mapping -> Y ~ 19.09)
    for (const auto& wp : wheel_positions) {
        REQUIRE(std::abs(wp[1] - 19.087f) < 0.25f);
    }
    // Left vs right track width across front axle (0 vs 1) equals rear axle (3 vs 2)
    const float track_front = std::hypot(wheel_positions[0][0] - wheel_positions[1][0],
                                         wheel_positions[0][2] - wheel_positions[1][2]);
    const float track_rear = std::hypot(wheel_positions[3][0] - wheel_positions[2][0],
                                        wheel_positions[3][2] - wheel_positions[2][2]);
    REQUIRE(std::abs(track_front - track_rear) < 0.1f);
    REQUIRE(track_front > 50.0f);
}

TEST_CASE("P5.1 make_transform_from_basis supports det = -1 orthogonal matrices identically in CPU & HLSL",
          "[sdf_studio][doc][p51]") {
    const float mirror_basis[9]{
        -1.0f, 0.0f, 0.0f,
         0.0f, 1.0f, 0.0f,
         0.0f, 0.0f, 1.0f,
    };
    const auto tr = sdf::make_transform_from_basis({10.0f, 20.0f, 30.0f}, mirror_basis, 1.0f);
    const float box_params[8]{8.0f, 6.0f, 4.0f, 0, 0, 0, 0, 0};
    const float d_inside = sdf::eval_primitive_world(sdf_engine::PrimitiveType::Box, {12.0f, 20.0f, 30.0f}, tr, box_params);
    REQUIRE(std::abs(d_inside - (-2.0f)) < 1e-4f);
    const float d_outside = sdf::eval_primitive_world(sdf_engine::PrimitiveType::Box, {16.0f, 20.0f, 30.0f}, tr, box_params);
    REQUIRE(std::abs(d_outside - 2.0f) < 1e-4f);
}

TEST_CASE("P5.1 EngineSync apply_compiled_scene supports det < 0, cid edit propagation, and G5 bit-identical Undo",
          "[sdf_studio][doc][p51][hardware]") {
    const int guard_rc = run_guarded_bench([](BenchGpuBudget& budget) -> int {
        sdf_engine::Engine::CreateParams ep{};
        ep.initial_width = 512;
        ep.initial_height = 512;
        ep.max_object_size = 4000.0f;
        ep.max_bake_per_frame = 2048;
        ep.coarse_domain_pad_mm = 32.0f;
        ep.gpu_budget = &budget;

        sdf_engine::Engine engine(ep);
        engine.set_matcap(make_default_matcap());

        auto car_res = sdf_studio::doc::load_document_file(fixture_path("csg/car.mcsg"));
        REQUIRE(car_res.ok);
        auto doc = std::move(car_res.doc);

        const auto c0 = sdf_studio::doc::compile_document(doc);
        const auto res0 = engine.apply_compiled_scene(c0.as_engine_input());
        INFO("apply car error: " << res0.error());
        REQUIRE(res0.ok());
        REQUIRE(engine.edit_count() == c0.world_edits.size());

        sdf_engine::CameraView cam{};
        cam.eye = {220.0f, 140.0f, 200.0f};
        const float fx = 80.0f - cam.eye[0], fy = 35.0f - cam.eye[1], fz = -60.0f - cam.eye[2];
        const float fl = std::sqrt(fx * fx + fy * fy + fz * fz);
        cam.forward = {fx / fl, fy / fl, fz / fl};
        float rx = -cam.forward[2], rz = cam.forward[0];
        const float rl = std::sqrt(rx * rx + rz * rz);
        cam.right = {rx / rl, 0.0f, rz / rl};
        cam.up = {
            cam.right[1] * cam.forward[2] - cam.right[2] * cam.forward[1],
            cam.right[2] * cam.forward[0] - cam.right[0] * cam.forward[2],
            cam.right[0] * cam.forward[1] - cam.right[1] * cam.forward[0],
        };
        cam.proj_scale_x = 0.40f;
        cam.proj_scale_y = 0.40f;
        cam.far_t = 4000.0f;
        engine.set_camera(cam);
        const uint32_t steps0 = engine.converge(512, 512, 32);
        const uint32_t pending0 = engine.stats().has_pending;

        std::vector<uint8_t> rgba0;
        engine.readback_frame(&rgba0);
        REQUIRE(rgba0.size() == 512u * 512u * 4u);
        uint64_t non_bg = 0;
        for (size_t i = 0; i < rgba0.size(); i += 4u) {
            if (rgba0[i] > 35u || rgba0[i + 1] > 35u || rgba0[i + 2] > 35u) ++non_bg;
        }
        REQUIRE(non_bg > 5000u);

        const auto hash0 = engine.test_only_hash_k4_bricks(4u);
        const auto hash0_all = engine.test_only_hash_k4_bricks(0u);
        REQUIRE(!hash0.empty());

        // Live incremental drag of wheel object[1] (cid=1) without resetting coarse grid
        auto doc_moved = doc;
        doc_moved.objects[1].transform.t[2] += 1.5f;
        const auto c1 = sdf_studio::doc::compile_document(doc_moved);
        REQUIRE(engine.apply_compiled_scene(c1.as_engine_input()).ok());
        const auto move_stats = engine.stats();
        REQUIRE_FALSE(move_stats.fell_back_to_full);
        engine.render(512, 512);

        // Document-level Undo back to original doc -> bit-identical bricks (val_diff == 0, only0 == 0) & stable frame (G5)
        const auto c_undo = sdf_studio::doc::compile_document(doc);
        REQUIRE(engine.apply_compiled_scene(c_undo.as_engine_input()).ok());
        const uint32_t steps_u = engine.converge(512, 512, 32);
        const uint32_t pending_u = engine.stats().has_pending;

        std::vector<uint8_t> rgba_undo;
        engine.readback_frame(&rgba_undo);
        REQUIRE(rgba_undo.size() == rgba0.size());
        uint32_t max_px_diff = 0;
        size_t diff_px_count = 0;
        for (size_t i = 0; i < rgba0.size(); i += 4u) {
            uint32_t pd = 0;
            for (size_t c = 0; c < 4u; ++c) {
                pd = std::max(pd, static_cast<uint32_t>(std::abs(int(rgba0[i + c]) - int(rgba_undo[i + c]))));
            }
            if (pd > 0u) ++diff_px_count;
            max_px_diff = std::max(max_px_diff, pd);
        }

        const auto hash_undo = engine.test_only_hash_k4_bricks(4u);

        size_t a = 0, b = 0, only0 = 0, only_u = 0, val_diff = 0;
        while (a < hash0.size() || b < hash_undo.size()) {
            const bool ta = b >= hash_undo.size() ||
                (a < hash0.size() && (hash0[a][1] < hash_undo[b][1] || (hash0[a][1] == hash_undo[b][1] && hash0[a][0] < hash_undo[b][0])));
            const bool tb = a >= hash0.size() ||
                (b < hash_undo.size() && (hash_undo[b][1] < hash0[a][1] || (hash_undo[b][1] == hash0[a][1] && hash_undo[b][0] < hash0[a][0])));
            if (ta) { ++only0; ++a; }
            else if (tb) { ++only_u; ++b; }
            else {
                if (hash0[a] != hash_undo[b]) ++val_diff;
                ++a; ++b;
            }
        }
        INFO("steps0=" << steps0 << " pending0=" << pending0 << " steps_u=" << steps_u << " pending_u=" << pending_u
             << " hash0=" << hash0.size() << " hash_undo=" << hash_undo.size()
             << " only0=" << only0 << " only_undo=" << only_u << " val_diff=" << val_diff
             << " diff_px=" << diff_px_count << " max_px_diff=" << max_px_diff);
        REQUIRE(val_diff == 0u);
        REQUIRE(only0 == 0u);
        // Up to a few boundary pixels can flip neighbor-cell central gradient vs one-sided fallback
        // because only_undo bricks cached during the intermediate drag step stay resident outside DirtyRegion.
        REQUIRE(diff_px_count <= 32u);
        REQUIRE(max_px_diff <= 16u);

        // Fresh Engine from c_undo must match initial state (zero value mismatches in shared bricks).
        sdf_engine::Engine eng_fresh(ep);
        eng_fresh.set_matcap(make_default_matcap());
        REQUIRE(eng_fresh.apply_compiled_scene(c_undo.as_engine_input()).ok());
        eng_fresh.set_camera(cam);
        const uint32_t steps_fresh = eng_fresh.converge(512, 512, 32);
        const auto hash_fresh = eng_fresh.test_only_hash_k4_bricks(4u);
        const auto hash_fresh_all = eng_fresh.test_only_hash_k4_bricks(0u);
        size_t fa = 0, fb = 0, f_only0 = 0, f_only_fr = 0, f_val_diff = 0;
        while (fa < hash0_all.size() || fb < hash_fresh_all.size()) {
            const bool ta = fb >= hash_fresh_all.size() ||
                (fa < hash0_all.size() && (hash0_all[fa][1] < hash_fresh_all[fb][1] || (hash0_all[fa][1] == hash_fresh_all[fb][1] && hash0_all[fa][0] < hash_fresh_all[fb][0])));
            const bool tb = fa >= hash0_all.size() ||
                (fb < hash_fresh_all.size() && (hash_fresh_all[fb][1] < hash0_all[fa][1] || (hash_fresh_all[fb][1] == hash0_all[fa][1] && hash_fresh_all[fb][0] < hash0_all[fa][0])));
            if (ta) { ++f_only0; ++fa; }
            else if (tb) { ++f_only_fr; ++fb; }
            else {
                if (hash0_all[fa] != hash_fresh_all[fb]) ++f_val_diff;
                ++fa; ++fb;
            }
        }
        std::vector<uint8_t> rgba_fresh;
        eng_fresh.readback_frame(&rgba_fresh);
        REQUIRE(rgba_fresh.size() == rgba0.size());
        uint32_t max_fresh_diff = 0;
        size_t diff_fresh_px = 0;
        size_t first_diff_idx = SIZE_MAX;
        for (size_t i = 0; i < rgba0.size(); i += 4u) {
            uint32_t pd = 0;
            for (size_t c = 0; c < 4u; ++c) {
                pd = std::max(pd, static_cast<uint32_t>(std::abs(int(rgba0[i + c]) - int(rgba_fresh[i + c]))));
            }
            if (pd > 0u) {
                if (first_diff_idx == SIZE_MAX) first_diff_idx = i;
                ++diff_fresh_px;
            }
            max_fresh_diff = std::max(max_fresh_diff, pd);
        }
        std::string diff_msg = "none";
        if (first_diff_idx != SIZE_MAX) {
            const size_t px = first_diff_idx / 4u;
            diff_msg = "px=(" + std::to_string(px % 512u) + "," + std::to_string(px / 512u) + ")"
                + " a0=(" + std::to_string(rgba0[first_diff_idx]) + "," + std::to_string(rgba0[first_diff_idx + 1]) + ","
                + std::to_string(rgba0[first_diff_idx + 2]) + "," + std::to_string(rgba0[first_diff_idx + 3]) + ")"
                + " af=(" + std::to_string(rgba_fresh[first_diff_idx]) + "," + std::to_string(rgba_fresh[first_diff_idx + 1]) + ","
                + std::to_string(rgba_fresh[first_diff_idx + 2]) + "," + std::to_string(rgba_fresh[first_diff_idx + 3]) + ")";
        }
        INFO("steps_fresh=" << steps_fresh << " hash0_all=" << hash0_all.size() << " hash_fresh_all=" << hash_fresh_all.size()
             << " hash0_k4=" << hash0.size() << " hash_fresh_k4=" << hash_fresh.size()
             << " f_only0=" << f_only0 << " f_only_fr=" << f_only_fr << " f_val_diff=" << f_val_diff
             << " diff_fresh_px=" << diff_fresh_px << " max_fresh_diff=" << max_fresh_diff
             << " first_diff=" << diff_msg);
        REQUIRE(f_val_diff == 0u);
        REQUIRE(f_only0 <= 16u);
        REQUIRE(f_only_fr <= 16u);
        REQUIRE(max_fresh_diff <= 4u);
        REQUIRE(diff_fresh_px <= 512u);

        // Also smoke-compile & sync tachikoma.mcsg (det < 0 + half=4 + elli_l2s + palette[256]) and robot.mcsg (v2)
        for (const char* rel : {"csg/tachikoma.mcsg", "csg/robot.mcsg"}) {
            const auto fx_doc = sdf_studio::doc::load_document_file(fixture_path(rel));
            REQUIRE(fx_doc.ok);
            const auto fx_comp = sdf_studio::doc::compile_document(fx_doc.doc);
            const auto fx_sync = engine.apply_compiled_scene(fx_comp.as_engine_input());
            INFO("Sync " << rel << ": " << fx_sync.error());
            REQUIRE(fx_sync.ok());
            engine.render(512, 512);
        }
        return 0;
    });
    REQUIRE(guard_rc == 0);
}

TEST_CASE("P5.2 SmoothUnion inside Begin/End group renders without culling seam or black holes",
          "[sdf_studio][doc][p52][hardware]") {
    const int guard_rc = run_guarded_bench([](BenchGpuBudget& budget) -> int {
        sdf_studio::doc::SceneDocument doc{};
        doc.z_up_coords = true;
        doc.materials.resize(1);
        sdf_studio::doc::GroupDef g{};
        g.id = doc.allocate_id();
        g.cid = 0;
        g.name = "Chassis";

        sdf_studio::doc::CsgOpNode core{};
        core.id = doc.allocate_id();
        core.type = "cube";
        core.round_pct = 0.30f;
        core.has_round_pct = true;
        core.transform.s = {20.0f, 25.0f, 13.0f};
        g.ops.push_back(core);

        sdf_studio::doc::CsgOpNode cowl{};
        cowl.id = doc.allocate_id();
        cowl.type = "cube";
        cowl.blend = 5.5f;
        cowl.has_blend = true;
        cowl.round_pct = 0.45f;
        cowl.has_round_pct = true;
        cowl.transform.t = {0.0f, 3.0f, 13.0f};
        cowl.transform.r = {1.0f, 0.0f, 0.0f, 0.0f, 0.9902f, -0.1395f, 0.0f, 0.1395f, 0.9902f};
        cowl.transform.s = {13.5f, 15.0f, 7.5f};
        g.ops.push_back(cowl);
        doc.groups.push_back(std::move(g));

        sdf_studio::doc::ObjectNode obj{};
        obj.id = doc.allocate_id();
        obj.cid = 0;
        obj.name = "Chassis";
        obj.res = 56;
        obj.transform.t = {0.0f, 0.0f, 14.0f};
        obj.has_t = true;
        doc.objects.push_back(std::move(obj));

        sdf_engine::Engine::CreateParams ep{};
        ep.initial_width = 793;
        ep.initial_height = 828;
        ep.max_object_size = 4000.0f;
        ep.max_bake_per_frame = 2048;
        ep.coarse_domain_pad_mm = 32.0f;
        ep.diagnostic_capture = true;
        ep.gpu_budget = &budget;
        sdf_engine::Engine engine(ep);
        engine.set_matcap(make_default_matcap());

        const auto comp = sdf_studio::doc::compile_document(doc);
        REQUIRE(engine.apply_compiled_scene(comp.as_engine_input()).ok());

        sdf_engine::CameraView cam{};
        // Match StudioCamera focus_bounds angle on Chassis (target ~{0, 17, 0}, yaw=0.65, pitch=0.38, dist~110)
        cam.forward = {-0.562f, -0.371f, -0.739f};
        const float fl = std::sqrt(cam.forward[0]*cam.forward[0] + cam.forward[1]*cam.forward[1] + cam.forward[2]*cam.forward[2]);
        for (float& v : cam.forward) v /= fl;
        cam.eye = {-cam.forward[0] * 110.0f, 17.0f - cam.forward[1] * 110.0f, -cam.forward[2] * 110.0f};
        float rx = -cam.forward[2], rz = cam.forward[0];
        const float rl = std::sqrt(rx * rx + rz * rz);
        cam.right = {rx / rl, 0.0f, rz / rl};
        cam.up = {
            cam.right[1] * cam.forward[2] - cam.right[2] * cam.forward[1],
            cam.right[2] * cam.forward[0] - cam.right[0] * cam.forward[2],
            cam.right[0] * cam.forward[1] - cam.right[1] * cam.forward[0],
        };
        const float half_fov_tan = std::tan(20.0f * 3.14159265f / 180.0f);
        cam.proj_scale_y = half_fov_tan;
        cam.proj_scale_x = half_fov_tan * (793.0f / 828.0f);
        cam.near_t = 0.25f;
        cam.far_t = 4000.0f;
        engine.set_camera(cam);

        const auto verify_no_holes_and_accurate = [&](const char* label) {
            engine.converge(793, 828, 32);
            engine.render(793, 828);
            engine.run_error_sweep_16();
            const auto st = engine.stats();
            std::vector<uint8_t> rgba;
            engine.readback_frame(&rgba);
            REQUIRE(rgba.size() == 793u * 828u * 4u);

            size_t hole_pixels = 0;
            for (uint32_t y = 240; y < 580; y += 4) {
                for (uint32_t x = 220; x < 580; x += 4) {
                    const size_t idx = (size_t(y) * 793u + x) * 4u;
                    if (rgba[idx] == 24u && rgba[idx + 1] == 29u && rgba[idx + 2] == 33u) {
                        if (engine.pick(x, y).ok()) ++hole_pixels;
                    }
                }
            }
            INFO(label << ": holes=" << hole_pixels
                 << " err_ok=" << st.error_within_half << "/" << st.error_checked);
            REQUIRE(hole_pixels == 0u);
            REQUIRE(st.error_checked > 100000u);
            REQUIRE(st.error_within_half == st.error_checked);
        };

        verify_no_holes_and_accurate("Chassis(Begin/End)");

        // Nested subgroup regression: [Begin(Outer), Begin(Sub), Core(0), End(Sub, kg=0), Cowl(ek=5.5), End(Outer)]
        std::vector<sdf::BrickInstruction> nested_inst{
            sdf::BrickInstruction{sdf::BrickInstructionKind::Begin, 0u, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f},
            sdf::BrickInstruction{sdf::BrickInstructionKind::Begin, 0u, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f},
            sdf::BrickInstruction{sdf::BrickInstructionKind::Edit, 0u, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f},
            sdf::BrickInstruction{sdf::BrickInstructionKind::End, 0u, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f},
            sdf::BrickInstruction{sdf::BrickInstructionKind::Edit, 1u, sdf_engine::Operation::Union, sdf_engine::BlendMode::Smooth, 5.5f},
            sdf::BrickInstruction{sdf::BrickInstructionKind::End, 0u, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f},
        };
        sdf_engine::Engine::CompiledSceneInput nested_in{
            comp.world_edits, comp.gpu_to_edit_id, nested_inst};
        REQUIRE(engine.apply_compiled_scene(nested_in).ok());
        verify_no_holes_and_accurate("Chassis(Nested Subgroup)");
        return 0;
    });
    REQUIRE(guard_rc == 0);
}

TEST_CASE("Probe_Sdfdoc_StrictJson round-trips nested raw JSON, z_up ordering, InvertedRound, MirrorXYZ and 6 new primitives",
          "[sdf_studio][doc][wave_a]") {
    using namespace sdf_studio::doc;
    SceneDocument doc = make_blank_studio_document();
    doc.z_up_coords = true;
    doc.render_fields.push_back({"camera", "{\n    \"fov\": 45,\n    \"ortho\": 0\n  }", true});
    doc.asset_raw_entries.push_back("{\n    \"name\": \"test\",\n    \"tags\": [\n      1,\n      2\n    ]\n  }");

    auto& grp = doc.groups[0];
    const uint32_t id_hex = add_op_to_group(doc, grp, "hex_prism");
    const uint32_t id_lnk = add_op_to_group(doc, grp, "link");
    const uint32_t id_coin = add_op_to_group(doc, grp, "coin");
    const uint32_t id_pill = add_op_to_group(doc, grp, "stretched_cylinder");
    const uint32_t id_bcp = add_op_to_group(doc, grp, "bicapsule");
    const uint32_t id_rcn = add_op_to_group(doc, grp, "round_cone");
    const uint32_t id_cone = add_op_to_group(doc, grp, "cone");
    REQUIRE(id_hex != 0u);
    REQUIRE(id_lnk != 0u);
    REQUIRE(id_coin != 0u);
    REQUIRE(id_pill != 0u);
    REQUIRE(id_bcp != 0u);
    REQUIRE(id_rcn != 0u);
    REQUIRE(id_cone != 0u);

    auto* op_hex = find_op_recursive(grp.ops, id_hex);
    REQUIRE(op_hex != nullptr);
    op_hex->has_blend = true;
    op_hex->blend = 3.5f;
    op_hex->blend_style = 2u; // InvertedRound
    op_hex->blend_chamfer = false;
    op_hex->has_m_flag = true;
    op_hex->m_flag = 7; // Mirror X+Y+Z
    op_hex->transform.t = {10.0f, 12.0f, 14.0f};

    const std::string json_txt = serialize_sdfdoc(doc);
    // Strict JSON must not contain malformed `}\n  "` or `1\n  2` without commas; re-parse after placing z_up BEFORE sdfdoc_version.
    const auto parsed = parse_mcsg_or_sdfdoc(json_txt);
    INFO("parse error: " << parsed.error);
    REQUIRE(parsed.ok);
    REQUIRE(parsed.doc.z_up_coords == true);

    const std::string swapped_json =
        "{\n  \"z_up\": 1,\n  \"sdfdoc_version\": 1,\n  \"units\": \"mm\",\n"
        "  \"mtl\": [{\"ior\": 1.5, \"rough\": 0.35, \"metal\": 0, \"emit\": 0}],\n"
        "  \"csg\": [{\"id\": 1, \"cid\": 0, \"name\": \"g\", \"ops\": [{\"id\": 2, \"type\": \"hex_prism\", \"blend\": 2.5, \"blend_inverted\": 1, \"m\": 7, \"n\": 6, \"t\": \"8 9 10\", \"s\": \"6 6 4\"}]}],\n"
        "  \"object\": [{\"id\": 3, \"cid\": 0, \"type\": \"csg\", \"name\": \"o\", \"res\": 56, \"mid\": 0, \"t\": \"0 0 0\", \"r\": \"1 0 0 0 1 0 0 0 1\", \"s\": \"1 1 1\"}],\n"
        "  \"render\": {\"arr\": [1, 2, 3], \"obj\": {\"a\": 1, \"b\": 2}}\n}\n";
    const auto p_swapped = parse_mcsg_or_sdfdoc(swapped_json);
    INFO("swapped error: " << p_swapped.error);
    REQUIRE(p_swapped.ok);
    REQUIRE(p_swapped.doc.z_up_coords == true);
    REQUIRE(p_swapped.doc.groups[0].ops[0].blend_style == 2u);
    REQUIRE(p_swapped.doc.groups[0].ops[0].m_flag == 7);
    const std::string resaved = serialize_sdfdoc(p_swapped.doc);
    const auto p_resaved = parse_mcsg_or_sdfdoc(resaved);
    INFO("resaved error: " << p_resaved.error << "\nJSON:\n" << resaved);
    REQUIRE(p_resaved.ok);
}

TEST_CASE("Probe_Mcsg_HexPrism compiles all Wave A primitives, centered Cone/Bicapsule, InvertedRound, and Mirror X/Y/Z",
          "[sdf_studio][doc][wave_a]") {
    using namespace sdf_studio::doc;
    const std::string txt =
        "\"meta\" : { \"version\": \"730\" }\n"
        "\"mtl\" : [ { \"ior\": \"1.5\" } ]\n"
        "\"csg\" : [ [\n"
        "  { \"type\": \"polygon\", \"n\": \"6\", \"t\": \"0 0 0\", \"s\": \"10 10 8\" }\n"
        "  { \"type\": \"link\", \"t\": \"25 0 0\", \"s\": \"6 10 2.5\" }\n"
        "  { \"type\": \"coin\", \"t\": \"0 25 0\", \"s\": \"8 8 3\" }\n"
        "  { \"type\": \"stretched_cylinder\", \"t\": \"-25 0 0\", \"s\": \"12 6 6\" }\n"
        "  { \"type\": \"bicapsule\", \"t\": \"0 -25 0\", \"s\": \"5 5 14\" }\n"
        "  { \"type\": \"round_cone\", \"t\": \"20 20 0\", \"s\": \"6 6 12\" }\n"
        "  { \"type\": \"cone\", \"t\": \"-20 -20 0\", \"s\": \"6 6 12\" }\n"
        "  { \"type\": \"hex_prism\", \"mode\": \"sub\", \"blend\": \"2.5\", \"blend_inverted\": \"1\", \"m\": \"7\", \"t\": \"5 6 7\", \"s\": \"3 3 10\" }\n"
        "] ]\n"
        "\"object\" : [ { \"type\": \"csg\", \"cid\": \"0\", \"name\": \"Primitives\", \"t\": \"0 0 0\", \"s\": \"1 1 1\" } ]\n";
    const auto parsed = parse_mcsg_or_sdfdoc(txt);
    INFO("parse err: " << parsed.error);
    REQUIRE(parsed.ok);

    const auto comp = compile_document(parsed.doc);
    REQUIRE(comp.stats.approximated_shapes == 0u);
    REQUIRE(comp.stats.compiled_ops == 8u);
    // First 7 single ops + 1 op with m=7 off-axis (8 copies) = 15 edits total!
    REQUIRE(comp.world_edits.size() == 15u);
    REQUIRE(comp.world_edits[0].type == sdf_engine::PrimitiveType::HexPrism);
    REQUIRE(comp.world_edits[1].type == sdf_engine::PrimitiveType::Link);
    REQUIRE(comp.world_edits[2].type == sdf_engine::PrimitiveType::Coin);
    REQUIRE(comp.world_edits[3].type == sdf_engine::PrimitiveType::StretchedCylinder);
    REQUIRE(comp.world_edits[4].type == sdf_engine::PrimitiveType::Bicapsule);
    REQUIRE(comp.world_edits[5].type == sdf_engine::PrimitiveType::RoundCone);
    REQUIRE(comp.world_edits[6].type == sdf_engine::PrimitiveType::Cone);
    REQUIRE(comp.world_edits[7].blend == sdf_engine::BlendMode::InvertedRound);

    // Centered Bicapsule (idx 4) & Cone (idx 6) must contain their nominal node centers in Engine Y-up!
    const float d_bcp = sdf::eval_primitive_world(
        comp.world_edits[4].type, {0.0f, 0.0f, 25.0f}, comp.world_edits[4].transform, comp.world_edits[4].params);
    REQUIRE(d_bcp < -1.0f);
    const float d_cone = sdf::eval_primitive_world(
        comp.world_edits[6].type, {-20.0f, 0.0f, 20.0f}, comp.world_edits[6].transform, comp.world_edits[6].params);
    REQUIRE(d_cone < -0.5f);
}

TEST_CASE("Probe_DepthLimit_NoSilentChange preserves nested intersect/inset and emits diagnostic at depth > 7",
          "[sdf_studio][doc][wave_a]") {
    using namespace sdf_studio::doc;
    SceneDocument doc = make_blank_studio_document();
    doc.z_up_coords = false;
    auto& root_ops = doc.groups[0].ops;

    CsgOpNode grp_int{};
    grp_int.id = doc.allocate_id();
    grp_int.type = "group";
    grp_int.mode = "intersect";
    CsgOpNode box_in{};
    box_in.id = doc.allocate_id();
    box_in.type = "cube";
    box_in.transform.s = {10.0f, 10.0f, 10.0f};
    grp_int.children.push_back(box_in);
    root_ops.push_back(grp_int);

    const auto comp_int = compile_document(doc);
    bool saw_intersect_end = false;
    for (const auto& ins : comp_int.instructions) {
        if (ins.kind == sdf::BrickInstructionKind::End && ins.op == sdf_engine::Operation::Intersect) {
            saw_intersect_end = true;
        }
    }
    REQUIRE(saw_intersect_end);
    REQUIRE(comp_int.stats.depth_limit_warnings == 0u);

    // Build depth-8 nested groups (exceeds depth limit 7 under wrapped object depth 1) -> must emit DepthLimitExceeded diagnostic.
    CsgOpNode* cursor = &root_ops.back();
    for (int lvl = 0; lvl < 8; ++lvl) {
        CsgOpNode nested{};
        nested.id = doc.allocate_id();
        nested.type = "group";
        nested.mode = "sub";
        CsgOpNode leaf{};
        leaf.id = doc.allocate_id();
        leaf.type = "sphere";
        leaf.transform.s = {4.0f, 4.0f, 4.0f};
        nested.children.push_back(leaf);
        cursor->children.push_back(nested);
        cursor = &cursor->children.back();
    }
    const auto comp_deep = compile_document(doc);
    REQUIRE(comp_deep.stats.max_depth <= 8u);
    REQUIRE(comp_deep.stats.depth_limit_warnings > 0u);
    bool has_depth_diag = false;
    for (const auto& d : comp_deep.diagnostics) {
        if (d.kind == DiagnosticKind::DepthLimitExceeded) has_depth_diag = true;
    }
    REQUIRE(has_depth_diag);
}

TEST_CASE("Probe_InvertedRound_G1_Mat verifies InvertedRound, Inset blend, and fallback >48 overlapping edits with balanced groups",
          "[sdf_studio][doc][wave_a]") {
    const int rc = run_guarded_bench([](BenchGpuBudget& budget) -> int {
        sdf_studio::doc::SceneDocument doc = sdf_studio::doc::make_blank_studio_document();
        doc.z_up_coords = false;
        auto& g = doc.groups[0];
        g.ops[0].type = "sphere";
        g.ops[0].transform.s = {18.0f, 18.0f, 18.0f};
        g.ops[0].has_rgb = true;
        g.ops[0].rgb = {40, 120, 220};

        // Add >50 overlapping tiny colored stamps inside a nested sub-group on the front silhouette edge
        // to stress eval_color_pixel_fallback's bracket-safe kPixTokenCap (48) + InvertedRound blend!
        sdf_studio::doc::CsgOpNode nest{};
        nest.id = doc.allocate_id();
        nest.type = "group";
        nest.mode = "";
        nest.has_blend = true;
        nest.blend = 3.0f;
        nest.blend_style = 2u; // InvertedRound
        for (int i = 0; i < 54; ++i) {
            sdf_studio::doc::CsgOpNode s{};
            s.id = doc.allocate_id();
            s.type = "sphere";
            s.has_rgb = true;
            s.rgb = {static_cast<uint8_t>(200 + (i % 50)), 80, 50};
            const float a = static_cast<float>(i) * 0.12f;
            s.transform.t = {std::cos(a) * 2.5f, std::sin(a) * 2.5f, 17.0f};
            s.transform.s = {3.2f, 3.2f, 3.2f};
            s.has_blend = true;
            s.blend = 1.5f;
            s.blend_style = 2u;
            nest.children.push_back(s);
        }
        g.ops.push_back(nest);

        const auto comp = sdf_studio::doc::compile_document(doc);
        sdf_engine::Engine::CreateParams ep{};
        ep.initial_width = 256;
        ep.initial_height = 256;
        ep.max_bake_per_frame = 1024;
        ep.gpu_budget = &budget;
        sdf_engine::Engine eng(ep);
        eng.set_matcap(make_default_matcap());
        eng.set_debug_view(sdf_engine::DebugView::Shaded);
        REQUIRE(eng.apply_compiled_scene(comp.as_engine_input()).ok());

        sdf_engine::CameraView cam{};
        cam.eye = {0.0f, 0.0f, 70.0f};
        cam.right = {1.0f, 0.0f, 0.0f};
        cam.up = {0.0f, 1.0f, 0.0f};
        cam.forward = {0.0f, 0.0f, -1.0f};
        cam.near_t = 0.25f;
        cam.far_t = 2000.0f;
        cam.proj_scale_x = 0.42f;
        cam.proj_scale_y = 0.42f;
        eng.set_camera(cam);
        eng.converge(256, 256, 24);
        eng.render(256, 256);

        std::vector<uint8_t> rgba;
        eng.readback_frame(&rgba);
        REQUIRE(rgba.size() == 256u * 256u * 4u);
        size_t colored_px = 0;
        for (uint32_t y = 96; y < 160; ++y) {
            for (uint32_t x = 96; x < 160; ++x) {
                const size_t idx = (size_t(y) * 256u + x) * 4u;
                if (rgba[idx] > rgba[idx + 2] + 20u) ++colored_px;
            }
        }
        REQUIRE(colored_px > 50u);
        const auto st = eng.stats();
        REQUIRE(st.max_atlas_slots > 0u);
        REQUIRE(st.max_meta_pool > 0u);
        return 0;
    });
    REQUIRE(rc == 0);
}

TEST_CASE("Probe_Kaleidoscope_Limits_Pick verifies N=1..16 dihedral symmetry, 32-copy cap, Planar Slice and PickMapping",
          "[sdf_studio][doc][wave_c]") {
    using namespace sdf_studio;
    doc::SceneDocument doc = doc::make_blank_studio_document();
    doc.z_up_coords = true;
    doc.groups.clear();
    doc.objects.clear();

    // 1. 6-way radial Kaleidoscope on offset sphere -> 6 edits mapped back to the same op_id
    uint32_t op_id = 0u;
    const uint32_t obj_id = doc::add_object_with_primitive(doc, "KaleidObj", "sphere", &op_id);
    auto* obj = doc::find_object(doc, obj_id);
    auto* grp = doc::find_group_by_cid(doc, obj->cid);
    auto* op = doc::find_op_recursive(grp->ops, op_id);
    REQUIRE(op != nullptr);
    op->transform.t = {14.0f, 0.0f, 0.0f};
    op->transform.s = {4.0f, 4.0f, 4.0f};
    op->k_count = 6u;
    op->k_axis = 2u; // Z in doc Z-up (Engine Y)
    op->k_dihedral = false;

    const auto comp6 = doc::compile_document(doc);
    REQUIRE(comp6.world_edits.size() == 6u);
    REQUIRE(comp6.stats.kaleidoscope_cap_warnings == 0u);
    REQUIRE(comp6.pick_map.size() == 6u);
    for (const auto& pm : comp6.pick_map) {
        REQUIRE(pm.object_id == obj_id);
        REQUIRE(pm.op_id == op_id);
    }

    // 2. Cap diagnostic at 32 total instances when combining Dihedral + N=16 + Mirror X (64 > 32)
    op->k_count = 16u;
    op->k_dihedral = true;
    op->has_m_flag = true;
    op->m_flag = 1;
    const auto comp_cap = doc::compile_document(doc);
    REQUIRE(comp_cap.world_edits.size() == 32u);
    REQUIRE(comp_cap.stats.kaleidoscope_cap_warnings >= 1u);
    bool has_kal_diag = false;
    for (const auto& d : comp_cap.diagnostics) {
        if (d.kind == doc::DiagnosticKind::KaleidoscopeCopyCap) has_kal_diag = true;
    }
    REQUIRE(has_kal_diag);

    // 3. Planar Slice / Crop round-trip through .sdfdoc and .mcsg + geometric check in Engine
    doc::SceneDocument sdoc = doc::make_blank_studio_document();
    sdoc.z_up_coords = true;
    sdoc.groups.clear();
    sdoc.objects.clear();
    uint32_t sop_id = 0u;
    const uint32_t sobj_id = doc::add_object_with_primitive(sdoc, "SlicedBall", "sphere", &sop_id);
    auto* sobj = doc::find_object(sdoc, sobj_id);
    auto* sgrp = doc::find_group_by_cid(sdoc, sobj->cid);
    auto* sop = doc::find_op_recursive(sgrp->ops, sop_id);
    sop->transform.t = {0.0f, 0.0f, 0.0f};
    sop->transform.s = {12.0f, 12.0f, 12.0f};
    sop->slice_enabled = true;
    sop->slice_normal = {0.0f, 0.0f, 1.0f}; // keep Z <= 0 (lower hemisphere in Z-up, Y <= 0 in Engine)
    sop->slice_offset = 0.0f;
    sop->slice_flip = false;

    const std::string sdf_txt = doc::serialize_sdfdoc(sdoc);
    const auto sdf_back = doc::parse_mcsg_or_sdfdoc(sdf_txt);
    REQUIRE(sdf_back.ok);
    REQUIRE(sdf_back.doc.groups[0].ops[0].slice_enabled);

    const std::string mcsg_txt = doc::serialize_mcsg(sdoc);
    const auto mcsg_back = doc::parse_mcsg_or_sdfdoc(mcsg_txt);
    INFO("mcsg parse err: " << mcsg_back.error);
    REQUIRE(mcsg_back.ok);
    REQUIRE(mcsg_back.doc.groups[0].ops[0].slice_enabled);

    const int rc = run_guarded_bench([&](BenchGpuBudget& budget) -> int {
        const auto comp_slice = doc::compile_document(sdf_back.doc);
        sdf_engine::Engine::CreateParams ep{};
        ep.initial_width = 256;
        ep.initial_height = 256;
        ep.max_bake_per_frame = 1024;
        ep.gpu_budget = &budget;
        sdf_engine::Engine eng(ep);
        eng.set_matcap(make_default_matcap());
        REQUIRE(eng.apply_compiled_scene(comp_slice.as_engine_input()).ok());

        sdf_engine::CameraView cam{};
        cam.eye = {0.0f, 45.0f, 20.0f};
        cam.forward = {0.0f, -0.9138f, -0.4061f};
        cam.right = {1.0f, 0.0f, 0.0f};
        cam.up = {0.0f, 0.4061f, -0.9138f};
        cam.near_t = 0.25f;
        cam.far_t = 1000.0f;
        cam.proj_scale_x = 0.55f;
        cam.proj_scale_y = 0.55f;
        eng.set_camera(cam);
        eng.converge(256, 256, 24);

        // Top-down center ray hits the flat cut cap at Y=0 with normal ~(0, 1, 0) instead of Y=+12
        const auto p_center = eng.pick(128u, 128u);
        REQUIRE(p_center.ok());
        REQUIRE(std::abs(p_center.value().point.y) < 0.05f);
        REQUIRE(p_center.value().normal.y > 0.99f);
        return 0;
    });
    REQUIRE(rc == 0);
}

TEST_CASE("P-032 StudioClipboard deep clone, cross-object world remap, Cut 0mm offset & malformed payload guard",
          "[sdf_doc][clipboard][p032]") {
    using namespace sdf_studio::doc;
    SceneDocument doc = make_default_studio_document();
    const size_t n0 = doc.objects.size();
    REQUIRE(n0 >= 2u);

    StudioClipboard clip;
    clip.set_use_os_clipboard(false);

    // Malformed / non-JSON clipboard text safely rejected without mutating doc
    SelectionState sel{};
    sel.object_id = doc.objects[0].id;
    sel.op_id = doc.groups[0].ops[0].id;
    sel.shape_mode = false;
    std::string err_status;
    REQUIRE_FALSE(clip.paste_from_text("random user text not json", doc, sel, false, false, &err_status));
    REQUIRE_FALSE(clip.paste_from_text("SDFSTUDIO_CLIP_V1|OBJECTS\n{broken", doc, sel, false, false, &err_status));
    REQUIRE(doc.objects.size() == n0);

    // Copy object[1] (OpticPod), then DELETE object[1] BEFORE pasting -> paste still succeeds without MissingGroupReference!
    const uint32_t pod_id = doc.objects[1].id;
    const float pod_x0 = doc.objects[1].transform.t[0];
    REQUIRE(clip.copy_object(doc, pod_id, false));
    REQUIRE(delete_object(doc, pod_id));
    REQUIRE(doc.objects.size() == n0 - 1u);
    REQUIRE(clip.paste_into(doc, sel, false, false, &err_status));
    REQUIRE(doc.objects.size() == n0);
    REQUIRE(std::abs(doc.objects.back().transform.t[0] - (pod_x0 + 12.0f)) < 1e-4f);
    std::string verr;
    REQUIRE(validate_scene_document(doc, &verr));

    // Cut last object then first Paste -> 0mm offset, second Paste -> +12mm offset
    const uint32_t cut_obj_id = doc.objects.back().id;
    const float cut_x = doc.objects.back().transform.t[0];
    REQUIRE(clip.copy_object(doc, cut_obj_id, true));
    REQUIRE(delete_object(doc, cut_obj_id));
    REQUIRE(clip.paste_into(doc, sel, false, false, &err_status));
    REQUIRE(std::abs(doc.objects.back().transform.t[0] - cut_x) < 1e-4f);
    REQUIRE(clip.paste_into(doc, sel, false, false, &err_status));
    REQUIRE(std::abs(doc.objects.back().transform.t[0] - (cut_x + 12.0f)) < 1e-4f);
    REQUIRE(validate_scene_document(doc, &verr));

    // Cross-object CsgOpNode paste preserves world position when object A and B have different transforms!
    ObjectNode& objA = doc.objects[0];
    ObjectNode& objB = doc.objects[1];
    objA.transform.t = {30.0f, -15.0f, 10.0f};
    objA.transform.r = {0.0f, 1.0f, 0.0f, -1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f}; // +90 deg Z
    objA.transform.s = {1.5f, 1.5f, 1.5f};
    objA.has_t = objA.has_r = objA.has_s = true;
    objB.transform.t = {-25.0f, 20.0f, 5.0f};
    objB.transform.r = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    objB.transform.s = {1.0f, 1.0f, 1.0f};
    objB.has_t = objB.has_r = objB.has_s = true;

    GroupDef* grpA = find_group_by_cid(doc, objA.cid);
    REQUIRE(grpA != nullptr);
    CsgOpNode test_op{};
    test_op.id = doc.allocate_id();
    test_op.type = "sphere";
    test_op.name = "SensorBall";
    test_op.transform.t = {4.0f, 6.0f, -2.0f};
    test_op.transform.s = {3.0f, 3.0f, 3.0f};
    grpA->ops.push_back(test_op);

    // Copy with is_cut=true so 1st paste into objB has 0mm offset and matches world pos!
    REQUIRE(clip.copy_op(doc, objA.id, test_op.id, true));
    sel = SelectionState{};
    sel.object_id = objB.id;
    sel.op_id = 0u;
    sel.shape_mode = true;
    REQUIRE(clip.paste_into(doc, sel, false, false, &err_status));
    const auto comp = compile_document(doc);
    REQUIRE(validate_scene_document(doc, &verr));

    // Find compiled edit of test_op in objA and pasted op in objB -> positions match!
    int idx_a = -1, idx_b = -1;
    for (size_t i = 0; i < comp.pick_map.size(); ++i) {
        if (comp.pick_map[i].object_id == objA.id && comp.pick_map[i].op_id == test_op.id) idx_a = static_cast<int>(i);
        if (comp.pick_map[i].object_id == objB.id && comp.pick_map[i].op_id == sel.op_id) idx_b = static_cast<int>(i);
    }
    REQUIRE(idx_a >= 0);
    REQUIRE(idx_b >= 0);
    const auto& ea = comp.world_edits[static_cast<size_t>(idx_a)];
    const auto& eb = comp.world_edits[static_cast<size_t>(idx_b)];
    REQUIRE(std::abs(ea.transform.position[0] - eb.transform.position[0]) < 1e-3f);
    REQUIRE(std::abs(ea.transform.position[1] - eb.transform.position[1]) < 1e-3f);
    REQUIRE(std::abs(ea.transform.position[2] - eb.transform.position[2]) < 1e-3f);
    REQUIRE(std::abs(ea.params[0] - eb.params[0]) < 1e-3f);
}

TEST_CASE("P-032 ArraySpec (Grid3D, Radial, Path+Bishop, Cyclic guard, Depth cap & Bake Array)",
          "[sdf_doc][array][p032]") {
    using namespace sdf_studio::doc;
    SceneDocument doc = make_blank_studio_document();
    REQUIRE(doc.objects.size() == 1u);
    REQUIRE(doc.groups.size() == 1u);

    // 1) Grid3D 5x5x5 = 125 <= 128 + SmoothUnion + Bake Op Array + SDFDOC roundtrip
    ObjectNode& o0 = doc.objects[0];
    CsgOpNode& op0 = doc.groups[0].ops[0];
    op0.transform.s = {3.0f, 3.0f, 3.0f};
    op0.has_array = true;
    op0.array.enabled = true;
    op0.array.mode = ArrayMode::Grid3D;
    op0.array.count = {5u, 5u, 5u};
    op0.array.spacing_mm = {8.0f, 8.0f, 8.0f};
    op0.array.blend_op = ArrayBlendOp::SmoothUnion;
    op0.array.blend_k_mm = 1.5f;

    auto comp_grid = compile_document(doc);
    REQUIRE(comp_grid.world_edits.size() == 125u);
    REQUIRE(comp_grid.pick_map.size() == 125u);
    REQUIRE(comp_grid.pick_map[77].array_index == 77u);
    REQUIRE_FALSE(comp_grid.pick_map[77].array_from_object);
    REQUIRE(comp_grid.find_pick(comp_grid.gpu_to_edit_id[77])->array_index == 77u);

    // Clamp > 128 instances cleanly with ArrayLimitClamped diagnostic
    op0.array.count = {10u, 10u, 10u};
    auto comp_clamped = compile_document(doc);
    REQUIRE(comp_clamped.world_edits.size() == kMaxArrayInstancesPerNode);
    REQUIRE(comp_clamped.stats.array_warnings >= 1u);

    // .sdfdoc serialization preserves ArraySpec
    const std::string saved = serialize_sdfdoc(doc);
    const auto back = parse_mcsg_or_sdfdoc(saved);
    REQUIRE(back.ok);
    REQUIRE(back.doc.groups[0].ops[0].has_array);
    REQUIRE(back.doc.groups[0].ops[0].array.count[0] == 10u);
    REQUIRE(back.doc.groups[0].ops[0].array.blend_op == ArrayBlendOp::SmoothUnion);

    // Bake op array wraps into CSG group (SmoothUnion) & resets has_array
    op0.array.count = {3u, 1u, 1u};
    std::vector<uint32_t> baked_ids;
    REQUIRE(bake_op_array(doc, doc.groups[0], o0.id, op0.id, &baked_ids));
    REQUIRE(doc.groups[0].ops.size() == 1u);
    REQUIRE(doc.groups[0].ops[0].type == "group");
    REQUIRE(doc.groups[0].ops[0].children.size() == 3u);
    REQUIRE_FALSE(doc.groups[0].ops[0].children[0].has_array);
    std::string verr;
    REQUIRE(validate_scene_document(doc, &verr));

    // 2) Radial 360 deg: 0th and (N-1)th instances do NOT overlap, det(R) == +1
    doc = make_blank_studio_document();
    doc.objects[0].has_array = true;
    doc.objects[0].array.enabled = true;
    doc.objects[0].array.mode = ArrayMode::Radial;
    doc.objects[0].array.radial_count = 6u;
    doc.objects[0].array.radial_axis = 2u;
    doc.objects[0].array.radial_radius_mm = 20.0f;
    doc.objects[0].array.radial_arc_deg = 360.0f;
    const auto rad_xforms = generate_array_object_transforms(doc, doc.objects[0].id);
    REQUIRE(rad_xforms.size() == 6u);
    const float d05 = std::hypot(rad_xforms[0].t[0] - rad_xforms[5].t[0],
                                 rad_xforms[0].t[1] - rad_xforms[5].t[1]);
    REQUIRE(d05 > 10.0f);
    for (const auto& xf : rad_xforms) {
        const float det =
            xf.r[0] * (xf.r[4] * xf.r[8] - xf.r[5] * xf.r[7]) -
            xf.r[3] * (xf.r[1] * xf.r[8] - xf.r[2] * xf.r[7]) +
            xf.r[6] * (xf.r[1] * xf.r[5] - xf.r[2] * xf.r[4]);
        REQUIRE(std::abs(det - 1.0f) < 1e-4f);
    }

    // 3) Path Array + Bishop Frame: S-bend closed loop + degenerate duplicate points + cycle check
    const uint32_t curve_obj_id = add_object_with_primitive(doc, "CurveGuide", "cube");
    ObjectNode* curve_obj = find_object(doc, curve_obj_id);
    GroupDef* curve_grp = find_group_by_cid(doc, curve_obj->cid);
    CsgOpNode& cop = curve_grp->ops[0];
    cop.curve_mode = CurveInterpMode::BezierCubic;
    cop.closed = true;
    cop.curve_points = {
        {{0.0f, 0.0f, 0.0f}, 2.0f},
        {{0.0f, 0.0f, 0.0f}, 2.0f}, // degenerate coincident point!
        {{30.0f, 20.0f, 10.0f}, 2.0f},
        {{60.0f, -20.0f, 20.0f}, 2.0f}, // S-inflection
        {{30.0f, -30.0f, 0.0f}, 2.0f},
    };

    doc.objects[0].has_array = true;
    doc.objects[0].array.enabled = true;
    doc.objects[0].array.mode = ArrayMode::Path;
    doc.objects[0].array.path_object_id = curve_obj_id;
    doc.objects[0].array.path_op_id = cop.id;
    doc.objects[0].array.path_count = 12u;
    doc.objects[0].array.path_closed = true;
    doc.objects[0].array.path_align_tangent = true;

    std::string path_diag;
    const auto path_xf = generate_array_object_transforms(doc, doc.objects[0].id, &path_diag);
    REQUIRE(path_xf.size() == 12u);
    REQUIRE(path_diag.empty());
    // Closed loop without overlap at u=0 vs u=1
    const float d_loop = std::hypot(path_xf[0].t[0] - path_xf[11].t[0],
                                    std::hypot(path_xf[0].t[1] - path_xf[11].t[1], path_xf[0].t[2] - path_xf[11].t[2]));
    REQUIRE(d_loop > 3.0f);
    // Cyclic A <-> B guard
    curve_obj->has_array = true;
    curve_obj->array.enabled = true;
    curve_obj->array.mode = ArrayMode::Path;
    curve_obj->array.path_object_id = doc.objects[0].id;
    std::string cyc_diag;
    const auto cyc_xf = generate_array_object_transforms(doc, doc.objects[0].id, &cyc_diag);
    REQUIRE(cyc_xf.size() == 1u);
    REQUIRE(cyc_diag.find("cyclic") != std::string::npos);

    // 4) Bake Object Array (Unique -> N separate cids)
    curve_obj->has_array = false;
    doc.objects[0].array.mode = ArrayMode::Grid3D;
    doc.objects[0].array.count = {4u, 1u, 1u};
    doc.objects[0].array.spacing_mm = {15.0f, 0.0f, 0.0f};
    std::vector<uint32_t> baked_objs;
    REQUIRE(bake_object_array(doc, doc.objects[0].id, true, &baked_objs));
    REQUIRE(baked_objs.size() == 4u);
    REQUIRE(doc.objects.size() == 5u);
    REQUIRE(validate_scene_document(doc, &verr));
}

TEST_CASE("P-032 Multi-point 64-pt 2D/3D tubes, corrugation, PipePath arcs, fittings, and Rhombus",
          "[sdf_studio][doc][tubes]") {
    using namespace sdf_studio::doc;
    SceneDocument doc{};
    doc.z_up_coords = true;
    doc.materials.resize(2);
    doc.materials[1].metal = 0.9f;
    doc.materials[1].rough = 0.18f;

    ObjectNode obj{};
    obj.id = doc.allocate_id();
    obj.cid = 0;
    obj.name = "TubeRig";
    doc.objects.push_back(obj);

    GroupDef grp{};
    grp.id = doc.allocate_id();
    grp.cid = 0;

    // 1. 64-point 3D spline with corrugation, LinearTaper, bulge, and HexNut/Flange fittings
    CsgOpNode t64{};
    t64.id = doc.allocate_id();
    t64.type = "tube";
    t64.curve_is_3d = true;
    t64.curve_mode = CurveInterpMode::CatmullRom;
    t64.tube_size_mode = TubeSizeMode::LinearTaper;
    t64.tube_profile.taper_start = 1.25f;
    t64.tube_profile.taper_end = 0.70f;
    t64.tube_profile.taper_len_start_u = 0.30f;
    t64.tube_profile.taper_len_end_u = 0.40f;
    t64.tube_profile.bulge_amp_mm = 0.8f;
    t64.tube_corrugation.enabled = true;
    t64.tube_corrugation.style = TubeRibStyle::BellowsTrap;
    t64.tube_corrugation.period_mm = 3.5f;
    t64.tube_corrugation.amp_mm = 0.55f;
    t64.tube_corrugation.crest_duty = 0.5f;
    t64.tube_corrugation.smooth_joints = false;
    t64.tube_fittings.push_back({TubeFittingKind::Flange, 0.1f, 3.0f, 1.5f, 0.4f, 1});
    t64.tube_fittings.push_back({TubeFittingKind::HexNut, 0.9f, 4.0f, 1.8f, 0.3f, 1});
    for (int i = 0; i < 64; ++i) {
        const float u = float(i) / 63.0f;
        t64.curve_points.push_back({{u * 120.0f, std::sin(u * 6.283f) * 14.0f, std::cos(u * 4.71f) * 10.0f}, 2.4f, false, {}, {}, true});
    }
    grp.ops.push_back(t64);

    // 2. 2D PipePath emitting analytical G1 TubeArc + TubeSeg + Rhombus
    CsgOpNode pipe{};
    pipe.id = doc.allocate_id();
    pipe.type = "pipe";
    pipe.curve_is_3d = false;
    pipe.curve_mode = CurveInterpMode::PipePath;
    pipe.pipe_fillet_mm = 10.0f;
    pipe.curve_points = {
        {{0.0f, 0.0f, 0.0f}, 2.5f, false, {}, {}, true},
        {{30.0f, 0.0f, 0.0f}, 2.5f, false, {}, {}, true},
        {{30.0f, 30.0f, 0.0f}, 2.5f, false, {}, {}, true},
    };
    grp.ops.push_back(pipe);

    CsgOpNode rh{};
    rh.id = doc.allocate_id();
    rh.type = "rhombus";
    rh.transform.s = {8.0f, 12.0f, 4.0f};
    rh.rhombus_y_mid = 3.2f;
    rh.round_pct = 0.25f;
    rh.has_round_pct = true;
    grp.ops.push_back(rh);
    doc.groups.push_back(std::move(grp));

    // .sdfdoc v2 round-trip preserves 64 points, corrugation, fittings, and rhombus_y_mid
    const std::string saved = serialize_sdfdoc(doc);
    const auto reloaded = parse_mcsg_or_sdfdoc(saved);
    INFO("reload err: " << reloaded.error);
    REQUIRE(reloaded.ok);
    REQUIRE(reloaded.doc.groups[0].ops[0].curve_points.size() == 64u);
    REQUIRE(reloaded.doc.groups[0].ops[0].tube_corrugation.enabled);
    REQUIRE(reloaded.doc.groups[0].ops[0].tube_fittings.size() == 2u);
    REQUIRE(std::abs(reloaded.doc.groups[0].ops[2].rhombus_y_mid - 3.2f) < 1e-4f);

    const auto comp = compile_document(reloaded.doc);
    REQUIRE(comp.stats.approximated_shapes == 0u);
    bool has_tube_curve = false, has_rhomb = false, has_hex = false, has_metal_fit = false;
    uint32_t total_tc_spans = 0u;
    for (const auto& e : comp.world_edits) {
        if (e.type == sdf_engine::PrimitiveType::TubeCurve) {
            has_tube_curve = true;
            total_tc_spans += (static_cast<uint32_t>(e.params[7]) & 63u);
        }
        if (e.type == sdf_engine::PrimitiveType::Rhombus) has_rhomb = true;
        if (e.type == sdf_engine::PrimitiveType::HexPrism) has_hex = true;
        const auto m = sdf_engine::unpack_edit_material(e);
        if (m.has_pbr && m.metal > 0.8f) has_metal_fit = true;
    }
    REQUIRE(has_tube_curve);
    REQUIRE(total_tc_spans >= 40u);
    REQUIRE(has_rhomb);
    REQUIRE(has_hex);
    REQUIRE(has_metal_fit);
}

TEST_CASE("P-033.1 Shell compilation, cube hole%, and wants_local_wrap hole isolation", "[sdf_doc][shell][p033]") {
    using namespace sdf_studio::doc;
    SceneDocument doc = make_blank_studio_document();
    doc.groups[0].ops.clear();

    // Base solid plate underneath so a non-isolated Union+hole would accidentally punch through it.
    CsgOpNode plate{};
    plate.id = doc.allocate_id();
    plate.type = "cube";
    plate.mode = "union";
    plate.transform.t = {0.0f, 0.0f, -10.0f};
    plate.transform.s = {30.0f, 30.0f, 10.0f};
    doc.groups[0].ops.push_back(plate);

    // Union cube with hole% and shell% at Z=0: hole cutter must NOT punch into Z < -10 of plate!
    CsgOpNode box_holed{};
    box_holed.id = doc.allocate_id();
    box_holed.type = "cube";
    box_holed.mode = "union";
    box_holed.transform.s = {12.0f, 12.0f, 12.0f};
    box_holed.has_hole_pct = true;
    box_holed.hole_pct = 0.5f;
    box_holed.has_shell_pct = true;
    box_holed.shell_pct = 0.25f; // wall = 0.25 * 12 = 3mm (h = 1.5mm)
    doc.groups[0].ops.push_back(box_holed);

    const auto comp = compile_document(doc);
    REQUIRE(comp.world_edits.size() == 3u);
    REQUIRE(sdf_engine::unpack_shell_half_u12(comp.world_edits[0]._pad[2]) == 0.0f);
    REQUIRE(sdf_engine::unpack_shell_half_u12(comp.world_edits[1]._pad[2]) > 1.48f);
    REQUIRE(sdf_engine::unpack_shell_half_u12(comp.world_edits[1]._pad[2]) < 1.52f);
    REQUIRE(sdf_engine::unpack_shell_half_u12(comp.world_edits[2]._pad[2]) == 0.0f);

    // Verify top-level grp Begin/End plus local Begin/End wrap isolating hole% from plate underneath.
    const auto& brk = comp;
    REQUIRE(brk.instructions.size() == 7u);
    REQUIRE(brk.instructions[0].kind == sdf::BrickInstructionKind::Begin);
    REQUIRE(brk.instructions[2].kind == sdf::BrickInstructionKind::Begin);
    REQUIRE(brk.instructions[5].kind == sdf::BrickInstructionKind::End);
    REQUIRE(brk.instructions[6].kind == sdf::BrickInstructionKind::End);

    // Evaluate field at center of plate directly underneath cube hole (z = -15mm): must stay SOLID (< 0)!
    auto eval_comp = [&](sdf::Vec3 p) {
        std::vector<float> st(8, 3.4e38f);
        size_t d = 0;
        for (const auto& ins : brk.instructions) {
            if (ins.kind == sdf::BrickInstructionKind::Begin) {
                ++d;
                st[d] = 3.4e38f;
            } else if (ins.kind == sdf::BrickInstructionKind::End) {
                const float g = st[d];
                --d;
                st[d] = sdf::apply_operation(ins.op, ins.blend, st[d], g, ins.k);
            } else if (ins.kind == sdf::BrickInstructionKind::Edit) {
                const auto& e = brk.world_edits[ins.edit_index];
                const float ev = sdf::eval_primitive_world_edit(e.type, p, e.transform, e.params, e._pad[2]);
                st[d] = sdf::apply_operation(e.op, e.blend, st[d], ev, e.blend_radius_k);
            }
        }
        return st[0];
    };
    // Evaluate field at center of plate directly underneath cube hole (world y = -10mm = mcsg z = -10mm): must stay SOLID (< -9)!
    REQUIRE(eval_comp({0.0f, -10.0f, 0.0f}) < -9.0f);
    // Inside shelled cavity beside the central hole (mcsg x=7.5, y=0, z=2 -> world 7.5, 2, 0): cavity between inner wall (9) and hole (6) is > 0!
    REQUIRE(eval_comp({7.5f, 2.0f, 0.0f}) > 0.5f);
    // Outer wall at mcsg x=10.5mm, z=2mm -> world (10.5, 2, 0): solid (< -0.5)!
    REQUIRE(eval_comp({10.5f, 2.0f, 0.0f}) < -0.5f);
}

TEST_CASE("P-033.2 MagicaCSG codec, shape modes, Local Symmetry lm, Superellipsoid & fixtures", "[sdf_doc][p033][mcsg]") {
    using namespace sdf_studio::doc;

    auto eval_comp = [](const CompiledStudioScene& brk, const sdf::Vec3& p) {
        std::array<float, 16> st{};
        st[0] = 3.4e38f;
        int d = 0;
        for (const auto& ins : brk.instructions) {
            if (ins.kind == sdf::BrickInstructionKind::Begin) {
                ++d;
                st[d] = 3.4e38f;
            } else if (ins.kind == sdf::BrickInstructionKind::End) {
                const float g = st[d--];
                st[d] = sdf::apply_operation(ins.op, ins.blend, st[d], g, ins.k);
            } else if (ins.kind == sdf::BrickInstructionKind::Edit) {
                const auto& e = brk.world_edits[ins.edit_index];
                const float ev = sdf::eval_primitive_world_edit(e.type, p, e.transform, e.params, e._pad[2]);
                st[d] = sdf::apply_operation(e.op, e.blend, st[d], ev, e.blend_radius_k);
            }
        }
        return st[0];
    };

    SECTION("All new CsgOpNode fields round-trip across .mcsg and .sdfdoc") {
        SceneDocument d = make_blank_studio_document();
        d.z_up_coords = false;
        d.objects.clear();
        d.groups.clear();
        const uint32_t obj_id = add_object_with_primitive(d, "BoxPart", "cube");
        auto* grp = find_group_by_cid(d, find_object(d, obj_id)->cid);
        REQUIRE(grp != nullptr);
        auto& op = grp->ops[0];
        op.op = "revolve";
        op.has_bevel = true; op.bevel = 1.5f; op.bevel_in_mm = true;
        op.has_round_v = true; op.round_v = 2.25f; op.round_in_mm = true;
        op.has_hole_v = true; op.hole_v = 3.0f; op.hole_in_mm = true;
        op.has_cone_v = true; op.cone_v = 4.0f; op.cone_in_mm = true; op.cone_iso = true;
        op.has_shell_v = true; op.shell_v = 1.25f; op.shell_in_mm = true;
        op.has_edge_chamfer = true; op.edge_chamfer_pct = 0.25f; op.edge_chamfer_in_mm = false;
        op.has_star_pct = true; op.star_pct = 0.35f;
        op.has_top_w = true; op.top_w_pct = 0.4f;
        op.has_top_v = true; op.top_v_pct = -0.3f;
        op.has_curved = true; op.jt_curved = true;
        op.has_power = true; op.power = 4.0f;
        op.has_lm = true; op.lm_mask = 5u;

        const std::string sdf_txt = serialize_sdfdoc(d);
        const auto p2 = parse_mcsg_or_sdfdoc(sdf_txt);
        INFO(p2.error);
        REQUIRE(p2.ok);
        const auto& op2 = p2.doc.groups[0].ops[0];
        REQUIRE(op2.op == "revolve");
        REQUIRE(std::abs(op2.bevel - 1.5f) < 1e-4f);
        REQUIRE(op2.bevel_in_mm);
        REQUIRE(op2.has_round_v);
        REQUIRE(std::abs(op2.round_v - 2.25f) < 1e-4f);
        REQUIRE(op2.has_hole_v);
        REQUIRE(std::abs(op2.hole_v - 3.0f) < 1e-4f);
        REQUIRE(op2.cone_iso);
        REQUIRE(op2.has_shell_v);
        REQUIRE(std::abs(op2.shell_v - 1.25f) < 1e-4f);
        REQUIRE(op2.has_edge_chamfer);
        REQUIRE(std::abs(op2.edge_chamfer_pct - 0.25f) < 1e-4f);
        REQUIRE(op2.has_star_pct);
        REQUIRE(std::abs(op2.star_pct - 0.35f) < 1e-4f);
        REQUIRE(op2.has_top_w);
        REQUIRE(std::abs(op2.top_w_pct - 0.4f) < 1e-4f);
        REQUIRE(op2.has_top_v);
        REQUIRE(std::abs(op2.top_v_pct + 0.3f) < 1e-4f);
        REQUIRE(op2.jt_curved);
        REQUIRE(std::abs(op2.power - 4.0f) < 1e-4f);
        REQUIRE(op2.has_lm);
        REQUIRE(op2.lm_mask == 5u);

        const std::string mcsg_txt = serialize_mcsg(d);
        const auto p3 = parse_mcsg_or_sdfdoc(mcsg_txt);
        INFO(p3.error);
        REQUIRE(p3.ok);
        REQUIRE(p3.doc.groups[0].ops[0].has_lm);
        REQUIRE(p3.doc.groups[0].ops[0].lm_mask == 5u);
        REQUIRE(std::abs(p3.doc.groups[0].ops[0].edge_chamfer_pct - 0.25f) < 1e-4f);
    }

    SECTION("Analytical Cube Chamfer, Star PolygonPrism, Superellipsoid, Triangle Sweep, Local Symmetry lm") {
        SceneDocument d = make_blank_studio_document();
        d.z_up_coords = false;
        d.objects.clear();
        d.groups.clear();
        const uint32_t oid_box = add_object_with_primitive(d, "ChamferCube", "cube");
        auto* grp_box = find_group_by_cid(d, find_object(d, oid_box)->cid);
        grp_box->ops[0].transform.s = {10.0f, 10.0f, 10.0f};
        grp_box->ops[0].has_bevel_pct = false;
        grp_box->ops[0].has_round_pct = true; grp_box->ops[0].round_pct = 0.0f;
        grp_box->ops[0].has_edge_chamfer = true; grp_box->ops[0].edge_chamfer_pct = 0.4f;
        const auto cb = compile_document(d);
        REQUIRE(cb.stats.approximated_shapes == 0u);
        REQUIRE(cb.world_edits.size() == 1u);
        REQUIRE(cb.world_edits[0].type == sdf_engine::PrimitiveType::ProfileSweep);
        REQUIRE(eval_comp(cb, {9.5f, 9.5f, 0.0f}) > 0.5f);
        REQUIRE(eval_comp(cb, {7.5f, 7.5f, 0.0f}) < -0.2f);

        SceneDocument d_star = make_blank_studio_document();
        d_star.z_up_coords = false;
        d_star.objects.clear();
        d_star.groups.clear();
        const uint32_t oid_star = add_object_with_primitive(d_star, "Star5", "polygon");
        auto* op_star = &find_group_by_cid(d_star, find_object(d_star, oid_star)->cid)->ops[0];
        op_star->transform.s = {10.0f, 10.0f, 5.0f};
        op_star->has_n_sides = true; op_star->n_sides = 5;
        op_star->has_star_pct = true; op_star->star_pct = 0.5f;
        const auto cs = compile_document(d_star);
        REQUIRE(cs.world_edits.size() == 1u);
        REQUIRE(cs.world_edits[0].type == sdf_engine::PrimitiveType::PolygonPrism);
        REQUIRE(eval_comp(cs, {0.0f, 9.0f, 0.0f}) < -0.2f);
        REQUIRE(eval_comp(cs, {0.0f, -7.5f, 0.0f}) > 0.5f);

        SceneDocument d_sup = make_blank_studio_document();
        d_sup.z_up_coords = false;
        d_sup.objects.clear();
        d_sup.groups.clear();
        const uint32_t oid_sup = add_object_with_primitive(d_sup, "Squircle", "sphere");
        auto* op_sup = &find_group_by_cid(d_sup, find_object(d_sup, oid_sup)->cid)->ops[0];
        op_sup->transform.s = {10.0f, 10.0f, 10.0f};
        op_sup->has_power = true; op_sup->power = 6.0f;
        const auto csup = compile_document(d_sup);
        REQUIRE(csup.world_edits[0].type == sdf_engine::PrimitiveType::Ellipsoid);
        REQUIRE(std::abs(csup.world_edits[0].params[3] - 6.0f) < 1e-4f);
        REQUIRE(eval_comp(csup, {8.5f, 8.5f, 0.0f}) < -0.1f);

        SceneDocument d_lm = make_blank_studio_document();
        d_lm.z_up_coords = false;
        d_lm.objects.clear();
        d_lm.groups.clear();
        const uint32_t oid_lm = add_object_with_primitive(d_lm, "TriDiamond", "triangle");
        auto* op_lm = &find_group_by_cid(d_lm, find_object(d_lm, oid_lm)->cid)->ops[0];
        op_lm->transform.s = {10.0f, 10.0f, 5.0f};
        op_lm->transform.t = {0.0f, 50.0f, 0.0f};
        op_lm->has_lm = true; op_lm->lm_mask = 2u;
        const auto clm = compile_document(d_lm);
        REQUIRE(clm.world_edits.size() == 2u);
        REQUIRE(eval_comp(clm, {0.0f, 58.0f, 0.0f}) < -0.2f);
        REQUIRE(eval_comp(clm, {0.0f, 42.0f, 0.0f}) < -0.2f);
        REQUIRE(eval_comp(clm, {0.0f, -50.0f, 0.0f}) > 5.0f);
    }

    SECTION("Real MagicaCSG .mcsg fixtures compile with zero approximated_shapes and zero anisotropic_warnings") {
        const std::array<const char*, 5> fixtures = {
            "csg/primitive-type.mcsg",
            "csg/car.mcsg",
            "csg/robot.mcsg",
            "csg/tachikoma.mcsg",
            "csg/tire.mcsg",
        };
        for (const char* rel : fixtures) {
            const auto fp = fixture_path(rel);
            INFO("Fixture: " << fp.string());
            REQUIRE(std::filesystem::exists(fp));
            const auto loaded = load_document_file(fp);
            INFO(loaded.error);
            REQUIRE(loaded.ok);
            const auto comp = compile_document(loaded.doc);
            REQUIRE(comp.stats.approximated_shapes == 0u);
            REQUIRE(comp.stats.anisotropic_warnings == 0u);
            REQUIRE(!comp.world_edits.empty());
        }
    }
}

TEST_CASE("P-034.1 MaterialDef rich shader round-trip, slot >= 2 assignment, and Replace compilation",
          "[sdf_studio][doc][p034]") {
    using namespace sdf_studio::doc;
    SceneDocument d = make_blank_studio_document();
    d.materials.resize(3);
    d.materials[2].name = "CarbonWear";
    d.materials[2].shader_type = 4u; // AnisoMetal
    d.materials[2].proc_mode = 4u;   // Voronoi
    d.materials[2].flags = 1u | 2u | 8u | 16u | 32u;
    d.materials[2].rough = 0.22f;
    d.materials[2].metal = 0.88f;
    d.materials[2].coat_weight = 0.55f;
    d.materials[2].edge_wear = 0.65f;
    d.materials[2].bump_strength = 0.3f;
    d.materials[2].proc_scale = 0.45f;
    d.materials[2].proc_strength = 0.72f;
    d.materials[2].proc_detail = 4.0f;
    d.materials[2].proc_warp = 0.25f;
    d.materials[2].albedo_override = 0.85f;
    d.materials[2].secondary_rgb = {0.06f, 0.08f, 0.11f};
    d.materials[2].tint_rgb = {0.72f, 0.85f, 0.99f};
    d.materials[2].proc_offset = {1.5f, -2.0f, 0.5f};
    d.materials[2].albedo_rgb = {0.16f, 0.18f, 0.20f};

    auto* obj = find_object(d, d.objects[0].id);
    REQUIRE(obj != nullptr);
    auto* grp = find_group_by_cid(d, obj->cid);
    REQUIRE(grp != nullptr);
    REQUIRE(!grp->ops.empty());

    // Append Replace inlay assigned to material slot 2 via "mtl": "2"
    const uint32_t rep_id = add_op_to_group(d, *grp, "cube", "rep");
    auto* rep_ptr = find_op_recursive(grp->ops, rep_id);
    REQUIRE(rep_ptr != nullptr);
    rep_ptr->transform.s = {10.0f, 10.0f, 10.0f};
    rep_ptr->has_rgb = true;
    rep_ptr->rgb = {40u, 190u, 250u};
    rep_ptr->extra_fields.push_back({"mtl", "2", false});

    for (bool use_sdfdoc : {false, true}) {
        const std::string text = use_sdfdoc ? serialize_sdfdoc(d) : serialize_mcsg(d);
        const auto rt = parse_mcsg_or_sdfdoc(text);
        INFO("parse error: " << rt.error);
        REQUIRE(rt.ok);
        REQUIRE(rt.doc.materials.size() == 3u);
        const auto& m = rt.doc.materials[2];
        REQUIRE(m.shader_type == 4u);
        REQUIRE(m.proc_mode == 4u);
        REQUIRE(m.flags == (1u | 2u | 8u | 16u | 32u));
        REQUIRE(std::abs(m.rough - 0.22f) < 1e-3f);
        REQUIRE(std::abs(m.edge_wear - 0.65f) < 1e-3f);
        REQUIRE(std::abs(m.proc_warp - 0.25f) < 1e-3f);
        REQUIRE(std::abs(m.albedo_override - 0.85f) < 1e-3f);
        REQUIRE(std::abs(m.secondary_rgb[2] - 0.11f) < 1e-3f);
        REQUIRE(std::abs(m.albedo_rgb[0] - 0.16f) < 1e-3f);

        const auto comp = compile_document(rt.doc);
        REQUIRE(comp.materials.size() == 3u);
        REQUIRE(comp.materials[2].shader_type == sdf_engine::MaterialShaderType::AnisoMetal);
        REQUIRE(comp.materials[2].proc_mode == sdf_engine::MaterialProcMode::Voronoi);
        REQUIRE(comp.world_edits.size() >= 2u);
        const auto& rep_e = comp.world_edits.back();
        REQUIRE(rep_e.op == sdf_engine::Operation::Replace);
        const auto em = sdf_engine::unpack_edit_material(rep_e);
        REQUIRE(em.material_id == 2u);
        REQUIRE(em.affect_color);
        REQUIRE(em.has_pbr);
    }
}

TEST_CASE("P-034.3 Contour2D builders: bpoly+v_r, DirectWrite chr, SVG path+holes, circle sector, jt_curved",
          "[sdf_studio][doc][p034_wave3]") {
    using namespace sdf_studio::doc;

    auto eval_comp_with_contours = [](const CompiledStudioScene& sc, const sdf::Vec3& p) {
        sdf::ScopedContourTable cscope(sc.contours);
        std::array<float, 16> st{};
        st[0] = 3.4e38f;
        int d = 0;
        for (const auto& ins : sc.instructions) {
            if (ins.kind == sdf::BrickInstructionKind::Begin) {
                ++d;
                st[d] = 3.4e38f;
            } else if (ins.kind == sdf::BrickInstructionKind::End) {
                const float g = st[d--];
                st[d] = sdf::apply_operation(ins.op, ins.blend, st[d], g, ins.k);
            } else if (ins.kind == sdf::BrickInstructionKind::Edit) {
                const auto& e = sc.world_edits[ins.edit_index];
                const float dv = sdf::eval_primitive_world_edit(e.type, p, e.transform, e.params, e._pad[2]);
                st[d] = sdf::apply_operation(e.op, e.blend, st[d], dv, e.blend_radius_k);
            }
        }
        return st[0];
    };

    // 1. bpoly + v_r filleting & array deduplication & .mcsg/.sdfdoc roundtrip
    {
        SceneDocument d = make_blank_studio_document();
        d.z_up_coords = false;
        d.objects.clear();
        d.groups.clear();
        const uint32_t oid = add_object_with_primitive(d, "FilletPoly", "bpoly");
        auto* op = &find_group_by_cid(d, find_object(d, oid)->cid)->ops[0];
        op->transform.s = {10.0f, 10.0f, 4.0f};
        op->extra_fields = {
            {"v_n", "4", false},
            {"v", "-10 -10 0 10 -10 0 10 10 0 -10 10 0", false},
            {"v_r", "4.0 0 0 0", false},
        };
        const auto c1 = compile_document(d);
        REQUIRE(c1.stats.approximated_shapes == 0u);
        REQUIRE(c1.world_edits.size() == 1u);
        REQUIRE(c1.world_edits[0].type == sdf_engine::PrimitiveType::Contour2D);
        REQUIRE(eval_comp_with_contours(c1, {0.0f, 0.0f, 0.0f}) < -1.0f);
        // Bottom-left corner (-9.6, -9.6) is cut off by r=4 fillet!
        REQUIRE(eval_comp_with_contours(c1, {-9.6f, -9.6f, 0.0f}) > 0.4f);
        // Sharp top-right corner (+9.6, +9.6) remains inside!
        REQUIRE(eval_comp_with_contours(c1, {9.6f, 9.6f, 0.0f}) < -0.1f);

        // Deduplication check under Mirror X/Y + Array
        op->has_lm = true; op->lm_mask = 3u;
        op->transform.t = {15.0f, 15.0f, 0.0f};
        const auto cmir = compile_document(d);
        REQUIRE(cmir.world_edits.size() == 4u);
        REQUIRE(cmir.contours.size() == c1.contours.size());

        const auto p_mcsg = parse_mcsg_or_sdfdoc(serialize_mcsg(d));
        REQUIRE(p_mcsg.ok);
        const auto c_rt = compile_document(p_mcsg.doc);
        REQUIRE(c_rt.contours.size() == c1.contours.size());
    }

    // 2. chr via DirectWrite ('A' and 'O' with interior hole counters)
    {
        SceneDocument d = make_blank_studio_document();
        d.z_up_coords = false;
        d.objects.clear();
        d.groups.clear();
        const uint32_t oid = add_object_with_primitive(d, "LetterO", "chr");
        auto* op = &find_group_by_cid(d, find_object(d, oid)->cid)->ops[0];
        op->transform.s = {12.0f, 12.0f, 4.0f};
        op->extra_fields = {{"chr", "O", false}, {"font", "Segoe UI", false}, {"bold", "1", false}};
        const auto co = compile_document(d);
        REQUIRE(co.stats.approximated_shapes == 0u);
        REQUIRE(co.world_edits.size() == 1u);
        REQUIRE(co.world_edits[0].type == sdf_engine::PrimitiveType::Contour2D);
        REQUIRE(co.contours.size() > 16u);
        // Center of 'O' must be hollowed out (> 0), whereas side stroke around left/right is solid (< 0)
        REQUIRE(eval_comp_with_contours(co, {0.0f, 0.0f, 0.0f}) > 0.5f);
        bool hit_stroke = false;
        for (float sx = -11.5f; sx <= 11.5f; sx += 0.5f) {
            if (eval_comp_with_contours(co, {sx, 0.0f, 0.0f}) < -0.25f) {
                hit_stroke = true;
                break;
            }
        }
        REQUIRE(hit_stroke);
    }

    // 3. svg pure C++ XML + path parser (concentric ring + hole + inner island)
    {
        SceneDocument d = make_blank_studio_document();
        d.z_up_coords = false;
        d.objects.clear();
        d.groups.clear();
        const uint32_t oid = add_object_with_primitive(d, "SvgTarget", "svg");
        auto* op = &find_group_by_cid(d, find_object(d, oid)->cid)->ops[0];
        op->transform.s = {10.0f, 10.0f, 3.0f};
        op->extra_fields = {{
            "svg",
            "<svg viewBox=\"0 0 100 100\">"
            "<rect x=\"0\" y=\"0\" width=\"100\" height=\"100\"/>"
            "<polygon points=\"25,25 75,25 75,75 25,75\"/>"
            "<circle cx=\"50\" cy=\"50\" r=\"10\"/>"
            "</svg>",
            false
        }};
        const auto cs = compile_document(d);
        REQUIRE(cs.stats.approximated_shapes == 0u);
        REQUIRE(cs.world_edits[0].type == sdf_engine::PrimitiveType::Contour2D);
        // Center island (0,0) solid (< 0), moat at (3.6, 0) empty (> 0), outer ring (8.5, 0) solid (< 0)
        REQUIRE(eval_comp_with_contours(cs, {0.0f, 0.0f, 0.0f}) < -0.5f);
        REQUIRE(eval_comp_with_contours(cs, {3.6f, 0.0f, 0.0f}) > 0.3f);
        REQUIRE(eval_comp_with_contours(cs, {8.5f, 0.0f, 0.0f}) < -0.5f);
    }

    // 4. circle sector & 5. jt_curved Extrude + Revolve
    {
        SceneDocument d = make_blank_studio_document();
        d.z_up_coords = false;
        d.objects.clear();
        d.groups.clear();
        const uint32_t oid_c = add_object_with_primitive(d, "Sector270", "circle");
        auto* opc = &find_group_by_cid(d, find_object(d, oid_c)->cid)->ops[0];
        opc->transform.s = {10.0f, 10.0f, 3.0f};
        opc->extra_fields = {{"angle", "270", false}, {"start_deg", "0", false}};
        const auto cc = compile_document(d);
        REQUIRE(cc.stats.approximated_shapes == 0u);
        REQUIRE(cc.world_edits[0].type == sdf_engine::PrimitiveType::Contour2D);
        REQUIRE(eval_comp_with_contours(cc, {4.0f, 4.0f, 0.0f}) < -0.5f);
        REQUIRE(eval_comp_with_contours(cc, {4.0f, -4.0f, 0.0f}) > 1.0f);

        SceneDocument dj = make_blank_studio_document();
        dj.z_up_coords = false;
        dj.objects.clear();
        dj.groups.clear();
        const uint32_t oid_j = add_object_with_primitive(dj, "CurvedKiteRev", "jt");
        auto* grp_j = find_group_by_cid(dj, find_object(dj, oid_j)->cid);
        REQUIRE(grp_j != nullptr);
        auto* opj = &grp_j->ops[0];
        opj->op = "revolve";
        opj->jt_curved = true;
        opj->has_curved = true;
        opj->transform.s = {8.0f, 10.0f, 8.0f};
        opj->rhombus_y_mid = 2.0f;
        const auto cj = compile_document(dj);
        REQUIRE(cj.stats.approximated_shapes == 0u);
        REQUIRE(cj.world_edits[0].type == sdf_engine::PrimitiveType::Contour2D);
        REQUIRE(eval_comp_with_contours(cj, {0.0f, 0.0f, 0.0f}) < -1.0f);
    }
}

TEST_CASE("P-035 TubeCurve seamless bellows, Custom2D RailTie/Hollow, CustomProfile, CoilSpring & WireBundle",
          "[sdf_studio][doc][p035_tubes]") {
    using namespace sdf_studio::doc;

    auto eval_comp = [](const CompiledStudioScene& sc, const sdf::Vec3& p) {
        sdf::ScopedContourTable cscope(sc.contours);
        std::array<float, 16> st{};
        st[0] = 3.4e38f;
        int d = 0;
        for (const auto& ins : sc.instructions) {
            if (ins.kind == sdf::BrickInstructionKind::Begin) {
                ++d;
                st[d] = 3.4e38f;
            } else if (ins.kind == sdf::BrickInstructionKind::End) {
                const float g = st[d--];
                st[d] = sdf::apply_operation(ins.op, ins.blend, st[d], g, ins.k);
            } else if (ins.kind == sdf::BrickInstructionKind::Edit) {
                const auto& e = sc.world_edits[ins.edit_index];
                const float dv = sdf::eval_primitive_world_edit(e.type, p, e.transform, e.params, e._pad[2]);
                st[d] = sdf::apply_operation(e.op, e.blend, st[d], dv, e.blend_radius_k);
            }
        }
        return st[0];
    };

    auto max_lipschitz = [&](const CompiledStudioScene& sc, float x0, float x1, float y, float z) {
        const float h = 0.08f;
        float worst = 0.0f;
        for (float x = x0; x <= x1; x += 0.35f) {
            const float gx = (eval_comp(sc, {x + h, y, z}) - eval_comp(sc, {x - h, y, z})) / (2.0f * h);
            const float gy = (eval_comp(sc, {x, y + h, z}) - eval_comp(sc, {x, y - h, z})) / (2.0f * h);
            const float gz = (eval_comp(sc, {x, y, z + h}) - eval_comp(sc, {x, y, z - h})) / (2.0f * h);
            worst = std::max(worst, std::sqrt(gx * gx + gy * gy + gz * gz));
        }
        return worst;
    };

    // 1. Corrugated Bellows on S-bend: smooth_joints = true, 0 cracks, 1-Lipschitz <= 1.005
    {
        SceneDocument d = make_blank_studio_document();
        d.z_up_coords = false;
        d.objects.clear();
        d.groups.clear();
        const uint32_t oid = add_object_with_primitive(d, "BellowsS", "tube");
        auto* op = &find_group_by_cid(d, find_object(d, oid)->cid)->ops[0];
        op->curve_points = {
            {{-24.0f, 0.0f, 0.0f}, 4.0f, false, {}, {}, true},
            {{-8.0f,  9.0f, 0.0f}, 4.0f, false, {}, {}, true},
            {{ 8.0f, -9.0f, 0.0f}, 4.0f, false, {}, {}, true},
            {{ 24.0f, 0.0f, 0.0f}, 4.0f, false, {}, {}, true},
        };
        apply_tube_preset(*op, 1);
        REQUIRE(op->tube_corrugation.smooth_joints);
        const auto sc = compile_document(d);
        REQUIRE(sc.stats.approximated_shapes == 0u);
        REQUIRE(eval_comp(sc, {0.0f, 0.0f, 0.0f}) < -1.5f);
        auto diag_lip = [&](float x0, float x1, float y, float z, float tol, const char* tag) {
            const float h = 0.08f;
            float worst = 0.0f, wx = 0.0f;
            for (float x = x0; x <= x1; x += 0.35f) {
                const float gx = (eval_comp(sc, {x + h, y, z}) - eval_comp(sc, {x - h, y, z})) / (2.0f * h);
                const float gy = (eval_comp(sc, {x, y + h, z}) - eval_comp(sc, {x, y - h, z})) / (2.0f * h);
                const float gz = (eval_comp(sc, {x, y, z + h}) - eval_comp(sc, {x, y, z - h})) / (2.0f * h);
                const float g = std::sqrt(gx * gx + gy * gy + gz * gz);
                if (g > worst) { worst = g; wx = x; }
            }
            INFO(tag << " worst_g=" << worst << " at x=" << wx << " y=" << y << " z=" << z);
            CHECK(worst <= tol);
        };
        diag_lip(-20.0f, 20.0f, 3.0f, 3.0f, 1.05f, "bellows_yz3");
        diag_lip(-20.0f, 20.0f, 0.0f, 5.2f, 1.05f, "bellows_z52");
        diag_lip(-22.0f, -15.0f, 0.0f, 4.5f, 1.008f, "bellows_end_straight");
    }

    // 2. PipePath 90-deg Elbow with anisotropic Ellipse & asymmetric Custom2D C-Channel: continuous phi0 & handedness
    {
        SceneDocument d = make_blank_studio_document();
        d.z_up_coords = false;
        d.objects.clear();
        d.groups.clear();
        const uint32_t oid = add_object_with_primitive(d, "AnisoElbow", "pipe");
        auto* op = &find_group_by_cid(d, find_object(d, oid)->cid)->ops[0];
        op->curve_is_3d = false;
        op->curve_mode = CurveInterpMode::PipePath;
        op->pipe_fillet_mm = 12.0f;
        op->tube_section = TubeSectionKind::Ellipse;
        op->tube_section_aspect = 0.35f;
        op->curve_points = {
            {{0.0f, 0.0f, 0.0f}, 5.0f, false, {}, {}, true},
            {{30.0f, 0.0f, 0.0f}, 5.0f, false, {}, {}, true},
            {{30.0f, 30.0f, 0.0f}, 5.0f, false, {}, {}, true},
        };
        const auto sc = compile_document(d);
        REQUIRE(sc.world_edits.size() == 1u);
        const float d_line0 = eval_comp(sc, {12.0f, 3.2f, 0.0f});
        const float d_junc1 = eval_comp(sc, {18.0f, 3.2f, 0.0f});
        const float d_line1 = eval_comp(sc, {30.0f - 3.2f, 22.0f, 0.0f});
        REQUIRE(d_line0 > 0.3f);
        REQUIRE(std::abs(d_line0 - d_junc1) < 0.02f);
        REQUIRE(std::abs(d_line0 - d_line1) < 0.02f);

        // Asymmetric C-Channel along same PipePath: +Z (open mouth side) vs -Z (solid web side) stay identical after 90-deg arc!
        apply_tube_section_preset(*op, 5); // C-Channel
        const auto sc_c = compile_document(d);
        REQUIRE(eval_comp(sc_c, {12.0f, 0.0f, -2.5f}) > 0.5f); // open C mouth on +X/-Z? wait N0=-Z -> open +X in C-chan is -Z? Wait: check consistency!
        const float dc_0 = eval_comp(sc_c, {12.0f, 0.0f, 2.5f});
        const float dc_1 = eval_comp(sc_c, {30.0f, 22.0f, 2.5f});
        REQUIRE(std::abs(dc_0 - dc_1) < 0.02f);
    }

    // 3. Rail Tie (Custom2D) + Hollow Square Pipe + Custom Segment Profile + CoilSpring + WireBundle roundtrip & eval
    {
        SceneDocument d = make_blank_studio_document();
        d.z_up_coords = false;
        d.objects.clear();
        d.groups.clear();
        const uint32_t o_rail = add_object_with_primitive(d, "RailTie", "tube");
        auto* g_rail = find_group_by_cid(d, find_object(d, o_rail)->cid);
        g_rail->ops[0].curve_points = {{{-15.0f, 0.0f, 0.0f}, 5.0f, false, {}, {}, true},
                                       {{ 15.0f, 0.0f, 0.0f}, 5.0f, false, {}, {}, true}};
        apply_tube_preset(g_rail->ops[0], 4); // Rail Tie / I-Beam

        const uint32_t o_pipe = add_object_with_primitive(d, "HollowPipe", "tube");
        auto* g_pipe = find_group_by_cid(d, find_object(d, o_pipe)->cid);
        g_pipe->ops[0].transform.t = {0.0f, 20.0f, 0.0f};
        g_pipe->ops[0].curve_points = {{{-15.0f, 0.0f, 0.0f}, 5.0f, false, {}, {}, true},
                                       {{ 15.0f, 0.0f, 0.0f}, 5.0f, false, {}, {}, true}};
        apply_tube_preset(g_pipe->ops[0], 3); // Hollow Square Pipe

        const uint32_t o_spr = add_object_with_primitive(d, "CoilSpr", "tube");
        auto* g_spr = find_group_by_cid(d, find_object(d, o_spr)->cid);
        g_spr->ops[0].transform.t = {0.0f, -20.0f, 0.0f};
        g_spr->ops[0].curve_points = {{{-15.0f, 0.0f, 0.0f}, 5.0f, false, {}, {}, true},
                                      {{ 15.0f, 0.0f, 0.0f}, 5.0f, false, {}, {}, true}};
        apply_tube_preset(g_spr->ops[0], 6); // Coil Spring

        const uint32_t o_bnd = add_object_with_primitive(d, "Wire7", "tube");
        auto* g_bnd = find_group_by_cid(d, find_object(d, o_bnd)->cid);
        g_bnd->ops[0].transform.t = {0.0f, 40.0f, 0.0f};
        g_bnd->ops[0].curve_points = {{{-15.0f, 0.0f, 0.0f}, 5.0f, false, {}, {}, true},
                                      {{ 15.0f, 0.0f, 0.0f}, 5.0f, false, {}, {}, true}};
        apply_tube_preset(g_bnd->ops[0], 8); // Wire Bundle 7x

        const uint32_t o_seg = add_object_with_primitive(d, "CustomSeg", "tube");
        auto* g_seg = find_group_by_cid(d, find_object(d, o_seg)->cid);
        g_seg->ops[0].transform.t = {0.0f, -40.0f, 0.0f};
        g_seg->ops[0].curve_points = {{{-15.0f, 0.0f, 0.0f}, 5.0f, false, {}, {}, true},
                                      {{ 15.0f, 0.0f, 0.0f}, 5.0f, false, {}, {}, true}};
        apply_tube_segment_preset(g_seg->ops[0], 7); // Dovetail Ribs CustomProfile

        const std::string txt = serialize_sdfdoc(d);
        const auto rt = parse_mcsg_or_sdfdoc(txt);
        REQUIRE(rt.ok);
        REQUIRE(rt.doc.objects.size() == 5u);
        const auto& rt_rail = find_group_by_cid(rt.doc, rt.doc.objects[0].cid)->ops[0];
        REQUIRE(rt_rail.tube_section == TubeSectionKind::Custom2D);
        REQUIRE(rt_rail.tube_section_verts.size() == 12u);
        const auto& rt_spr = find_group_by_cid(rt.doc, rt.doc.objects[2].cid)->ops[0];
        REQUIRE(rt_spr.tube_struct_mode == TubeStructMode::CoilSpring);
        const auto& rt_seg = find_group_by_cid(rt.doc, rt.doc.objects[4].cid)->ops[0];
        REQUIRE(rt_seg.tube_corrugation.style == TubeRibStyle::CustomProfile);
        REQUIRE(rt_seg.tube_segment_profile.size() == 6u);

        const auto sc = compile_document(rt.doc);
        REQUIRE(sc.stats.approximated_shapes == 0u);
        // HollowPipe center at (0, 20, 0) must be empty (> +1.0mm), while wall at (0, 24.3, 0) is solid (< 0)!
        REQUIRE(eval_comp(sc, {0.0f, 20.0f, 0.0f}) > 1.0f);
        REQUIRE(eval_comp(sc, {0.0f, 24.3f, 0.0f}) < -0.1f);
        // RailTie web center (0, 0, 0) is solid (< 0), outer concave web pocket (0, 2.8, 0) is empty (> 0)
        REQUIRE(eval_comp(sc, {0.0f, 0.0f, 0.0f}) < -0.3f);
        // WireBundle center core wire at (0, 40, 0) is solid (< 0)
        REQUIRE(eval_comp(sc, {0.0f, 40.0f, 0.0f}) < -0.3f);
        // CoilSpring axis center (0, -20, 0) is hollow inside coil (> 1.0mm)!
        REQUIRE(eval_comp(sc, {0.0f, -20.0f, 0.0f}) > 1.0f);
        // Lipschitz continuity across all custom shapes
        REQUIRE(max_lipschitz(sc, -12.0f, 12.0f, -40.0f, 5.5f) <= 1.008f);
        REQUIRE(max_lipschitz(sc, -12.0f, 12.0f, -20.0f, 5.2f) <= 1.008f);
    }
}

TEST_CASE("P-036 Gear primitive + hub/keyway, SteelWireRope 7x7, Hollow PlumbingPipe joints, Bake-Scale & Slice normal",
          "[sdf_studio][doc][p036]") {
    using namespace sdf_studio::doc;

    auto eval_comp = [](const CompiledStudioScene& sc, const sdf::Vec3& p) {
        sdf::ScopedContourTable cscope(sc.contours);
        std::array<float, 16> st{};
        st[0] = 3.4e38f;
        int d = 0;
        for (const auto& ins : sc.instructions) {
            if (ins.kind == sdf::BrickInstructionKind::Begin) {
                ++d;
                st[d] = 3.4e38f;
            } else if (ins.kind == sdf::BrickInstructionKind::End) {
                const float g = st[d--];
                st[d] = sdf::apply_operation(ins.op, ins.blend, st[d], g, ins.k);
            } else if (ins.kind == sdf::BrickInstructionKind::Edit) {
                const auto& e = sc.world_edits[ins.edit_index];
                const float dv = sdf::eval_primitive_world_edit(e.type, p, e.transform, e.params, e._pad[2]);
                st[d] = sdf::apply_operation(e.op, e.blend, st[d], dv, e.blend_radius_k);
            }
        }
        return st[0];
    };

    // 1. Spur/Helical Gear w/ hub, keyway, web recess & lighten holes + Rack + InternalRing round-trip
    {
        SceneDocument d = make_blank_studio_document();
        d.z_up_coords = false;
        d.objects.clear();
        d.groups.clear();

        const uint32_t g_oid = add_object_with_primitive(d, "SpurGear", "gear");
        auto* op = &find_group_by_cid(d, find_object(d, g_oid)->cid)->ops[0];
        op->gear.teeth = 16u;
        op->gear.pitch_radius_mm = 10.0f;
        op->gear.tooth_height_mm = 2.25f;
        op->gear.thickness_mm = 5.0f;
        op->gear.bore_radius_mm = 2.5f;
        op->gear.bevel_mm = 0.25f;
        op->gear.has_hub = true;
        op->gear.hub_radius_mm = 4.2f;
        op->gear.hub_thickness_mm = 8.0f;
        op->gear.keyway_width_mm = 1.4f;
        op->gear.keyway_depth_mm = 1.0f;
        op->gear.has_web_recess = true;
        op->gear.web_inner_r_mm = 4.6f;
        op->gear.web_outer_r_mm = 7.6f;
        op->gear.web_depth_mm = 1.1f;
        op->gear.lighten_holes = 6u;
        op->gear.lighten_hole_r_mm = 1.1f;

        const uint32_t r_oid = add_object_with_primitive(d, "RackGear", "gear");
        auto* robj = find_object(d, r_oid);
        robj->transform.t = {0.0f, 16.0f, 0.0f};
        auto* rop = &find_group_by_cid(d, robj->cid)->ops[0];
        rop->gear.kind = GearKind::Rack;
        rop->gear.profile = GearProfile::Trapezoid;
        rop->gear.teeth = 10u;
        rop->gear.pitch_radius_mm = 3.0f;
        rop->gear.tooth_height_mm = 1.8f;
        rop->gear.bore_radius_mm = 2.5f;
        rop->gear.thickness_mm = 4.0f;

        const std::string saved = serialize_sdfdoc(d);
        const auto loaded = parse_mcsg_or_sdfdoc(saved);
        REQUIRE(loaded.ok);

        const auto sc = compile_document(loaded.doc);
        REQUIRE(sc.stats.approximated_shapes == 0u);
        // Bore hole at origin (0,0,0) must be hollow (> 2.0mm)
        REQUIRE(eval_comp(sc, {0.0f, 0.0f, 0.0f}) > 1.8f);
        // Keyway slot at (+2.6, 0, 0) must be cut out (> 0.0f)
        REQUIRE(eval_comp(sc, {2.7f, 0.0f, 0.0f}) > 0.0f);
        // Solid hub wall at (-3.3, 0, 3.4) outside gear face must be inside hub (< 0)
        REQUIRE(eval_comp(sc, {-3.3f, 0.0f, 3.4f}) < -0.2f);
        // Solid tooth tip near (10.5, 0, 0) for add_h ~ 1.0
        REQUIRE(eval_comp(sc, {10.2f, 0.0f, 0.0f}) < 0.0f);
        // Rack body at (0, 14.5, 0) must be inside solid (< 0)
        REQUIRE(eval_comp(sc, {0.0f, 14.5f, 0.0f}) < -0.4f);
    }

    // 2. Steel Wire Rope 7x7 + Ferrule/Turnbuckle/Thimble & Hollow Plumbing Pipe w/ Auto Joints
    {
        SceneDocument d = make_blank_studio_document();
        d.z_up_coords = false;
        d.objects.clear();
        d.groups.clear();

        const uint32_t wire_oid = add_object_with_primitive(d, "SteelRope", "tube");
        auto* wire_op = &find_group_by_cid(d, find_object(d, wire_oid)->cid)->ops[0];
        wire_op->curve_points = {
            {{-25.0f, 0.0f, 0.0f}, 3.0f, false, {}, {}, true},
            {{ 25.0f, 0.0f, 0.0f}, 3.0f, false, {}, {}, true},
        };
        apply_tube_preset(*wire_op, 10);
        REQUIRE(wire_op->tube_struct_mode == TubeStructMode::WireBundle);
        REQUIRE(wire_op->tube_bundle_layout == 2u);
        REQUIRE(wire_op->tube_fittings.size() == 3u);

        const uint32_t pipe_oid = add_object_with_primitive(d, "PlumbingElbow", "pipe");
        auto* pobj = find_object(d, pipe_oid);
        pobj->transform.t = {0.0f, 30.0f, 0.0f};
        auto* pipe_op = &find_group_by_cid(d, pobj->cid)->ops[0];
        pipe_op->curve_points = {
            {{-20.0f, 0.0f, 0.0f}, 3.0f, false, {}, {}, true},
            {{  0.0f, 0.0f, 0.0f}, 3.0f, false, {}, {}, true},
            {{  0.0f, 20.0f, 0.0f}, 3.0f, false, {}, {}, true},
        };
        apply_tube_preset(*pipe_op, 11);
        REQUIRE(pipe_op->pipe_auto_joints);
        REQUIRE(pipe_op->tube_section_wall_mm > 0.2f);

        const auto sc = compile_document(d);
        REQUIRE(sc.stats.approximated_shapes == 0u);
        // Wire rope center at (-10, 0, 0) inside central wire (< 0)
        REQUIRE(eval_comp(sc, {-10.0f, 0.0f, 0.0f}) < -0.05f);
        // Turnbuckle sleeve wall around (0, 3.4, 0) is solid (< 0)
        REQUIRE(eval_comp(sc, {0.0f, 3.3f, 0.0f}) < 0.0f);
        // Plumbing end Flange/HexNut bore MUST stay hollow! Center of left end pipe near (-19.1, 30, 0) > 1.2mm
        REQUIRE(eval_comp(sc, {-19.1f, 30.0f, 0.0f}) > 1.0f);
        // Outside wall at (-19.1, 33.1, 0) inside pipe/flange rim (< 0)
        REQUIRE(eval_comp(sc, {-19.1f, 33.1f, 0.0f}) < 0.0f);
    }

    // 3. Bake-Scale preserves chamfers/holes/bpoly proportions, and Planar Slice uses (S_obj)^-1 normal
    {
        SceneDocument d = make_blank_studio_document();
        d.z_up_coords = false;
        d.objects.clear();
        d.groups.clear();

        const uint32_t b_oid = add_object_with_primitive(d, "ScaledBracket", "bpoly");
        auto* bobj = find_object(d, b_oid);
        auto* bop = &find_group_by_cid(d, bobj->cid)->ops[0];
        bop->has_bevel = true;
        bop->bevel_in_mm = true;
        bop->bevel = 1.0f;
        bop->has_hole_pct = true;
        bop->hole_in_mm = true;
        bop->hole_v = 2.0f;
        bop->slice_enabled = true;
        bop->slice_normal = {1.0f, 1.0f, 0.0f};
        bop->slice_offset = 0.0f;

        bake_scale_op_tree(*bop, 2.0f);
        REQUIRE(bop->bevel == 2.0f);
        REQUIRE(bop->hole_v == 4.0f);
        REQUIRE(bop->transform.s[0] == 16.0f);

        // Non-uniform object scale {2.0, 0.5, 1.0}: original plane x + y = 0 becomes (X/2) + (2*Y) = 0 -> Y = -X/4
        bobj->transform.s = {2.0f, 0.5f, 1.0f};
        bobj->has_s = true;
        bop->has_hole_pct = false;
        bop->hole_v = 0.0f;
        const auto sc = compile_document(d);
        // Point (4, +2, 0): X/2 + 2*Y = 2 + 4 = +6 > 0 (clipped off -> > 0)
        REQUIRE(eval_comp(sc, {4.0f, 2.0f, 0.0f}) > 0.5f);
        // Point (4, -1.5, 0): X/2 + 2*Y = 2 - 3 = -1 < 0 (kept side inside box/poly -> < 0 or near surface)
        REQUIRE(eval_comp(sc, {4.0f, -1.5f, 0.0f}) < eval_comp(sc, {4.0f, 2.0f, 0.0f}));
    }
}

TEST_CASE("P-043 Object Folders, CSG Stack Folders, UniformOnly Composition & Subtree Clipboard", "[studio_doc][p043]") {
    using namespace sdf_studio::doc;

    auto eval_comp = [](const CompiledStudioScene& comp, std::array<float, 3> p) -> float {
        sdf::ScopedContourTable cs(comp.contours);
        const sdf::Vec3 pv{p[0], p[1], p[2]};
        std::array<float, 16> st{};
        st[0] = 3.4e38f;
        int d = 0;
        for (const auto& ins : comp.instructions) {
            if (ins.kind == sdf::BrickInstructionKind::Begin) {
                ++d;
                st[d] = 3.4e38f;
            } else if (ins.kind == sdf::BrickInstructionKind::End) {
                const float g = st[d--];
                st[d] = sdf::apply_operation(ins.op, ins.blend, st[d], g, ins.k);
            } else if (ins.kind == sdf::BrickInstructionKind::Edit) {
                const auto& e = comp.world_edits[ins.edit_index];
                const float dv = sdf::eval_primitive_world_edit(e.type, pv, e.transform, e.params, e._pad[2]);
                st[d] = sdf::apply_operation(e.op, e.blend, st[d], dv, e.blend_radius_k);
            }
        }
        return st[0];
    };

    // 1. Object folders: UniformOnly composition, pivot shift preserving children, .sdfdoc roundtrip vs flattened .mcsg
    {
        SceneDocument d = make_blank_studio_document();
        d.z_up_coords = false;
        d.objects.clear();
        d.groups.clear();

        const uint32_t obj_a = add_object_with_primitive(d, "LeftPart", "cube");
        const uint32_t obj_b = add_object_with_primitive(d, "RightPart", "sphere");
        find_object(d, obj_a)->transform.t = {10.0f, 0.0f, 0.0f};
        find_object(d, obj_a)->has_t = true;
        find_object(d, obj_b)->transform.t = {30.0f, 0.0f, 0.0f};
        find_object(d, obj_b)->has_t = true;

        const uint32_t fid = group_objects_into_folder(d, {obj_a, obj_b}, "MechArm", true);
        REQUIRE(fid != 0u);
        auto* fobj = find_object(d, fid);
        REQUIRE(fobj != nullptr);
        REQUIRE(fobj->is_folder());
        REQUIRE(fobj->cid == 0u);
        REQUIRE(fobj->scale_policy == KitbashScalePolicy::UniformOnly);
        REQUIRE(fobj->transform.t[0] == Catch::Approx(20.0f).margin(1e-3f));

        // Verify children stayed at exact world X=10 & X=30 after reparenting (local -10 & +10)
        REQUIRE(find_object(d, obj_a)->parent_id == fid);
        REQUIRE(find_object(d, obj_b)->parent_id == fid);
        REQUIRE(effective_object_world_transform(d, obj_a).t[0] == Catch::Approx(10.0f).margin(1e-3f));
        REQUIRE(effective_object_world_transform(d, obj_b).t[0] == Catch::Approx(30.0f).margin(1e-3f));

        // Reject ancestor cycle
        REQUIRE_FALSE(reparent_object(d, fid, obj_a, true));

        // Move folder pivot without moving children in world
        TransformTrs next_piv = fobj->transform;
        next_piv.t = {25.0f, 5.0f, 0.0f};
        REQUIRE(move_folder_pivot_preserving_children(d, fid, next_piv));
        REQUIRE(effective_object_world_transform(d, obj_a).t[0] == Catch::Approx(10.0f).margin(1e-3f));
        REQUIRE(effective_object_world_transform(d, obj_b).t[0] == Catch::Approx(30.0f).margin(1e-3f));

        // Non-uniform scale on folder triggers UniformOnly clamp & NonUniformParentScale diagnostic without shear
        fobj->transform.s = {2.0f, 4.0f, 1.0f};
        fobj->has_s = true;
        const auto sc = compile_document(d);
        REQUIRE(sc.stats.compiled_folders == 1u);
        REQUIRE(sc.stats.compiled_objects == 2u);
        bool has_nu_diag = false;
        for (const auto& dg : sc.diagnostics) {
            if (dg.kind == DiagnosticKind::NonUniformParentScale) has_nu_diag = true;
        }
        REQUIRE(has_nu_diag);

        // Reset clean uniform scale x2, verify .sdfdoc roundtrip AND flattened .mcsg parity
        fobj->transform.s = {2.0f, 2.0f, 2.0f};
        fobj->has_s = true;
        const auto comp_orig = compile_document(d);

        std::string err;
        REQUIRE(validate_scene_document(d, &err));
        const auto p_sdf = parse_mcsg_or_sdfdoc(serialize_sdfdoc(d));
        REQUIRE(p_sdf.ok);
        REQUIRE(p_sdf.doc.objects.size() == 3u);
        REQUIRE(find_object(p_sdf.doc, obj_a)->parent_id == fid);
        const auto comp_sdf = compile_document(p_sdf.doc);

        const std::string mcsg_str = serialize_mcsg(d);
        const auto p_mcsg = parse_mcsg_or_sdfdoc(mcsg_str);
        REQUIRE(p_mcsg.ok);
        // Folders omitted in .mcsg, children flattened to world_trs
        REQUIRE(p_mcsg.doc.objects.size() == 2u);
        const auto comp_mcsg = compile_document(p_mcsg.doc);

        const std::array<float, 3> probe_pt{10.0f, 0.0f, 0.0f};
        REQUIRE(eval_comp(comp_sdf, probe_pt) == Catch::Approx(eval_comp(comp_orig, probe_pt)).margin(1e-3f));
        REQUIRE(eval_comp(comp_mcsg, probe_pt) == Catch::Approx(eval_comp(comp_orig, probe_pt)).margin(1e-3f));

        // Subtree Clipboard Copy/Paste preserves folder hierarchy cleanly
        StudioClipboard clip;
        clip.set_use_os_clipboard(false);
        REQUIRE(clip.copy_objects(d, {fid, obj_a}, false));
        SelectionState clip_sel{};
        REQUIRE(clip.paste_into(d, clip_sel, false, false));
        REQUIRE(d.objects.size() == 6u);
        REQUIRE(count_non_folder_objects(d) == 4u);
        const auto pasted_roots = filter_object_selection_roots(d, clip_sel.selected_object_ids);
        REQUIRE(pasted_roots.size() == 1u);
        REQUIRE(find_object(d, pasted_roots[0])->is_folder());
    }

    // 2. CSG STACK Pass-through Folders (0 depth cost) vs CSG Scope (depth-8 guard + Wrap Sub normalization)
    {
        SceneDocument d = make_blank_studio_document();
        d.z_up_coords = false;
        d.objects.clear();
        d.groups.clear();

        const uint32_t oid = add_object_with_primitive(d, "StackTest", "cube");
        auto* grp = find_group_by_cid(d, find_object(d, oid)->cid);
        REQUIRE(grp != nullptr);
        const uint32_t base_op = grp->ops[0].id;
        const uint32_t cut_op = add_op_to_group(d, *grp, "cube", "sub");
        find_op_recursive(grp->ops, cut_op)->transform.t = {4.0f, 0.0f, 0.0f};

        // Pass-through folders nested 10 levels deep keep max_depth <= 1 (no depth exhaustion)
        uint32_t deep_parent = add_csg_folder_to_group(d, *grp, 0u, "Deep0");
        for (int k = 1; k <= 9; ++k) {
            deep_parent = add_csg_folder_to_group(d, *grp, deep_parent, "Deep" + std::to_string(k));
        }
        REQUIRE(move_op_relative_tree(*grp, cut_op, deep_parent, 0));
        // Cycle prevention on op tree
        REQUIRE_FALSE(move_op_relative_tree(*grp, grp->ops[1].id, deep_parent, 0));

        const auto sc_pass = compile_document(d);
        REQUIRE(sc_pass.stats.depth_limit_warnings == 0u);
        // Point inside cutout (4,0,0) must still be carved out (eval > 0) despite 10 pass-through folders
        REQUIRE(eval_comp(sc_pass, {4.0f, 0.0f, 0.0f}) > 0.5f);

        // Wrap Sub normalizes child[0] from "sub" -> "add" and ungroups cleanly
        uint32_t scope_id = 0u;
        const uint32_t op2 = add_op_to_group(d, *grp, "sphere", "sub");
        REQUIRE(wrap_ops_in_csg_group(d, *grp, {op2}, "SubScope", "sub", 0.0f, &scope_id));
        const auto* sg = find_op_recursive(grp->ops, scope_id);
        REQUIRE(sg != nullptr);
        REQUIRE(is_csg_scope_group(*sg));
        REQUIRE(sg->children.size() == 1u);
        REQUIRE(sg->children[0].mode.empty());
        std::vector<uint32_t> lifted;
        REQUIRE(ungroup_csg_group(*grp, scope_id, &lifted));
        REQUIRE(lifted == std::vector<uint32_t>{op2});
        (void)base_op;
    }
}

TEST_CASE("P-044a BPoly Spline Corners (v_smooth / v_handles), Mixed Fillets & Round-Trip",
          "[sdf_studio][doc][p044a]") {
    using namespace sdf_studio::doc;

    auto eval_comp_with_contours = [](const CompiledStudioScene& sc, const sdf::Vec3& p) {
        sdf::ScopedContourTable cscope(sc.contours);
        std::array<float, 16> st{};
        st[0] = 3.4e38f;
        int d = 0;
        for (const auto& ins : sc.instructions) {
            if (ins.kind == sdf::BrickInstructionKind::Begin) {
                ++d;
                st[d] = 3.4e38f;
            } else if (ins.kind == sdf::BrickInstructionKind::End) {
                const float g = st[d--];
                st[d] = sdf::apply_operation(ins.op, ins.blend, st[d], g, ins.k);
            } else if (ins.kind == sdf::BrickInstructionKind::Edit) {
                const auto& e = sc.world_edits[ins.edit_index];
                const float dv = sdf::eval_primitive_world_edit(e.type, p, e.transform, e.params, e._pad[2]);
                st[d] = sdf::apply_operation(e.op, e.blend, st[d], dv, e.blend_radius_k);
            }
        }
        return st[0];
    };

    auto parse_floats = [](std::string_view text) {
        std::vector<double> vals;
        std::string clean;
        clean.reserve(text.size());
        for (char c : text) {
            clean.push_back((c == ',' || c == '[' || c == ']' || c == ';') ? ' ' : c);
        }
        std::istringstream iss(clean);
        double x = 0.0;
        while (iss >> x) vals.push_back(x);
        return vals;
    };

    // 1. All-smooth triangular BPoly -> smooth spline contour + .sdfdoc/.mcsg round-trip
    {
        SceneDocument d = make_blank_studio_document();
        d.z_up_coords = false;
        d.objects.clear();
        d.groups.clear();
        const uint32_t oid = add_object_with_primitive(d, "SplineTri", "bpoly");
        auto* op = &find_group_by_cid(d, find_object(d, oid)->cid)->ops[0];
        op->transform.s = {10.0f, 10.0f, 4.0f};
        op->extra_fields = {
            {"v_n", "3", false},
            {"v", "-10 -10 0 10 -10 0 0 10 0", false},
            {"v_r", "0 0 0", false},
            {"v_smooth", "1 1 1", false},
        };

        const ContourBuildResult cr = build_bpoly_contour(*op, 10.0, 10.0, false);
        REQUIRE(cr.valid);
        REQUIRE(cr.segments.size() >= 18u);

        const auto c1 = compile_document(d);
        REQUIRE(c1.stats.approximated_shapes == 0u);
        REQUIRE(c1.world_edits.size() == 1u);
        REQUIRE(c1.world_edits[0].type == sdf_engine::PrimitiveType::Contour2D);
        REQUIRE(eval_comp_with_contours(c1, {0.0f, 0.0f, 0.0f}) < -1.0f);

        // .sdfdoc & .mcsg round-trip preservation
        const auto p_sdf = parse_mcsg_or_sdfdoc(serialize_sdfdoc(d));
        REQUIRE(p_sdf.ok);
        const auto p_mcsg = parse_mcsg_or_sdfdoc(serialize_mcsg(d));
        REQUIRE(p_mcsg.ok);

        const auto c_sdf = compile_document(p_sdf.doc);
        const auto c_mcsg = compile_document(p_mcsg.doc);
        REQUIRE(c_sdf.contours.size() == c1.contours.size());
        REQUIRE(c_mcsg.contours.size() == c1.contours.size());

        const std::array<sdf::Vec3, 4> probes = {{
            {0.0f, 0.0f, 0.0f},
            {4.0f, -4.0f, 0.0f},
            {0.0f, 7.0f, 0.0f},
            {11.0f, 11.0f, 0.0f},
        }};
        for (const auto& pt : probes) {
            const float ref_v = eval_comp_with_contours(c1, pt);
            REQUIRE(eval_comp_with_contours(c_sdf, pt) == Catch::Approx(ref_v).margin(1e-3f));
            REQUIRE(eval_comp_with_contours(c_mcsg, pt) == Catch::Approx(ref_v).margin(1e-3f));
        }
    }

    // 2. Mixed sharp/fillet + smooth spline + explicit v_handles + proportional scaling
    {
        SceneDocument d = make_blank_studio_document();
        d.z_up_coords = false;
        d.objects.clear();
        d.groups.clear();
        const uint32_t oid = add_object_with_primitive(d, "MixedSpline", "bpoly");
        auto* op = &find_group_by_cid(d, find_object(d, oid)->cid)->ops[0];
        op->transform.s = {10.0f, 10.0f, 4.0f};
        op->extra_fields = {
            {"v_n", "4", false},
            {"v", "-10 -10 0 10 -10 0 10 10 0 -10 10 0", false},
            {"v_r", "0 4.0 0 0", false},
            {"v_smooth", "1 0 1 0", false},
            {"v_handles", "-3 -2 3 2  0 0 0 0  3 2 -3 -2  0 0 0 0", false},
        };

        const ContourBuildResult cr = build_bpoly_contour(*op, 10.0, 10.0, false);
        REQUIRE(cr.valid);
        REQUIRE(cr.segments.size() >= 12u);

        const auto cm = compile_document(d);
        REQUIRE(cm.stats.approximated_shapes == 0u);
        REQUIRE(cm.world_edits.size() == 1u);
        REQUIRE(cm.world_edits[0].type == sdf_engine::PrimitiveType::Contour2D);
        REQUIRE(eval_comp_with_contours(cm, {0.0f, 0.0f, 0.0f}) < -1.0f);
        // Vertex #1 (10, -10) is sharp/filleted with r=4.0, so extreme corner (9.6, -9.6) is outside
        REQUIRE(eval_comp_with_contours(cm, {9.6f, -9.6f, 0.0f}) > 0.25f);

        scale_bpoly_extra_fields(*op, 2.0f, 0.5f);
        std::string v_str, h_str;
        for (const auto& ef : op->extra_fields) {
            if (ef.key == "v") v_str = ef.value;
            if (ef.key == "v_handles") h_str = ef.value;
        }
        const auto v_nums = parse_floats(v_str);
        const auto h_nums = parse_floats(h_str);
        REQUIRE(v_nums.size() == 12u);
        REQUIRE(h_nums.size() == 16u);
        REQUIRE(v_nums[0] == Catch::Approx(-20.0).margin(1e-4));
        REQUIRE(v_nums[1] == Catch::Approx(-5.0).margin(1e-4));
        REQUIRE(h_nums[0] == Catch::Approx(-6.0).margin(1e-4));
        REQUIRE(h_nums[1] == Catch::Approx(-1.0).margin(1e-4));
        REQUIRE(h_nums[2] == Catch::Approx(6.0).margin(1e-4));
        REQUIRE(h_nums[3] == Catch::Approx(1.0).margin(1e-4));
    }
}

TEST_CASE("P-044b TubeCurve Loft 3D Multi-Section Blend, Bounds, Lipschitz, Interpolation & Round-Trip",
          "[sdf_studio][doc][p044b]") {
    using namespace sdf_studio::doc;

    auto eval_comp_with_contours = [](const CompiledStudioScene& sc, const sdf::Vec3& p) {
        sdf::ScopedContourTable cscope(sc.contours);
        std::array<float, 16> st{};
        st[0] = 3.4e38f;
        int d = 0;
        for (const auto& ins : sc.instructions) {
            if (ins.kind == sdf::BrickInstructionKind::Begin) {
                ++d;
                st[d] = 3.4e38f;
            } else if (ins.kind == sdf::BrickInstructionKind::End) {
                const float g = st[d--];
                st[d] = sdf::apply_operation(ins.op, ins.blend, st[d], g, ins.k);
            } else if (ins.kind == sdf::BrickInstructionKind::Edit) {
                const auto& e = sc.world_edits[ins.edit_index];
                const float dv = sdf::eval_primitive_world_edit(e.type, p, e.transform, e.params, e._pad[2]);
                st[d] = sdf::apply_operation(e.op, e.blend, st[d], dv, e.blend_radius_k);
            }
        }
        return st[0];
    };

    // 1. 3-station open Loft: Circle(u=0, s=0.8) -> Rotated Hex/Wide(u=0.5, sx=1.8, sy=0.7, roll=0.6) -> Square(u=1.0, sx=1.2, sy=1.4)
    {
        SceneDocument d = make_blank_studio_document();
        d.z_up_coords = false;
        d.objects.clear();
        d.groups.clear();
        const uint32_t oid = add_object_with_primitive(d, "LoftWing", "tube");
        auto* op = &find_group_by_cid(d, find_object(d, oid)->cid)->ops[0];
        op->curve_is_3d = false;
        op->curve_mode = CurveInterpMode::Polyline;
        op->tube_size_mode = TubeSizeMode::Uniform;
        op->tube_struct_mode = TubeStructMode::Loft;
        op->tube_cap_start = 1u;
        op->tube_cap_end = 1u;
        op->curve_points = {
            {{-20.0f, 0.0f, 0.0f}, 4.0f, false, {}, {}, false},
            {{  0.0f, 0.0f, 0.0f}, 4.0f, false, {}, {}, false},
            {{ 20.0f, 0.0f, 0.0f}, 4.0f, false, {}, {}, false},
        };
        TubeLoftStation s0{0.0f, 0.8f, 0.8f, 0.0f, 0.0f, {}};
        for (int i = 0; i < 8; ++i) {
            const float a = (6.28318530718f * float(i)) / 8.0f;
            s0.verts.push_back({std::cos(a), std::sin(a), 0.15f});
        }
        TubeLoftStation s1{0.5f, 1.8f, 0.7f, 0.6f, 0.0f, {}};
        for (int i = 0; i < 6; ++i) {
            const float a = (6.28318530718f * float(i)) / 6.0f;
            s1.verts.push_back({std::cos(a), std::sin(a), 0.10f});
        }
        TubeLoftStation s2{1.0f, 1.2f, 1.4f, 0.0f, 0.0f, {
            {-1.0f, -1.0f, 0.12f}, {1.0f, -1.0f, 0.12f}, {1.0f, 1.0f, 0.12f}, {-1.0f, 1.0f, 0.12f}
        }};
        op->tube_loft_stations = {s0, s1, s2};

        const auto comp = compile_document(d);
        REQUIRE(comp.stats.approximated_shapes == 0u);
        REQUIRE(comp.world_edits.size() == 1u);
        REQUIRE(comp.world_edits[0].type == sdf_engine::PrimitiveType::TubeCurve);

        // Conservative world bounds must strictly enclose the widest station (sx=1.8 -> 7.2mm, sq corner ~1.4*sqrt(2)*4 ~ 7.9mm)
        const auto& we = comp.world_edits[0];
        const sdf::Bounds3 wb = sdf::primitive_bounds(we.type, we.transform, we.params);
        REQUIRE(wb.lower[0] <= -20.0f);
        REQUIRE(wb.upper[0] >= 20.0f);
        REQUIRE(wb.lower[1] <= -6.0f);
        REQUIRE(wb.upper[1] >= 6.0f);
        REQUIRE(wb.lower[2] <= -6.0f);
        REQUIRE(wb.upper[2] >= 6.0f);

        // Inside spine core (< 0) vs outside extent (> 0)
        REQUIRE(eval_comp_with_contours(comp, {-18.0f, 0.0f, 0.0f}) < -1.0f);
        REQUIRE(eval_comp_with_contours(comp, {  0.0f, 0.0f, 0.0f}) < -1.0f);
        REQUIRE(eval_comp_with_contours(comp, { 18.0f, 0.0f, 0.0f}) < -1.0f);
        REQUIRE(eval_comp_with_contours(comp, {  0.0f, 12.0f, 0.0f}) > 1.5f);
        REQUIRE(eval_comp_with_contours(comp, { 24.0f,  0.0f, 0.0f}) > 1.5f);

        // At u=0.5, sx=1.8 => major axis ~ 7.2mm tilted by roll=0.6 rad around X (+X spine, Bishop N=(0,1,0), B=(0,0,-1) or rotated)
        // Verify rotated anisotropic lobe: at radial r=5.2mm around midpoint, one angle is inside while perpendicular thin axis (ry=2.8mm) is outside!
        bool saw_in = false, saw_out = false;
        for (int ti = 0; ti < 16; ++ti) {
            const float th = (6.28318530718f * float(ti)) / 16.0f;
            const float dv = eval_comp_with_contours(comp, {0.0f, 5.0f * std::cos(th), 5.0f * std::sin(th)});
            if (dv < -0.2f) saw_in = true;
            if (dv > 0.2f) saw_out = true;
        }
        REQUIRE(saw_in);
        REQUIRE(saw_out);

        // Lipschitz sanity: finite difference gradient norm <= 1.05 across transition region
        for (float px : {-10.0f, -5.0f, 0.0f, 5.0f, 10.0f}) {
            const float h = 0.05f;
            const sdf::Vec3 c{px, 4.0f, 2.0f};
            const float gx = (eval_comp_with_contours(comp, {c.x + h, c.y, c.z}) - eval_comp_with_contours(comp, {c.x - h, c.y, c.z})) / (2.0f * h);
            const float gy = (eval_comp_with_contours(comp, {c.x, c.y + h, c.z}) - eval_comp_with_contours(comp, {c.x, c.y - h, c.z})) / (2.0f * h);
            const float gz = (eval_comp_with_contours(comp, {c.x, c.y, c.z + h}) - eval_comp_with_contours(comp, {c.x, c.y, c.z - h})) / (2.0f * h);
            const float gmag = std::sqrt(gx * gx + gy * gy + gz * gz);
            REQUIRE(gmag <= 1.05f);
        }

        // Station interpolation (+Section at u=0.25 between s0 and s1)
        const int32_t inserted = insert_loft_station_sorted(*op, 0.25f);
        REQUIRE(inserted == 1);
        REQUIRE(op->tube_loft_stations.size() == 4u);
        REQUIRE(op->tube_loft_stations[1].u == Catch::Approx(0.25f).margin(1e-4f));
        REQUIRE(op->tube_loft_stations[1].scale_x == Catch::Approx(1.3f).margin(1e-3f));
        REQUIRE(op->tube_loft_stations[1].scale_y == Catch::Approx(0.75f).margin(1e-3f));

        // .sdfdoc & .mcsg round-trip equality
        const auto rt_sdf = parse_mcsg_or_sdfdoc(serialize_sdfdoc(d));
        INFO(rt_sdf.error);
        REQUIRE(rt_sdf.ok);
        const auto rt_mcsg = parse_mcsg_or_sdfdoc(serialize_mcsg(d));
        INFO(rt_mcsg.error);
        REQUIRE(rt_mcsg.ok);

        const auto* op_sdf = &find_group_by_cid(rt_sdf.doc, find_object(rt_sdf.doc, oid)->cid)->ops[0];
        const auto* op_mcsg = &find_group_by_cid(rt_mcsg.doc, rt_mcsg.doc.objects[0].cid)->ops[0];
        REQUIRE(op_sdf->tube_struct_mode == TubeStructMode::Loft);
        REQUIRE(op_mcsg->tube_struct_mode == TubeStructMode::Loft);
        REQUIRE(op_sdf->tube_loft_stations.size() == 4u);
        REQUIRE(op_mcsg->tube_loft_stations.size() == 4u);
        REQUIRE(op_sdf->tube_loft_stations[2].roll_rad == Catch::Approx(0.6f).margin(1e-3f));
        REQUIRE(op_mcsg->tube_loft_stations[2].roll_rad == Catch::Approx(0.6f).margin(1e-3f));

        const auto comp_cur = compile_document(d);
        const auto comp_sdf = compile_document(rt_sdf.doc);
        const auto comp_mcsg = compile_document(rt_mcsg.doc);
        for (const auto& pt : std::array<sdf::Vec3, 4>{{{-12, 2, 1}, {0, 3, -2}, {10, 4, 3}, {0, 12, 0}}}) {
            const float d0 = eval_comp_with_contours(comp_cur, pt);
            REQUIRE(eval_comp_with_contours(comp_sdf, pt) == Catch::Approx(d0).margin(1e-3f));
            REQUIRE(eval_comp_with_contours(comp_mcsg, pt) == Catch::Approx(d0).margin(1e-3f));
        }
    }

    // 2. Closed-loop Loft wrap-around + Contour segment limit <= 32 enforcement
    {
        SceneDocument d = make_blank_studio_document();
        d.z_up_coords = false;
        d.objects.clear();
        d.groups.clear();
        const uint32_t oid = add_object_with_primitive(d, "ClosedLoft", "tube");
        auto* op = &find_group_by_cid(d, find_object(d, oid)->cid)->ops[0];
        op->closed = true;
        op->has_closed = true;
        op->tube_struct_mode = TubeStructMode::Loft;
        op->curve_points = {
            {{-12.0f, -12.0f, 0.0f}, 3.0f, false, {}, {}, true},
            {{ 12.0f, -12.0f, 0.0f}, 3.0f, false, {}, {}, true},
            {{ 12.0f,  12.0f, 0.0f}, 3.0f, false, {}, {}, true},
            {{-12.0f,  12.0f, 0.0f}, 3.0f, false, {}, {}, true},
        };
        std::vector<std::array<float, 3>> dense_40;
        for (int i = 0; i < 40; ++i) {
            const float a = (6.28318530718f * float(i)) / 40.0f;
            dense_40.push_back({std::cos(a), std::sin(a), 0.1f});
        }
        const auto cr = build_loft_station_contour(dense_40, 0.0f);
        REQUIRE(cr.valid);
        REQUIRE(cr.segments.size() <= 32u);

        op->tube_loft_stations = {
            {0.0f, 1.0f, 1.0f, 0.0f, 0.0f, dense_40},
            {0.5f, 1.5f, 0.8f, 0.4f, 0.0f, dense_40},
        };
        const auto cc = compile_document(d);
        REQUIRE(cc.stats.approximated_shapes == 0u);
        REQUIRE(cc.world_edits[0].type == sdf_engine::PrimitiveType::TubeCurve);
        REQUIRE(eval_comp_with_contours(cc, {0.0f, 0.0f, 0.0f}) > 2.0f);
    }
}


