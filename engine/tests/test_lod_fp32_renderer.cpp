#include "lod_fp32_render.h"
#include "bench_guard.h"
#include "brick_program.h"
#include "oracle_atlas_fixture.h"
#include "oracle_native_scene.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <set>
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
    e.transform.position[0] = pos[0];
    e.transform.position[1] = pos[1];
    e.transform.position[2] = pos[2];
    e.transform.uniform_scale = 1.0f;
    const float c = std::cos(yaw_rad);
    const float s = std::sin(yaw_rad);
    e.transform.to_local[0][0] = c;
    e.transform.to_local[0][1] = 0.0f;
    e.transform.to_local[0][2] = -s;
    e.transform.to_local[0][3] = 1.0f;
    e.transform.to_local[1][0] = 0.0f;
    e.transform.to_local[1][1] = 1.0f;
    e.transform.to_local[1][2] = 0.0f;
    e.transform.to_local[1][3] = 0.0f;
    e.transform.to_local[2][0] = s;
    e.transform.to_local[2][1] = 0.0f;
    e.transform.to_local[2][2] = c;
    e.transform.to_local[2][3] = 0.0f;
    for (int i = 0; i < 8; ++i) e.params[i] = params[i];
    return e;
}

uint32_t pack_lo(int32_t bx, int32_t by) {
    return (uint32_t(bx + int32_t(sdf_lod::lod_coord_bias)) & 0xffffu) |
           ((uint32_t(by + int32_t(sdf_lod::lod_coord_bias)) & 0xffffu) << 16);
}
uint32_t pack_hi(int32_t bz, uint32_t level) {
    return (uint32_t(bz + int32_t(sdf_lod::lod_coord_bias)) & 0xffffu) |
           ((level & 0xfu) << 16);
}

sdf_lod::LodCameraParams make_front_cam(std::array<float, 3> eye, std::array<float, 3> target, uint32_t w, uint32_t h) {
    auto norm3 = [](std::array<float, 3> v) {
        const float l = std::sqrt(v[0]*v[0] + v[1]*v[1] + v[2]*v[2]);
        return std::array<float, 3>{v[0]/l, v[1]/l, v[2]/l};
    };
    auto cross3 = [](std::array<float, 3> a, std::array<float, 3> b) {
        return std::array<float, 3>{a[1]*b[2]-a[2]*b[1], a[2]*b[0]-a[0]*b[2], a[0]*b[1]-a[1]*b[0]};
    };
    const std::array<float, 3> fwd = norm3({target[0]-eye[0], target[1]-eye[1], target[2]-eye[2]});
    const std::array<float, 3> rgt = norm3(cross3(fwd, {0.0f, 1.0f, 0.0f}));
    const std::array<float, 3> up = cross3(rgt, fwd);
    const float fov = 0.36397023f; // tan(20 deg)
    const float aspect = float(w) / float(h);
    sdf_lod::LodCameraParams cam{};
    cam.eye = eye;
    cam.forward = fwd;
    cam.right = rgt;
    cam.up = up;
    cam.proj_scale_x = fov * aspect;
    cam.proj_scale_y = fov;
    cam.far_t = 1000.0f;
    cam.lod_scale = 1.0f;
    return cam;
}

void test_lod_hash_cas_and_dedup(BenchGpuBudget& budget) {
    std::vector<sdf_engine::Edit> edits{
        make_edit(sdf_engine::PrimitiveType::Box, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f,
                  {0.0f, 0.0f, 0.0f}, {20.0f, 20.0f, 20.0f, 0,0,0,0,0})
    };
    std::vector<sdf::BrickInstruction> inst{
        {sdf::BrickInstructionKind::Edit, 0, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f}
    };
    sdf_lod::LodSceneConfig cfg{};
    cfg.max_coarse_bricks = 1024;
    auto scene = sdf_lod::build_lod_scene_data(edits, inst, cfg);
    sdf_lod::LodRendererOptions opt{};
    opt.slot_shift_x = 4; opt.slot_shift_y = 4; opt.slot_count_z = 8; // 2048 slots for fast unit test
    opt.meta_pool_cap = 16384;
    opt.hash_table_pow2 = 16; // 65536 buckets
    sdf_lod::LodFp32Renderer renderer(256, 256, opt);
    renderer.set_scene(scene, &budget);

    // Feed 64 requests with intentional heavy duplicates (only 16 unique keys)
    std::vector<sdf_lod::BrickMetaGPU> reqs;
    for (int r = 0; r < 64; ++r) {
        const int x = (r % 4) - 1;
        const int y = ((r / 4) % 4) - 1;
        sdf_lod::BrickMetaGPU m{};
        m.key_lo = pack_lo(x, y);
        m.key_hi = pack_hi(0, 3);
        reqs.push_back(m);
    }
    renderer.test_only_force_hash_lookup_batch(reqs);
    std::vector<uint32_t> h;
    std::vector<sdf_lod::BrickMetaGPU> m;
    renderer.test_only_read_hash_and_meta(&h, &m);

    std::set<std::pair<uint32_t, uint32_t>> seen_valid;
    for (size_t s = 0; s < h.size(); ++s) {
        if (h[s] == sdf_lod::lod_hash_empty || h[s] == sdf_lod::lod_hash_tombstone) continue;
        const uint32_t mi = h[s] & 0x3fffffu;
        const uint32_t st = (m[mi].slot_state_sign >> 24) & 7u;
        if (st != sdf_lod::lod_state_valid) {
            throw std::runtime_error("hash table points to non-valid brick meta");
        }
        auto key = std::make_pair(m[mi].key_lo, m[mi].key_hi);
        if (!seen_valid.insert(key).second) {
            throw std::runtime_error("duplicate key inserted into hash table");
        }
    }
    if (seen_valid.size() != 16u) {
        throw std::runtime_error("expected exactly 16 deduplicated keys, got " + std::to_string(seen_valid.size()));
    }
    std::printf("[PASS] lod_hash_cas_and_dedup (unique=%zu)\n", seen_valid.size());
}

