#include "lod_fp32_render.h"
#include "bench_guard.h"
#include "dirty_region.h"
#include "sdf_bounds.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <vector>

namespace {

sdf_engine::Edit make_edit(sdf_engine::PrimitiveType type,
                           sdf_engine::Operation op,
                           sdf_engine::BlendMode blend,
                           float blend_k,
                           std::array<float, 3> pos,
                           std::array<float, 8> params,
                           float yaw_rad = 0.0f) {
    sdf_engine::Edit e{};
    e.type = type;
    e.op = op;
    e.blend = blend;
    e.blend_radius_k = blend_k;
    const float h = 0.5f * yaw_rad;
    e.transform = sdf::make_transform({pos[0], pos[1], pos[2]}, {0.0f, std::sin(h), 0.0f, std::cos(h)}, 1.0f);
    for (int i = 0; i < 8; ++i) e.params[i] = params[i];
    return e;
}

sdf_lod::LodCameraParams make_cam(std::array<float, 3> eye, std::array<float, 3> target, uint32_t w, uint32_t h) {
    auto norm3 = [](std::array<float, 3> v) {
        const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        return std::array<float, 3>{v[0] / l, v[1] / l, v[2] / l};
    };
    auto cross3 = [](std::array<float, 3> a, std::array<float, 3> b) {
        return std::array<float, 3>{a[1] * b[2] - a[2] * b[1],
                                    a[2] * b[0] - a[0] * b[2],
                                    a[0] * b[1] - a[1] * b[0]};
    };
    const auto fwd = norm3({target[0] - eye[0], target[1] - eye[1], target[2] - eye[2]});
    const auto rgt = norm3(cross3(fwd, {0.0f, 1.0f, 0.0f}));
    const auto up = cross3(rgt, fwd);
    const float fov = 0.36397023f; // tan(20 deg)
    const float aspect = float(w) / float(h);
    sdf_lod::LodCameraParams cam{};
    cam.eye = eye;
    cam.forward = fwd;
    cam.right = rgt;
    cam.up = up;
    cam.proj_scale_x = fov * aspect;
    cam.proj_scale_y = fov;
    cam.far_t = 2000.0f;
    cam.lod_scale = 1.0f;
    return cam;
}

std::vector<sdf::BrickInstruction> flat_instructions(const std::vector<sdf_engine::Edit>& edits) {
    std::vector<sdf::BrickInstruction> inst;
    inst.reserve(edits.size());
    for (uint32_t i = 0; i < uint32_t(edits.size()); ++i) {
        inst.push_back({sdf::BrickInstructionKind::Edit, i, edits[i].op, edits[i].blend, edits[i].blend_radius_k});
    }
    return inst;
}

std::vector<sdf_engine::Edit> make_200mm_mechanic_scene(uint32_t extra_bolts = 200u) {
    // 200 x 120 x 24 mm chamfered base plate + moveable 20 mm bore (index 1) + corner bores & bolts
    std::vector<sdf_engine::Edit> edits;
    edits.reserve(2 + extra_bolts);
    edits.push_back(make_edit(sdf_engine::PrimitiveType::RoundedBox, sdf_engine::Operation::Union,
                              sdf_engine::BlendMode::None, 0.0f,
                              {0.0f, 0.0f, 0.0f}, {200.0f, 120.0f, 24.0f, 3.0f, 0, 0, 0, 0}));
    // Index 1: 20 mm moveable chamfered cylindrical cutout along Z (via yaw/axis? Box 20x20x30 works cleanly too)
    edits.push_back(make_edit(sdf_engine::PrimitiveType::Box, sdf_engine::Operation::Difference,
                              sdf_engine::BlendMode::Chamfer, 1.5f,
                              {-30.0f, 0.0f, 0.0f}, {20.0f, 20.0f, 32.0f, 0, 0, 0, 0, 0}));
    for (uint32_t i = 0; i < extra_bolts; ++i) {
        const float col = float(i % 20) - 9.5f;
        const float row = float(i / 20) - 4.5f;
        const float x = col * 9.0f;
        const float y = row * 10.0f;
        edits.push_back(make_edit(sdf_engine::PrimitiveType::Cylinder, sdf_engine::Operation::Union,
                                  sdf_engine::BlendMode::Smooth, 0.6f,
                                  {x, y, -12.0f}, {1.8f, 4.0f, 0, 0, 0, 0, 0, 0}));
    }
    return edits;
}

void test_dirty_region_correctness(BenchGpuBudget& budget) {
    auto edits = make_200mm_mechanic_scene(64u);
    auto inst = flat_instructions(edits);

    sdf_lod::LodSceneConfig cfg{};
    cfg.min_coarse_level = 5;
    cfg.max_coarse_level = 7;
    cfg.max_coarse_bricks = 4096;
    cfg.min_lod_level = 2;
    const auto scene = sdf_lod::build_lod_scene_data(edits, inst, cfg);

    sdf_lod::LodRendererOptions opt{};
    opt.slot_shift_x = 5; opt.slot_shift_y = 5; opt.slot_count_z = 32; // 32768 slots
    opt.meta_pool_cap = 65536;
    opt.hash_table_pow2 = 17;
    opt.max_bake_per_frame = 2048;
    sdf_lod::LodFp32Renderer renderer(512, 512, opt);
    renderer.set_scene(scene, &budget);

    auto cam = make_cam({0.0f, 0.0f, -260.0f}, {0.0f, 0.0f, 0.0f}, 512, 512);
    sdf_lod::LodStepStats st{};
    renderer.converge(cam, 64, &st, &budget);

    // Move edit[1] (20 mm chamfered bore) from x=-30 to x=+25 via DirtyBounds incremental update!
    sdf_engine::Edit moved = edits[1];
    moved.transform.position[0] = 25.0f;
    moved.transform.position[1] = 10.0f;
    const std::pair<uint32_t, sdf_engine::Edit> patch{1u, moved};
    const auto inc = renderer.update_edits_incremental(std::span(&patch, 1), true, &budget);
    if (inc.fell_back_to_full) {
        throw std::runtime_error("Small 20 mm edit unexpectedly fell back to full rebuild");
    }
    if (inc.select_overflow != 0u) {
        throw std::runtime_error("Incremental select overflow: " + std::to_string(inc.select_overflow));
    }
    if (inc.dirty_jobs == 0u || inc.dirty_jobs > 4096u) {
        throw std::runtime_error("Unexpected dirty job count: " + std::to_string(inc.dirty_jobs));
    }

    // Freeze streaming immediately! All resident dirty levels MUST already be baked & accurate.
    cam.freeze_stream = true;
    cam.run_error_pass = true;
    cam.error_full_frame = true;
    const auto after = renderer.render_step(cam, true, false, nullptr, &budget);
    std::vector<sdf_lod::LodDiagPixel> diag;
    renderer.readback_frame(nullptr, &diag);

    const double err_ratio = after.error_checked > 0 ? double(after.error_within_half) / double(after.error_checked) : 0.0;
    if (err_ratio < 0.995) {
        throw std::runtime_error("Incremental frozen-stream ErrorVsOracle below 99.5%: " +
                                 std::to_string(after.error_within_half) + "/" + std::to_string(after.error_checked));
    }

    // Test structural add/remove path (apply_scene_dirty) preserves untouched bricks cleanly.
    edits[1] = moved;
    sdf_engine::Edit added = make_edit(sdf_engine::PrimitiveType::Box, sdf_engine::Operation::Difference,
                                       sdf_engine::BlendMode::None, 0.0f,
                                       {60.0f, -20.0f, 0.0f}, {16.0f, 16.0f, 32.0f, 0, 0, 0, 0, 0});
    edits.push_back(added);
    auto inst2 = flat_instructions(edits);
    auto sc2 = sdf_lod::build_lod_scene_data(edits, inst2, cfg);
    sc2.k_top = scene.k_top;
    sc2.coarse_first = scene.coarse_first;
    sc2.coarse_grid = scene.coarse_grid;
    sdf::DirtyRegion dadd;
    if (auto ab = sdf::edit_influence_bounds0(added)) dadd.add_box(*ab);
    const auto add_st = renderer.apply_scene_dirty(sc2, dadd, true, &budget);
    if (add_st.fell_back_to_full || add_st.select_overflow != 0u) {
        throw std::runtime_error("Structural apply_scene_dirty failed");
    }
    const auto after_add = renderer.render_step(cam, true, false, nullptr, &budget);
    const double add_err_ratio = after_add.error_checked > 0
        ? double(after_add.error_within_half) / double(after_add.error_checked) : 0.0;
    if (add_err_ratio < 0.995) {
        throw std::runtime_error("Structural apply_scene_dirty ErrorVsOracle below 99.5%: " +
                                 std::to_string(after_add.error_within_half) + "/" + std::to_string(after_add.error_checked));
    }

    // Test >80% dirty volume escalation fallback
    sdf_engine::Edit huge = make_edit(sdf_engine::PrimitiveType::Box, sdf_engine::Operation::Union,
                                      sdf_engine::BlendMode::None, 0.0f,
                                      {0.0f, 0.0f, 0.0f}, {198.0f, 118.0f, 34.0f, 0, 0, 0, 0, 0});
    const std::pair<uint32_t, sdf_engine::Edit> huge_patch{0u, huge};
    const auto fb_st = renderer.update_edits_incremental(std::span(&huge_patch, 1), true, &budget);
    if (!fb_st.fell_back_to_full) {
        throw std::runtime_error(">80% base plate modification did not trigger full rebuild fallback");
    }

    std::printf("[PASS] test_dirty_region_correctness (move_jobs=%u, freeze_err=%u/%u, add_jobs=%u, add_err=%u/%u, huge_fb=%d)\n",
                inc.dirty_jobs, after.error_within_half, after.error_checked,
                add_st.dirty_jobs, after_add.error_within_half, after_add.error_checked,
                fb_st.fell_back_to_full ? 1 : 0);
}

void bench_single_edit_move_g3(BenchGpuBudget& budget) {
    // G3 criterion: move <=20mm part in 200mm scene at 2560x1440 -> <= 2.0 ms ready!
    auto edits = make_200mm_mechanic_scene(998u); // ~1000 edits
    const auto inst = flat_instructions(edits);

    sdf_lod::LodSceneConfig cfg{};
    cfg.min_coarse_level = 5;
    cfg.max_coarse_level = 7;
    cfg.max_coarse_bricks = 4096;
    cfg.min_lod_level = 3; // 200mm at 1440p -> px ≈ 0.14 mm -> h_3 = 0.10 mm
    const auto scene = sdf_lod::build_lod_scene_data(edits, inst, cfg);

    sdf_lod::LodRendererOptions opt{};
    opt.slot_shift_x = 6; opt.slot_shift_y = 6; opt.slot_count_z = 32; // 131072 slots
    opt.meta_pool_cap = 262144;
    opt.hash_table_pow2 = 19;
    opt.max_bake_per_frame = 2048;
    sdf_lod::LodFp32Renderer renderer(2560, 1440, opt);
    renderer.set_scene(scene, &budget);

    auto cam = make_cam({0.0f, 0.0f, -280.0f}, {0.0f, 0.0f, 0.0f}, 2560, 1440);
    sdf_lod::LodStepStats conv_st{};
    const uint32_t conv_steps = renderer.converge(cam, 64, &conv_st, &budget);

    std::vector<double> wall_samples;
    std::vector<double> gpu_samples;
    std::vector<uint32_t> job_counts;
    double cpu_med_sum = 0.0, inv_med_sum = 0.0, bake_med_sum = 0.0;
    constexpr uint32_t iters = 21;
    for (uint32_t i = 0; i < iters; ++i) {
        sdf_engine::Edit moved = edits[1];
        moved.transform.position[0] = -40.0f + float(i) * 4.0f;
        moved.transform.position[1] = 8.0f * std::sin(float(i) * 0.4f);
        const std::pair<uint32_t, sdf_engine::Edit> patch{1u, moved};
        const auto inc = renderer.update_edits_incremental(std::span(&patch, 1), true, &budget);
        if (inc.fell_back_to_full || inc.select_overflow != 0u) {
            throw std::runtime_error("bench_single_edit_move_g3 hit fallback or overflow");
        }
        // Keep viewport rendered & converged around moved cutout cleanly
        renderer.render_step(cam, false, false, nullptr, &budget);
        if (i >= 1u) {
            wall_samples.push_back(inc.total_wall_ms);
            gpu_samples.push_back(inc.invalidate_gpu_ms + inc.bake_gpu_ms);
            job_counts.push_back(inc.dirty_jobs);
            cpu_med_sum += inc.cpu_ms;
            inv_med_sum += inc.invalidate_gpu_ms;
            bake_med_sum += inc.bake_gpu_ms;
        }
    }

    std::sort(wall_samples.begin(), wall_samples.end());
    std::sort(gpu_samples.begin(), gpu_samples.end());
    std::sort(job_counts.begin(), job_counts.end());
    const double med_wall = wall_samples[wall_samples.size() / 2u];
    const double med_gpu = gpu_samples[gpu_samples.size() / 2u];
    const uint32_t med_jobs = job_counts[job_counts.size() / 2u];
    const double ms_per_1k = med_jobs > 0 ? (med_wall * 1000.0 / double(med_jobs)) : 0.0;

    std::printf("[BENCH] bench_single_edit_move_g3 (1440p, 1k edits, conv=%u): med_wall=%.3f ms, med_gpu=%.3f ms (cpu=%.3f inv=%.3f bake=%.3f), jobs=%u, ms_per_1k=%.3f\n",
                conv_steps, med_wall, med_gpu,
                cpu_med_sum / double(iters - 1u), inv_med_sum / double(iters - 1u), bake_med_sum / double(iters - 1u),
                med_jobs, ms_per_1k);

    if (med_wall > 2.0) {
        throw std::runtime_error("G3 single-edit move median latency exceeded 2.0 ms: " + std::to_string(med_wall));
    }
}

void bench_full_rebake_10k_g3(BenchGpuBudget& budget) {
    // G3 criterion: 10^4 edits full resident rebake <= 50.0 ms.
    std::vector<sdf_engine::Edit> edits;
    edits.reserve(10000);
    for (int i = 0; i < 10000; ++i) {
        const int gx = i % 100;
        const int gz = i / 100;
        const float px = -125.0f + float(gx) * 2.5f;
        const float pz = -125.0f + float(gz) * 2.5f;
        edits.push_back(make_edit(sdf_engine::PrimitiveType::Box, sdf_engine::Operation::Union,
                                  sdf_engine::BlendMode::Chamfer, 0.25f,
                                  {px, 0.0f, pz}, {1.2f, 2.0f, 1.2f, 0, 0, 0, 0, 0}, 0.2f * float(i & 3)));
    }
    const auto inst = flat_instructions(edits);

    sdf_lod::LodSceneConfig cfg{};
    cfg.min_coarse_level = 6;
    cfg.max_coarse_level = 8;
    cfg.max_coarse_bricks = 4096;
    const auto t_cpu0 = std::chrono::steady_clock::now();
    const auto scene = sdf_lod::build_lod_scene_data(edits, inst, cfg);
    const double cpu_build_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_cpu0).count();