void test_lod_edit_bvh_select_matches_brick_program(BenchGpuBudget& budget) {
    // Axis-aligned Box + Chamfer Difference + active Group [Begin .. local Box + far Intersect .. End] + pruned far Group
    std::vector<sdf_engine::Edit> edits{
        make_edit(sdf_engine::PrimitiveType::Box, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f,
                  {0.0f, 0.0f, 0.0f}, {10.0f, 10.0f, 10.0f, 0,0,0,0,0}),
        make_edit(sdf_engine::PrimitiveType::Box, sdf_engine::Operation::Difference, sdf_engine::BlendMode::Chamfer, 0.5f,
                  {0.0f, 0.0f, 4.0f}, {4.0f, 4.0f, 4.0f, 0,0,0,0,0}),
        make_edit(sdf_engine::PrimitiveType::Box, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f,
                  {0.0f, 0.0f, 0.0f}, {4.0f, 4.0f, 4.0f, 0,0,0,0,0}),
        make_edit(sdf_engine::PrimitiveType::Box, sdf_engine::Operation::Intersect, sdf_engine::BlendMode::None, 0.0f,
                  {50.0f, 0.0f, 0.0f}, {3.0f, 3.0f, 3.0f, 0,0,0,0,0}),
        make_edit(sdf_engine::PrimitiveType::Box, sdf_engine::Operation::Union, sdf_engine::BlendMode::Smooth, 0.6f,
                  {90.0f, 0.0f, 0.0f}, {3.0f, 3.0f, 3.0f, 0,0,0,0,0})
    };
    std::vector<sdf::BrickInstruction> inst{
        {sdf::BrickInstructionKind::Edit, 0, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f},
        {sdf::BrickInstructionKind::Edit, 1, sdf_engine::Operation::Difference, sdf_engine::BlendMode::Chamfer, 0.5f},
        {sdf::BrickInstructionKind::Begin, 0, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f},
        {sdf::BrickInstructionKind::Edit, 2, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f},
        {sdf::BrickInstructionKind::Edit, 3, sdf_engine::Operation::Intersect, sdf_engine::BlendMode::None, 0.0f},
        {sdf::BrickInstructionKind::End, 0, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f},
        {sdf::BrickInstructionKind::Begin, 0, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f},
        {sdf::BrickInstructionKind::Edit, 4, sdf_engine::Operation::Union, sdf_engine::BlendMode::Smooth, 0.6f},
        {sdf::BrickInstructionKind::End, 0, sdf_engine::Operation::Union, sdf_engine::BlendMode::Smooth, 0.4f}
    };

    sdf_lod::LodSceneConfig cfg{};
    cfg.min_coarse_level = 4;
    cfg.max_coarse_level = 6;
    cfg.max_coarse_bricks = 1024;
    auto scene = sdf_lod::build_lod_scene_data(edits, inst, cfg);
    sdf_lod::LodRendererOptions opt{};
    opt.slot_shift_x = 4; opt.slot_shift_y = 4; opt.slot_count_z = 8;
    opt.meta_pool_cap = 16384; opt.hash_table_pow2 = 16;
    sdf_lod::LodFp32Renderer renderer(256, 256, opt);
    renderer.set_scene(scene, &budget);

    // Ask for brick (0, 0, 0) at level 3 (covers [0, 0.7]^3 mm):
    // Expect: Edit(0), Edit(1), Begin(2), Edit(3), ResetToPositiveBand(4), End(5) — far group [6..8] pruned completely!
    sdf_lod::BrickMetaGPU req{};
    req.key_lo = pack_lo(0, 0);
    req.key_hi = pack_hi(0, 3);
    renderer.test_only_force_hash_lookup_batch(std::span<const sdf_lod::BrickMetaGPU>(&req, 1));

    std::vector<sdf_lod::LodBakeJobGPU> jobs;
    std::vector<uint32_t> arena;
    renderer.test_only_read_hash_and_meta(nullptr, nullptr, &jobs, &arena);

    const auto& job = jobs[0];
    if (job.meta_idx == 0xffffffffu) throw std::runtime_error("select test brick was not inserted");

    // Compare against CPU BrickProgram::select_local (ConservativeAll) on level 3 brick [0, 0.7]^3
    const float h = 0.0125f * float(1u << 3);
    const sdf::Bounds3 reg{{0.0f, 0.0f, 0.0f}, {7.0f * h, 7.0f * h, 7.0f * h}};
    const sdf::BrickProgram cpu_prog(edits, inst, h, sdf::CullingMode::ConservativeAll);
    const auto cpu_sel = cpu_prog.select_local(reg);

    if (job.prog_count != cpu_sel.instructions.size()) {
        throw std::runtime_error("GPU select program length mismatch vs BrickProgram::select_local: " +
                                 std::to_string(job.prog_count) + " vs " + std::to_string(cpu_sel.instructions.size()));
    }
    for (uint32_t i = 0; i < job.prog_count; ++i) {
        const uint32_t tok = arena[job.prog_offset + i];
        const uint32_t kind = tok & 3u;
        const auto exp_kind = static_cast<uint32_t>(cpu_sel.instructions[i].kind);
        if (kind != exp_kind) {
            throw std::runtime_error("GPU select token kind mismatch at #" + std::to_string(i));
        }
    }
    std::printf("[PASS] lod_edit_bvh_select_matches_brick_program (tokens=%u, w_local=%.4f)\n",
                job.prog_count, job.eval_band);
}

void test_lod_seam_fallback_no_solid_face_or_pinholes(BenchGpuBudget& budget) {
    // 1) Sharp Box + Chamfer Cylinder + 2) Smooth RoundedBox + Chamfer Cylinder:
    // drop 50% checkerboard fine bricks below kTop and freeze streaming.
    for (int variant = 0; variant < 2; ++variant) {
        std::vector<sdf_engine::Edit> edits{
            variant == 0
                ? make_edit(sdf_engine::PrimitiveType::Box, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f,
                            {0.0f, 0.0f, 0.0f}, {20.0f, 20.0f, 20.0f, 0,0,0,0,0}, 0.45f)
                : make_edit(sdf_engine::PrimitiveType::RoundedBox, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f,
                            {0.0f, 0.0f, 0.0f}, {20.0f, 20.0f, 20.0f, 2.0f, 0,0,0,0}, 0.45f),
            make_edit(sdf_engine::PrimitiveType::Cylinder, sdf_engine::Operation::Difference, sdf_engine::BlendMode::Chamfer, 0.6f,
                      {0.0f, 0.0f, 0.0f}, {4.0f, 30.0f, 0,0,0,0,0,0}, 0.2f)
        };
        std::vector<sdf::BrickInstruction> inst{
            {sdf::BrickInstructionKind::Edit, 0, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f},
            {sdf::BrickInstructionKind::Edit, 1, sdf_engine::Operation::Difference, sdf_engine::BlendMode::Chamfer, 0.6f}
        };
        sdf_lod::LodSceneConfig cfg{};
        cfg.min_coarse_level = 4;
        cfg.max_coarse_level = 5;
        cfg.min_lod_level = 2;
        auto scene = sdf_lod::build_lod_scene_data(edits, inst, cfg);

        sdf_lod::LodRendererOptions opt{};
        opt.slot_shift_x = 5; opt.slot_shift_y = 5; opt.slot_count_z = 16; // 16384 slots
        opt.meta_pool_cap = 32768; opt.hash_table_pow2 = 17;
        sdf_lod::LodFp32Renderer renderer(512, 512, opt);
        renderer.set_scene(scene, &budget);

        auto cam = make_front_cam({28.0f, 22.0f, 32.0f}, {0.0f, 0.0f, 0.0f}, 512, 512);
        renderer.converge(cam, 64, nullptr, &budget);

        cam.freeze_stream = true;
        cam.run_error_pass = true;
        cam.error_full_frame = true;
        const auto st_full = renderer.render_step(cam, true, false, nullptr, &budget);
        std::vector<sdf_lod::LodDiagPixel> diag_full;
        renderer.readback_frame(nullptr, &diag_full);
        if (st_full.error_checked == 0u ||
            double(st_full.error_within_half) / double(st_full.error_checked) < 0.99) {
            throw std::runtime_error("Converged LOD accuracy below 99%: " +
                                     std::to_string(st_full.error_within_half) + "/" +
                                     std::to_string(st_full.error_checked));
        }

        uint32_t full_hits = 0;
        for (const auto& p : diag_full) if (p.status() != 0u) ++full_hits;

        renderer.test_only_evict_subset_level_lt(scene.k_top);
        const auto st = renderer.render_step(cam, true, false, nullptr, &budget);
        std::vector<sdf_lod::LodDiagPixel> diag_half;
        renderer.readback_frame(nullptr, &diag_half);

        const int margin = (variant == 0) ? 5 : 2;
        uint32_t solid_faces = 0;
        uint32_t interior_pinholes = 0;
        uint32_t edge_pinholes = 0;
        uint32_t fallback_hits = 0;
        for (uint32_t y = 0; y < 512u; ++y) {
            for (uint32_t x = 0; x < 512u; ++x) {
                const size_t i = size_t(y) * 512u + x;
                if (diag_half[i].status() == 2u) ++solid_faces;
                if (diag_half[i].was_fallback()) ++fallback_hits;
                if (diag_full[i].status() == 1u && diag_half[i].status() == 0u) {
                    bool is_interior = (int(x) >= margin && int(x) + margin < 512 &&
                                        int(y) >= margin && int(y) + margin < 512);
                    if (is_interior) {
                        for (int dy = -margin; dy <= margin && is_interior; ++dy) {
                            for (int dx = -margin; dx <= margin; ++dx) {
                                const size_t nb = size_t(int(y) + dy) * 512u + size_t(int(x) + dx);
                                if (diag_full[nb].status() == 0u ||
                                    std::abs(diag_full[nb].hit_t - diag_full[i].hit_t) > 1.0f) {
                                    is_interior = false;
                                    break;
                                }
                            }
                        }
                    }
                    if (is_interior) ++interior_pinholes;
                    else ++edge_pinholes;
                }
            }
        }

        if (solid_faces != 0u) {
            throw std::runtime_error("Seam fallback produced false solidFace hits: " + std::to_string(solid_faces));
        }
        if (interior_pinholes != 0u) {
            throw std::runtime_error("Seam fallback produced interior pinholes: " + std::to_string(interior_pinholes));
        }
        if (fallback_hits == 0u) {
            throw std::runtime_error("Expected fallback hits after checkerboard eviction");
        }
        if (st.error_checked == 0u || double(st.error_within_half) / double(st.error_checked) < 0.95) {
            throw std::runtime_error("Seam fallback coarse rate outside 95%: " +
                                     std::to_string(st.error_within_half) + "/" + std::to_string(st.error_checked));
        }
        std::printf("[PASS] lod_seam_fallback[%d] (full_err=%u/%u, fb=%u, solid=%u, int_pin=%u, edge_diff=%u, fb_err=%u/%u)\n",
                    variant, st_full.error_within_half, st_full.error_checked,
                    fallback_hits, solid_faces, interior_pinholes, edge_pinholes,
                    st.error_within_half, st.error_checked);
    }
}

void test_lod_14_primitives_bounds_coverage(BenchGpuBudget& budget) {
    // Place all 14 primitives side by side with yaw rotation and render end-to-end
    std::vector<sdf_engine::Edit> edits{
        make_edit(sdf_engine::PrimitiveType::Box, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f, {-30,0,0}, {4,4,4, 0,0,0,0,0}, 0.3f),
        make_edit(sdf_engine::PrimitiveType::RoundedBox, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f, {-25,0,0}, {4,4,4,0.5f, 0,0,0,0}, 0.2f),
        make_edit(sdf_engine::PrimitiveType::Cylinder, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f, {-20,0,0}, {2,4, 0,0,0,0,0,0}, 0.1f),
        make_edit(sdf_engine::PrimitiveType::RoundedCylinder, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f, {-15,0,0}, {2,4,0.4f, 0,0,0,0,0}, 0.1f),
        make_edit(sdf_engine::PrimitiveType::Cone, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f, {-10,-2,0}, {2,4, 0,0,0,0,0,0}, 0.1f),
        make_edit(sdf_engine::PrimitiveType::RoundedCone, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f, {-5,0,0}, {2,1.2f,4,0.2f, 0,0,0,0}, 0.2f),
        make_edit(sdf_engine::PrimitiveType::Capsule, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f, {0,0,0}, {0,-1.5f,0, 0,1.5f,0, 1.0f, 0}, 0.2f),
        make_edit(sdf_engine::PrimitiveType::RoundCone, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f, {5,0,0}, {0,-1.5f,0, 0,1.5f,0, 1.4f, 0.8f}, 0.3f),
        make_edit(sdf_engine::PrimitiveType::Torus, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f, {10,0,0}, {2.0f,0.7f, 0,0,0,0,0,0}, 0.4f),
        make_edit(sdf_engine::PrimitiveType::Link, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f, {15,0,0}, {1.0f,1.2f,0.5f, 0,0,0,0,0}, 0.2f),
        make_edit(sdf_engine::PrimitiveType::HexPrism, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f, {20,0,0}, {2.0f,4.0f, 0,0,0,0,0,0}, 0.25f),
        make_edit(sdf_engine::PrimitiveType::Coin, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f, {25,0,0}, {2.2f,2.0f, 0,0,0,0,0,0}, 0.15f),
        make_edit(sdf_engine::PrimitiveType::StretchedCylinder, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f, {30,0,0}, {4.0f,1.5f,2.5f, 0,0,0,0,0}, 0.3f),
        make_edit(sdf_engine::PrimitiveType::Bicapsule, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f, {35,0,0}, {1.6f,1.0f,2.5f, 0,0,0,0,0}, 0.2f),
        make_edit(sdf_engine::PrimitiveType::Ellipsoid, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f, {40,0,0}, {4.5f,2.0f,3.0f, 0,0,0,0,0}, 0.25f),
        make_edit(sdf_engine::PrimitiveType::EllipticCylinder, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f, {45,0,0}, {4.0f,2.0f,3.5f,0.3f, 0,0,0,0}, 0.2f),
        make_edit(sdf_engine::PrimitiveType::TriQuadPrism, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f, {50,0,0}, {2.0f,0.8f,0.3f,1.5f,3.5f,0.1f, 0,0}, 0.2f)
    };
    std::vector<sdf::BrickInstruction> inst;
    for (uint32_t i = 0; i < edits.size(); ++i) {
        inst.push_back({sdf::BrickInstructionKind::Edit, i, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f});
    }
    auto scene = sdf_lod::build_lod_scene_data(edits, inst);
    if (!scene.unindexed_seqs.empty()) {
        throw std::runtime_error("Expected all 14 finite primitives to be indexed in BVH");
    }

    sdf_lod::LodRendererOptions opt{};
    opt.slot_shift_x = 5; opt.slot_shift_y = 5; opt.slot_count_z = 16;
    opt.meta_pool_cap = 32768; opt.hash_table_pow2 = 17;
    sdf_lod::LodFp32Renderer renderer(512, 256, opt);
    renderer.set_scene(scene, &budget);

    auto cam = make_front_cam({2.5f, 18.0f, 95.0f}, {2.5f, 0.0f, 0.0f}, 512, 256);
    renderer.converge(cam, 64, nullptr, &budget);
    cam.run_error_pass = true;
    cam.error_full_frame = true;
    const auto st = renderer.render_step(cam, true, false, nullptr, &budget);
    if (st.error_checked < 1000u || double(st.error_within_half) / double(st.error_checked) < 0.99) {
        throw std::runtime_error("14-primitive accuracy check failed: " +
                                 std::to_string(st.error_within_half) + "/" + std::to_string(st.error_checked));
    }
    std::printf("[PASS] lod_14_primitives_bounds_coverage (checked=%u, within_half=%u)\n",
                st.error_checked, st.error_within_half);
}