    sdf_lod::LodRendererOptions opt{};
    opt.slot_shift_x = 5; opt.slot_shift_y = 5; opt.slot_count_z = 16; // 16384 slots
    opt.meta_pool_cap = 32768;
    opt.hash_table_pow2 = 17;
    sdf_lod::LodFp32Renderer renderer(512, 512, opt);

    // Warmup allocation on first set_scene, then measure full rebake via set_scene (resident kTop grid).
    renderer.set_scene(scene, &budget);
    const auto st = renderer.set_scene(scene, &budget);
    const double full_wall_ms = st.coarse_wall_ms;

    std::printf("[BENCH] bench_full_rebake_10k_g3 (10k edits, coarse=%u, k_top=%u): cpu_bvh=%.2f ms, rebake_gpu=%.2f ms, rebake_wall=%.2f ms, overflow=%u\n",
                st.coarse_bricks, st.k_top, cpu_build_ms, st.coarse_bake_gpu_ms, full_wall_ms, st.select_overflow);

    if (st.select_overflow != 0u) {
        throw std::runtime_error("10k full rebake select overflowed: " + std::to_string(st.select_overflow));
    }
    if (st.coarse_bake_gpu_ms > 50.0 || full_wall_ms > 50.0) {
        throw std::runtime_error("G3 10k full rebake exceeded 50.0 ms: wall=" + std::to_string(full_wall_ms));
    }
}

} // namespace

int main() {
    return run_guarded_bench([](BenchGpuBudget& budget) {
        try {
            test_dirty_region_correctness(budget);
            bench_single_edit_move_g3(budget);
            bench_full_rebake_10k_g3(budget);
            std::printf("G3_DIRTY_TESTS_ALL_PASSED\n");
            return 0;
        } catch (const std::exception& ex) {
            std::fprintf(stderr, "G3_DIRTY_TEST_FAILED: %s\n", ex.what());
            return 1;
        }
    });
}