void test_lod_multi_bank_tombstone_rehash(BenchGpuBudget& budget) {
    std::vector<sdf_engine::Edit> edits{
        make_edit(sdf_engine::PrimitiveType::Box, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f,
                  {0.0f, 0.0f, 0.0f}, {20.0f, 20.0f, 20.0f, 0,0,0,0,0}),
        make_edit(sdf_engine::PrimitiveType::Cylinder, sdf_engine::Operation::Difference, sdf_engine::BlendMode::Chamfer, 0.4f,
                  {0.0f, 0.0f, 0.0f}, {5.0f, 26.0f, 0,0,0,0,0,0})
    };
    std::vector<sdf::BrickInstruction> inst{
        {sdf::BrickInstructionKind::Edit, 0, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f},
        {sdf::BrickInstructionKind::Edit, 1, sdf_engine::Operation::Difference, sdf_engine::BlendMode::Chamfer, 0.4f}
    };
    sdf_lod::LodSceneConfig cfg{};
    cfg.min_coarse_level = 6;
    cfg.max_coarse_level = 6;
    cfg.min_lod_level = 2;
    auto scene = sdf_lod::build_lod_scene_data(edits, inst, cfg);

    // Phase 1 (steps 0..16): fill >400 fine bricks up close before minAge=16 eviction kicks in.
    // Phase 2 (steps 17..65): pull camera back so evict recycles >300 cold bricks (>256 tombstones), triggering lod_rehash_compact_cs.
    sdf_lod::LodRendererOptions opt{};
    opt.slot_shift_x = 4; opt.slot_shift_y = 4; opt.slot_count_z = 4; // 1024 slots
    opt.meta_pool_cap = 1024;
    opt.hash_table_pow2 = 10; // 1024 buckets -> rehash threshold 256 tombstones
    opt.max_bake_per_frame = 128;
    opt.evict_target_free_slots = 900;
    sdf_lod::LodFp32Renderer renderer(512, 512, opt);
    const auto sc = renderer.set_scene(scene, &budget);
    const uint32_t max_slots = (1u << opt.slot_shift_x) * (1u << opt.slot_shift_y) * opt.slot_count_z;
    const uint32_t rehash_thresh = (1u << opt.hash_table_pow2) / 4u;

    bool saw_eviction = false;
    bool saw_rehash = false;
    uint32_t prev_tombs = 0;
    uint32_t peak_tombs = 0;
    for (int step = 0; step < 75; ++step) {
        const float ang = float(step) * 0.35f;
        const float r = (step < 16) ? 20.0f : 350.0f;
        auto cam = make_front_cam({r * std::cos(ang), (step < 16 ? 10.0f : 80.0f) * std::sin(ang * 0.7f), r * std::sin(ang)},
                                  {0.0f, 0.0f, 0.0f}, 512, 512);
        const auto st = renderer.render_step(cam, false, false, nullptr, &budget);
        if (st.tombstones > 0u) saw_eviction = true;
        if (st.tombstones > peak_tombs) peak_tombs = st.tombstones;
        if (prev_tombs > rehash_thresh && st.tombstones < prev_tombs) saw_rehash = true;
        prev_tombs = st.tombstones;
    }

    const auto final_stats = renderer.read_latest_counters_blocking();
    std::vector<uint32_t> h;
    std::vector<sdf_lod::BrickMetaGPU> m;
    renderer.test_only_read_hash_and_meta(&h, &m);

    uint32_t live_tombs = 0;
    uint32_t used_slots = sc.coarse_bricks; // Pinned coarse bricks may keep or free slots via bake
    used_slots = 0;
    uint32_t used_metas = 0;
    std::set<std::pair<uint32_t, uint32_t>> keys;
    for (uint32_t entry : h) {
        if (entry == sdf_lod::lod_hash_tombstone) ++live_tombs;
        else if (entry != sdf_lod::lod_hash_empty) {
            const uint32_t mi = entry & 0x3fffffu;
            const uint32_t st = (m[mi].slot_state_sign >> 24) & 7u;
            if (st != sdf_lod::lod_state_valid) {
                throw std::runtime_error("Hash entry points to non-valid meta after multi-bank eviction/rehash");
            }
            if ((m[mi].slot_state_sign & (1u << 27)) != 0u) {
                throw std::runtime_error("Pinned coarse brick leaked into gHashTable after rehash");
            }
            if (!keys.emplace(m[mi].key_lo, m[mi].key_hi).second) {
                throw std::runtime_error("Duplicate key after multi-bank commit/rehash");
            }
        }
    }
    for (const auto& bm : m) {
        const uint32_t st = (bm.slot_state_sign >> 24) & 7u;
        const uint32_t slot = bm.slot_state_sign & sdf_lod::lod_no_slot;
        if (st == sdf_lod::lod_state_locked) {
            throw std::runtime_error("Locked meta leaked in brick_meta");
        }
        if (st != sdf_lod::lod_state_free) {
            ++used_metas;
            if (slot != sdf_lod::lod_no_slot) ++used_slots;
        }
    }
    if (used_slots + final_stats.free_slots != max_slots ||
        used_metas + final_stats.free_meta != opt.meta_pool_cap) {
        throw std::runtime_error("Slot or meta leak detected: slots=" + std::to_string(used_slots + final_stats.free_slots) +
                                 "/" + std::to_string(max_slots) + " metas=" +
                                 std::to_string(used_metas + final_stats.free_meta) + "/" + std::to_string(opt.meta_pool_cap));
    }
    if (!saw_eviction || !saw_rehash) {
        throw std::runtime_error("Stress test did not trigger both eviction and >25% tombstone rehash (peak=" +
                                 std::to_string(peak_tombs) + ")");
    }
    std::printf("[PASS] lod_multi_bank_tombstone_rehash (peak_tomb=%u, live_tomb=%u, used_slots=%u, free=%u, unique=%zu)\n",
                peak_tombs, live_tombs, used_slots, final_stats.free_slots, keys.size());
}

void test_lod_10k_blended_roundcones_local_band(BenchGpuBudget& budget) {
    // 10,000 rotated blended RoundCone strokes + 1,000 nested groups in a 500 mm field.
    // Verifies zero sTokens[2048] / TokenArena overflow and tight W_local < 8 mm on GPU.
    std::vector<sdf_engine::Edit> edits;
    std::vector<sdf::BrickInstruction> inst;
    edits.reserve(11005);
    inst.reserve(13010);

    const auto make_rot = [](float yaw) -> std::array<float, 4> {
        const float half = 0.5f * yaw;
        return {0.0f, std::sin(half), 0.0f, std::cos(half)};
    };
    const auto make_rot_edit = [&](sdf_engine::PrimitiveType type, sdf_engine::Operation op,
                                   sdf_engine::BlendMode blend, float k,
                                   std::array<float, 3> pos, std::array<float, 8> params, float yaw) {
        sdf_engine::Edit e{};
        e.type = type;
        e.op = op;
        e.blend = blend;
        e.blend_radius_k = k;
        const auto q = make_rot(yaw);
        e.transform = sdf::make_transform({pos[0], pos[1], pos[2]}, {q[0], q[1], q[2], q[3]}, 1.0f);
        std::memcpy(e.params, params.data(), sizeof(params));
        return e;
    };

    // Hero target at origin: two intersecting rotated RoundCones + local Chamfer cut
    edits.push_back(make_rot_edit(sdf_engine::PrimitiveType::RoundCone, sdf_engine::Operation::Union,
                                  sdf_engine::BlendMode::Smooth, 0.5f,
                                  {0.0f, 0.0f, 0.0f}, {0, -2.5f, 0, 0, 2.5f, 0, 1.8f, 1.1f}, 0.65f));
    inst.push_back({sdf::BrickInstructionKind::Edit, 0u, sdf_engine::Operation::Union, sdf_engine::BlendMode::Smooth, 0.5f});

    // 9,999 distant rotated RoundCones distributed on a 100x100 grid across [20..520] mm with k = 0.5 mm
    for (int idx = 1; idx < 10000; ++idx) {
        const int gx = idx % 100;
        const int gz = idx / 100;
        const float px = 20.0f + float(gx) * 5.0f;
        const float pz = 20.0f + float(gz) * 5.0f;
        edits.push_back(make_rot_edit(sdf_engine::PrimitiveType::RoundCone, sdf_engine::Operation::Union,
                                      sdf_engine::BlendMode::Smooth, 0.5f,
                                      {px, 0.0f, pz}, {0, -0.8f, 0, 0, 0.8f, 0, 0.6f, 0.4f}, 0.3f * float(idx & 7)));
        inst.push_back({sdf::BrickInstructionKind::Edit, static_cast<uint32_t>(idx),
                        sdf_engine::Operation::Union, sdf_engine::BlendMode::Smooth, 0.5f});
    }

    // 1,000 nested distant groups with blended End
    for (int g = 0; g < 1000; ++g) {
        const float gx = 60.0f + float(g % 50) * 8.0f;
        const float gz = 60.0f + float(g / 50) * 8.0f;
        const uint32_t ei = static_cast<uint32_t>(edits.size());
        edits.push_back(make_rot_edit(sdf_engine::PrimitiveType::Box, sdf_engine::Operation::Union,
                                      sdf_engine::BlendMode::None, 0.0f,
                                      {gx, 8.0f, gz}, {2.0f, 2.0f, 2.0f, 0,0,0,0,0}, 0.4f));
        inst.push_back({sdf::BrickInstructionKind::Begin, 0u, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f});
        inst.push_back({sdf::BrickInstructionKind::Edit, ei, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f});
        inst.push_back({sdf::BrickInstructionKind::End, 0u, sdf_engine::Operation::Union, sdf_engine::BlendMode::Smooth, 0.35f});
    }

    sdf_lod::LodSceneConfig cfg{};
    cfg.min_coarse_level = 8;
    cfg.max_coarse_level = 9;
    cfg.max_coarse_bricks = 8192;
    cfg.min_lod_level = 2;
    auto scene = sdf_lod::build_lod_scene_data(edits, inst, cfg);
    if (scene.global_eval_band < 5000.0f) {
        throw std::runtime_error("Expected global_eval_band > 5000 mm in 10k blended test");
    }

    sdf_lod::LodRendererOptions opt{};
    opt.slot_shift_x = 5; opt.slot_shift_y = 5; opt.slot_count_z = 16; // 16384 slots
    opt.meta_pool_cap = 32768;
    opt.hash_table_pow2 = 17;
    sdf_lod::LodFp32Renderer renderer(256, 256, opt);
    const auto sc = renderer.set_scene(scene, &budget);
    if (sc.select_overflow != 0u) {
        throw std::runtime_error("GPU select overflowed on 10k blended RoundCone coarse bake: " +
                                 std::to_string(sc.select_overflow));
    }

    auto cam = make_front_cam({0.0f, 1.5f, -14.0f}, {0.0f, 0.0f, 0.0f}, 256, 256);
    sdf_lod::LodStepStats st{};
    renderer.converge(cam, 48, &st, &budget);
    if (st.select_overflow != 0u) {
        throw std::runtime_error("GPU select overflowed during 10k streaming: " + std::to_string(st.select_overflow));
    }

    cam.freeze_stream = true;
    cam.run_error_pass = true;
    cam.error_full_frame = true;
    const auto st_diag = renderer.render_step(cam, true, false, nullptr, &budget);
    std::vector<sdf_lod::LodDiagPixel> diag;
    renderer.readback_frame(nullptr, &diag);

    uint32_t hit_checks = 0, hit_ok = 0;
    for (uint32_t py = 64u; py < 192u; py += 4u) {
        for (uint32_t px = 64u; px < 192u; px += 4u) {
            const auto& dp = diag[size_t(py) * 256u + px];
            if (dp.status() == 0u || !std::isfinite(dp.hit_t) || dp.hit_t >= 25.0f) continue;
            const float nx = 2.0f * (float(px) + 0.5f) / 256.0f - 1.0f;
            const float ny = 1.0f - 2.0f * (float(py) + 0.5f) / 256.0f;
            const sdf::Vec3 dir(
                cam.forward[0] + cam.right[0] * (nx * cam.proj_scale_x) + cam.up[0] * (ny * cam.proj_scale_y),
                cam.forward[1] + cam.right[1] * (nx * cam.proj_scale_x) + cam.up[1] * (ny * cam.proj_scale_y),
                cam.forward[2] + cam.right[2] * (nx * cam.proj_scale_x) + cam.up[2] * (ny * cam.proj_scale_y));
            const sdf::Vec3 hit_p(cam.eye[0] + dir.x * dp.hit_t,
                                  cam.eye[1] + dir.y * dp.hit_t,
                                  cam.eye[2] + dir.z * dp.hit_t);
            const float d_exact = sdf::eval_primitive_world(edits[0].type, hit_p, edits[0].transform, edits[0].params);
            const float px_world = (2.0f * std::max(0.1f, dp.view_depth) * cam.proj_scale_y) / 256.0f;
            ++hit_checks;
            if (std::abs(d_exact) / px_world <= 0.5f) {
                ++hit_ok;
            }
        }
    }
    if (hit_checks < 50u || hit_ok != hit_checks) {
        throw std::runtime_error("10k RoundCone local-band accuracy check failed: " +
                                 std::to_string(hit_ok) + "/" + std::to_string(hit_checks));
    }
    if (st_diag.error_checked == 0u ||
        double(st_diag.error_within_half) / double(st_diag.error_checked) < 0.99) {
        throw std::runtime_error("10k RoundCone GPU error pass below 99%: " +
                                 std::to_string(st_diag.error_within_half) + "/" +
                                 std::to_string(st_diag.error_checked));
    }
    std::printf("[PASS] lod_10k_blended_roundcones_local_band (overflow=%u, hits=%u/%u, gpu_err=%u/%u)\n",
                st.select_overflow, hit_ok, hit_checks, st_diag.error_within_half, st_diag.error_checked);
}

void test_lod_deep_nested_smooth_blend_10_levels(BenchGpuBudget& budget) {
    // Critic counterexample: 12 closely clustered smooth-union primitives (> old topUnion[8])
    // inside 6 nested smooth-union groups (tests topUnion[32] + iter < 8 convergence vs CPU oracle).
    std::vector<sdf_engine::Edit> edits;
    std::vector<sdf::BrickInstruction> inst;

    auto push_sphere = [&](float x, float y, float z, float r, float k) {
        const uint32_t idx = static_cast<uint32_t>(edits.size());
        edits.push_back(make_edit(sdf_engine::PrimitiveType::Capsule, sdf_engine::Operation::Union,
                                  sdf_engine::BlendMode::Smooth, k, {x, y, z}, {0, -0.01f, 0, 0, 0.01f, 0, r, 0}));
        inst.push_back({sdf::BrickInstructionKind::Edit, idx, sdf_engine::Operation::Union,
                        sdf_engine::BlendMode::Smooth, k});
    };

    for (int d = 0; d < 6; ++d) {
        inst.push_back({sdf::BrickInstructionKind::Begin});
    }
    for (int i = 0; i < 12; ++i) {
        const float px = -5.5f + float(i) * 1.0f;
        const float py = 1.2f * std::sin(float(i) * 0.6f);
        push_sphere(px, py, 0.0f, 2.2f, 2.0f);
    }
    for (int d = 0; d < 6; ++d) {
        inst.push_back({sdf::BrickInstructionKind::End, 0u, sdf_engine::Operation::Union,
                        sdf_engine::BlendMode::Smooth, 1.5f});
    }

    sdf_lod::LodSceneConfig cfg{};
    cfg.min_coarse_level = 4;
    cfg.max_coarse_level = 5;
    cfg.domain_pad_mm = 2.0f;
    const auto sc = sdf_lod::build_lod_scene_data(edits, inst, cfg);

    sdf_lod::LodFp32Renderer renderer(256, 256, {});
    const auto sc_st = renderer.set_scene(sc, &budget);

    auto cam = make_front_cam({0.0f, 0.0f, -28.0f}, {0.0f, 0.0f, 0.0f}, 256, 256);
    sdf_lod::LodStepStats st{};
    renderer.converge(cam, 12, &st, &budget);
    cam.freeze_stream = true;
    cam.run_error_pass = true;
    cam.error_full_frame = true;
    const auto st_diag = renderer.render_step(cam, true, false, nullptr, &budget);

    if ((sc_st.select_overflow | st.select_overflow) != 0u) {
        throw std::runtime_error("Unexpected overflow on 12-smooth + 6-nested scene: sc=" +
                                 std::to_string(sc_st.select_overflow) + " step=" + std::to_string(st.select_overflow));
    }
    if (st_diag.error_checked < 10000u ||
        double(st_diag.error_within_half) / double(st_diag.error_checked) < 0.995) {
        throw std::runtime_error("12-smooth + 6-nested accuracy below 99.5%: " +
                                 std::to_string(st_diag.error_within_half) + "/" +
                                 std::to_string(st_diag.error_checked));
    }
    std::printf("[PASS] lod_deep_nested_smooth_blend_10_levels (gpu_err=%u/%u)\n",
                st_diag.error_within_half, st_diag.error_checked);
}

void test_probe_ssao_budget_1440p(BenchGpuBudget& budget) {
    const auto fixture = make_oracle_atlas_fixture();
    const auto edits = native_oracle_edits(fixture.oracle_edits());
    std::vector<sdf::BrickInstruction> inst;
    inst.reserve(edits.size());
    for (uint32_t i = 0; i < static_cast<uint32_t>(edits.size()); ++i) {
        inst.push_back({sdf::BrickInstructionKind::Edit, i, edits[i].op, edits[i].blend, edits[i].blend_radius_k});
    }

    sdf_lod::LodSceneConfig cfg{};
    cfg.min_coarse_level = 4;
    cfg.max_coarse_level = 8;
    cfg.max_coarse_bricks = 8192;
    const auto scene = sdf_lod::build_lod_scene_data(edits, inst, cfg);

    sdf_lod::LodRendererOptions opt{};
    opt.max_bake_per_frame = 4096;
    sdf_lod::LodFp32Renderer renderer(2560, 1440, opt);
    renderer.set_scene(scene, &budget);

    auto cam = make_front_cam({145.0f, 105.0f, 180.0f}, {0.0f, 0.0f, 0.0f}, 2560, 1440);
    cam.emit_depth_diag = true;
    sdf_lod::LodStepStats conv{};
    renderer.converge(cam, 64, &conv, &budget);
    cam.freeze_stream = true;

    std::vector<double> off_ms;
    cam.enable_ssao = false;
    for (int i = 0; i < 6; ++i) {
        const auto st = renderer.render_step(cam, false, false, nullptr, &budget);
        if (i >= 1) off_ms.push_back(st.render_gpu_ms);
    }
    std::vector<uint8_t> rgba_off;
    std::vector<sdf_lod::LodDiagPixel> diag;
    renderer.readback_frame(&rgba_off, &diag);

    std::vector<double> on_ms;
    cam.enable_ssao = true;
    cam.ssao_radius_mm = 7.0f;
    cam.ssao_strength = 0.65f;
    for (int i = 0; i < 6; ++i) {
        const auto st = renderer.render_step(cam, false, false, nullptr, &budget);
        if (i >= 1) on_ms.push_back(st.render_gpu_ms);
    }
    std::vector<uint8_t> rgba_on;
    renderer.readback_frame(&rgba_on, nullptr);

    std::sort(off_ms.begin(), off_ms.end());
    std::sort(on_ms.begin(), on_ms.end());
    const double med_off = off_ms[off_ms.size() / 2];
    const double med_on = on_ms[on_ms.size() / 2];

    uint64_t bg_changed = 0;
    uint64_t surf_darkened = 0;
    uint64_t surf_brightened = 0;
    const size_t n_px = size_t(2560) * 1440u;
    if (rgba_off.size() < n_px * 4u || rgba_on.size() < n_px * 4u || diag.size() < n_px) {
        throw std::runtime_error("Probe_SSAO_Budget readback size mismatch");
    }
    for (size_t i = 0; i < n_px; ++i) {
        const int l_off = int(rgba_off[i * 4 + 0]) + int(rgba_off[i * 4 + 1]) + int(rgba_off[i * 4 + 2]);
        const int l_on = int(rgba_on[i * 4 + 0]) + int(rgba_on[i * 4 + 1]) + int(rgba_on[i * 4 + 2]);
        if (diag[i].status() == 0u) {
            if (std::abs(l_on - l_off) > 0) ++bg_changed;
        } else {
            if (l_on + 4 <= l_off) ++surf_darkened;
            if (l_on > l_off + 2) ++surf_brightened;
        }
    }
    if (med_on > 4.0) {
        throw std::runtime_error("Probe_SSAO_Budget exceeded 4.0 ms @ 1440p: " + std::to_string(med_on));
    }
    if (bg_changed != 0u || surf_darkened < 5000u || surf_brightened != 0u) {
        throw std::runtime_error("Probe_SSAO_Budget visual invariants failed: bg_changed=" +
                                 std::to_string(bg_changed) + " darkened=" + std::to_string(surf_darkened) +
                                 " brightened=" + std::to_string(surf_brightened));
    }
    std::printf("[PASS] Probe_SSAO_Budget (1440p off=%.3f ms, on=%.3f ms, darkened=%llu)\n",
                med_off, med_on, static_cast<unsigned long long>(surf_darkened));
}

void test_probe_soderlund_shadows_gate(BenchGpuBudget& budget) {
    // Ground slab at Y=0..2 + floating occluder sphere positioned between slab center and key light L1
    auto cam = make_front_cam({0.0f, 45.0f, 75.0f}, {0.0f, 2.0f, 0.0f}, 2560, 1440);
    auto norm = [](std::array<float, 3> v) {
        const float l = std::sqrt(v[0]*v[0] + v[1]*v[1] + v[2]*v[2]);
        return std::array<float, 3>{v[0]/l, v[1]/l, v[2]/l};
    };
    const std::array<float, 3> L1 = norm({
        cam.right[0] * 0.45f + cam.up[0] * 0.72f - cam.forward[0] * 0.52f,
        cam.right[1] * 0.45f + cam.up[1] * 0.72f - cam.forward[1] * 0.52f,
        cam.right[2] * 0.45f + cam.up[2] * 0.72f - cam.forward[2] * 0.52f,
    });
    // Place occluder along L1 from (0, 2, 0) so slab center is squarely shadowed while right/front side stays lit
    const std::array<float, 3> occ_pos{L1[0] * 26.0f, 2.0f + L1[1] * 26.0f, L1[2] * 26.0f};

    std::vector<sdf_engine::Edit> edits{
        make_edit(sdf_engine::PrimitiveType::Box, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f,
                  {0.0f, 0.0f, 0.0f}, {110.0f, 4.0f, 110.0f, 0, 0, 0, 0, 0}),
        make_edit(sdf_engine::PrimitiveType::Capsule, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f,
                  occ_pos, {0.0f, -0.01f, 0.0f, 0.0f, 0.01f, 0.0f, 9.0f, 0.0f}),
    };
    sdf_engine::EditMaterial slab_mat{};
    slab_mat.has_color = true;
    slab_mat.rgb = {140u, 145u, 150u};
    slab_mat.has_pbr = true;
    slab_mat.rough = 0.45f;
    slab_mat.ior = 1.5f;
    slab_mat.affect_color = true;
    sdf_engine::pack_edit_material(edits[0], slab_mat);
    sdf_engine::pack_edit_material(edits[1], slab_mat);
    edits[0].group_id = 1u;
    edits[1].group_id = 2u;
    std::vector<sdf::BrickInstruction> inst{
        {sdf::BrickInstructionKind::Edit, 0u, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f},
        {sdf::BrickInstructionKind::Edit, 1u, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f},
    };
    sdf_lod::LodSceneConfig cfg{};
    cfg.min_coarse_level = 4;
    cfg.max_coarse_level = 7;
    const auto sc = sdf_lod::build_lod_scene_data(edits, inst, cfg);

    sdf_lod::LodRendererOptions opt{};
    opt.max_bake_per_frame = 4096;
    sdf_lod::LodFp32Renderer renderer(2560, 1440, opt);
    renderer.set_scene(sc, &budget);

    cam.debug_mode = sdf_lod::lod_debug_shaded;
    cam.emit_depth_diag = true;
    cam.enable_ssao = true;
    sdf_lod::LodStepStats conv{};
    renderer.converge(cam, 48, &conv, &budget);
    cam.freeze_stream = true;

    cam.enable_hq_shadows = false;
    renderer.render_step(cam, false, false, nullptr, &budget);
    std::vector<uint8_t> rgba_noshad;
    renderer.readback_frame(&rgba_noshad, nullptr);

    std::vector<double> shad_ms;
    cam.enable_hq_shadows = true;
    for (int i = 0; i < 6; ++i) {
        const auto st = renderer.render_step(cam, false, false, nullptr, &budget);
        if (i >= 1) shad_ms.push_back(st.render_gpu_ms);
    }
    std::vector<uint8_t> rgba_shad;
    renderer.readback_frame(&rgba_shad, nullptr);

    std::sort(shad_ms.begin(), shad_ms.end());
    const double med_ms = shad_ms[shad_ms.size() / 2];

    auto avg_luma_patch = [&](const std::vector<uint8_t>& buf, uint32_t cx, uint32_t cy) -> double {
        double sum = 0.0;
        uint32_t cnt = 0;
        for (int dy = -6; dy <= 6; ++dy) {
            for (int dx = -6; dx <= 6; ++dx) {
                const size_t i = (size_t(int(cy) + dy) * 2560u + size_t(int(cx) + dx)) * 4u;
                sum += (double(buf[i]) + double(buf[i + 1]) + double(buf[i + 2])) / 3.0;
                ++cnt;
            }
        }
        return sum / double(cnt);
    };

    const double lit_center_off = avg_luma_patch(rgba_noshad, 1280u, 720u);
    const double lit_center_on  = avg_luma_patch(rgba_shad,   1280u, 720u);
    const double unocc_off = avg_luma_patch(rgba_noshad, 720u, 880u);
    const double unocc_on  = avg_luma_patch(rgba_shad,   720u, 880u);

    if (med_ms > 4.0) {
        throw std::runtime_error("Probe_SoderlundShadows_Gate exceeded 4.0 ms @ 1440p: " + std::to_string(med_ms));
    }
    if ((lit_center_off - lit_center_on) < 25.0 || std::abs(unocc_on - unocc_off) > 3.0) {
        throw std::runtime_error("Probe_SoderlundShadows_Gate shadow check failed: center off=" +
                                 std::to_string(lit_center_off) + " on=" + std::to_string(lit_center_on) +
                                 " unocc off=" + std::to_string(unocc_off) + " on=" + std::to_string(unocc_on));
    }
    std::printf("[PASS] Probe_SoderlundShadows_Gate (1440p Shaded+SSAO+HQShad=%.3f ms, shadow drop=%.1f, lit diff=%.2f)\n",
                med_ms, lit_center_off - lit_center_on, std::abs(unocc_on - unocc_off));
}

void test_lod_shell_box_gpu_cpu_parity(BenchGpuBudget& budget) {
    // P-033.1: Hollow Box (half=10mm, h=1.5mm -> wall=3mm, cavity [-7,+7]) cut open via Half (z <= 0)
    // Verifies mx8 solid-interior culling is disabled when Shell is set and GPU matches CPU <= 0.5 px.
    sdf_engine::Edit box = make_edit(
        sdf_engine::PrimitiveType::Box, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f,
        {0.0f, 0.0f, 0.0f}, {20.0f, 20.0f, 20.0f, 0, 0, 0, 0, 0});
    sdf_engine::set_edit_shell_half(box, 1.5f);

    sdf_engine::Edit clip_z = make_edit(
        sdf_engine::PrimitiveType::Box, sdf_engine::Operation::Intersect, sdf_engine::BlendMode::None, 0.0f,
        {0.0f, 0.0f, -15.0f}, {30.0f, 30.0f, 30.0f, 0, 0, 0, 0, 0});

    std::vector<sdf_engine::Edit> edits{box, clip_z};
    std::vector<sdf::BrickInstruction> inst{
        {sdf::BrickInstructionKind::Begin},
        {sdf::BrickInstructionKind::Edit, 0u, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f},
        {sdf::BrickInstructionKind::Edit, 1u, sdf_engine::Operation::Intersect, sdf_engine::BlendMode::None, 0.0f},
        {sdf::BrickInstructionKind::End, 0u, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f},
    };

    const sdf::BrickProgram cpu_unclamped(edits, inst, 50.0f, sdf::CullingMode::ConservativeAll);
    const sdf::BrickProgram cpu_prog(edits, inst, 0.25f, sdf::CullingMode::ConservativeAll);
    const float d_cavity = cpu_unclamped.eval_full(sdf::Vec3(0.0f, 0.0f, -2.0f));
    const float d_wall = cpu_unclamped.eval_full(sdf::Vec3(8.5f, 0.0f, -2.0f));
    const float d_cut = cpu_unclamped.eval_full(sdf::Vec3(0.0f, 0.0f, 2.0f));
    if (d_cavity <= 4.5f || d_wall >= -1.0f || d_cut <= 1.0f) {
        throw std::runtime_error("BrickProgram hollow shell sign check failed: cavity=" +
                                 std::to_string(d_cavity) + " wall=" + std::to_string(d_wall));
    }

    sdf_lod::LodSceneConfig cfg{};
    cfg.min_coarse_level = 4;
    cfg.max_coarse_level = 6;
    cfg.domain_pad_mm = 2.0f;
    const auto scene = sdf_lod::build_lod_scene_data(edits, inst, cfg);
    sdf_lod::LodRendererOptions opt{};
    sdf_lod::LodFp32Renderer renderer(256, 256, opt);
    renderer.set_scene(scene, &budget);

    auto cam = make_front_cam({18.0f, 12.0f, 28.0f}, {0.0f, 0.0f, -3.0f}, 256, 256);
    sdf_lod::LodStepStats st{};
    renderer.converge(cam, 48, &st, &budget);
    cam.freeze_stream = true;
    cam.run_error_pass = true;
    cam.error_full_frame = true;
    const auto st_diag = renderer.render_step(cam, true, false, nullptr, &budget);
    std::vector<sdf_lod::LodDiagPixel> diag;
    renderer.readback_frame(nullptr, &diag);

    uint32_t interior_back_hits = 0u;
    uint32_t hit_checks = 0u, hit_ok = 0u;
    for (uint32_t py = 32u; py < 224u; py += 2u) {
        for (uint32_t px = 32u; px < 224u; px += 2u) {
            const auto& dp = diag[size_t(py) * 256u + px];
            if (dp.status() == 0u || !std::isfinite(dp.hit_t)) continue;
            const float nx = 2.0f * (float(px) + 0.5f) / 256.0f - 1.0f;
            const float ny = 1.0f - 2.0f * (float(py) + 0.5f) / 256.0f;
            const sdf::Vec3 dir(
                cam.forward[0] + cam.right[0] * (nx * cam.proj_scale_x) + cam.up[0] * (ny * cam.proj_scale_y),
                cam.forward[1] + cam.right[1] * (nx * cam.proj_scale_x) + cam.up[1] * (ny * cam.proj_scale_y),
                cam.forward[2] + cam.right[2] * (nx * cam.proj_scale_x) + cam.up[2] * (ny * cam.proj_scale_y));
            const sdf::Vec3 hit_p(cam.eye[0] + dir.x * dp.hit_t,
                                  cam.eye[1] + dir.y * dp.hit_t,
                                  cam.eye[2] + dir.z * dp.hit_t);
            const float d_exact = cpu_prog.eval_full(hit_p);
            const float px_world = (2.0f * std::max(0.1f, dp.view_depth) * cam.proj_scale_y) / 256.0f;
            ++hit_checks;
            if (std::abs(d_exact) / px_world <= 0.5f) ++hit_ok;
            if (hit_p.z < -4.0f && std::abs(hit_p.x) < 7.0f && std::abs(hit_p.y) < 7.0f) {
                ++interior_back_hits;
            }
        }
    }
    if (hit_checks < 50u || hit_ok != hit_checks || interior_back_hits < 10u) {
        throw std::runtime_error("Hollow shell GPU/CPU check failed: ok=" + std::to_string(hit_ok) + "/" +
                                 std::to_string(hit_checks) + " interior_back_hits=" +
                                 std::to_string(interior_back_hits));
    }
    if (st_diag.error_checked == 0u ||
        double(st_diag.error_within_half) / double(st_diag.error_checked) < 0.99) {
        throw std::runtime_error("Hollow shell GPU error pass < 99%: " +
                                 std::to_string(st_diag.error_within_half) + "/" +
                                 std::to_string(st_diag.error_checked));
    }
    std::printf("[PASS] lod_shell_box_gpu_cpu_parity (hits=%u/%u, cavity_back=%u, err=%u/%u)\n",
                hit_ok, hit_checks, interior_back_hits, st_diag.error_within_half, st_diag.error_checked);
}

} // namespace

int main() {
    return run_guarded_bench([](BenchGpuBudget& budget) {
        try {
            test_lod_hash_cas_and_dedup(budget);
            test_lod_edit_bvh_select_matches_brick_program(budget);
            test_lod_seam_fallback_no_solid_face_or_pinholes(budget);
            test_lod_14_primitives_bounds_coverage(budget);
            test_lod_multi_bank_tombstone_rehash(budget);
            test_lod_10k_blended_roundcones_local_band(budget);
            test_lod_deep_nested_smooth_blend_10_levels(budget);
            test_probe_ssao_budget_1440p(budget);
            test_probe_soderlund_shadows_gate(budget);
            test_lod_shell_box_gpu_cpu_parity(budget);
            std::printf("LOD_FP32_TESTS_ALL_PASSED\n");
            return 0;
        } catch (const std::exception& ex) {
            std::fprintf(stderr, "LOD_FP32_TEST_FAILED: %s\n", ex.what());
            return 1;
        }
    });
}
