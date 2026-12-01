#include "lod_fp32_render.h"
#include "bench_guard.h"
#include "dirty_region.h"
#include "sdf_bounds.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

uint32_t pack_lo(int32_t bx, int32_t by) {
    return (uint32_t(bx + int32_t(sdf_lod::lod_coord_bias)) & 0xffffu) |
           ((uint32_t(by + int32_t(sdf_lod::lod_coord_bias)) & 0xffffu) << 16);
}
uint32_t pack_hi(int32_t bz, uint32_t level) {
    return (uint32_t(bz + int32_t(sdf_lod::lod_coord_bias)) & 0xffffu) |
           ((level & 0xfu) << 16);
}

sdf_engine::Edit make_rand_gpu_edit(std::mt19937_64& rng, unsigned depth, float pos_range = 6.5f) {
    std::uniform_int_distribution<int> prim_dist(0, static_cast<int>(sdf_engine::PrimitiveType::COUNT) - 1);
    std::uniform_int_distribution<int> op_dist(0, depth > 0 ? static_cast<int>(sdf_engine::Operation::COUNT) - 1 : 1);
    std::uniform_int_distribution<int> blend_dist(0, static_cast<int>(sdf_engine::BlendMode::COUNT) - 1);
    std::uniform_real_distribution<float> pos_d(-pos_range, pos_range);
    std::uniform_real_distribution<float> q_d(-1.0f, 1.0f);
    std::uniform_real_distribution<float> s_d(0.25f, 4.0f);
    std::uniform_real_distribution<float> k_d(0.0f, 0.35f);
    std::uniform_int_distribution<int> coin(0, 1);

    sdf_engine::Edit e{};
    e.type = static_cast<sdf_engine::PrimitiveType>(prim_dist(rng));
    e.op = static_cast<sdf_engine::Operation>(op_dist(rng));
    e.blend = coin(rng) == 0 ? sdf_engine::BlendMode::None : static_cast<sdf_engine::BlendMode>(blend_dist(rng));
    e.blend_radius_k = (e.blend == sdf_engine::BlendMode::None) ? 0.0f : k_d(rng);

    hlslpp::float4 q(q_d(rng), q_d(rng), q_d(rng), q_d(rng));
    if (float(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w) < 1e-4f) {
        q = hlslpp::float4(0.0f, 0.0f, 0.0f, 1.0f);
    }
    e.transform = sdf::make_transform({pos_d(rng), pos_d(rng), pos_d(rng)}, q, s_d(rng));

    switch (e.type) {
    case sdf_engine::PrimitiveType::Box:
        e.params[0] = 1.6f; e.params[1] = 1.4f; e.params[2] = 1.8f; break;
    case sdf_engine::PrimitiveType::RoundedBox:
        e.params[0] = 1.6f; e.params[1] = 1.4f; e.params[2] = 1.6f; e.params[3] = 0.15f; break;
    case sdf_engine::PrimitiveType::Cylinder:
        e.params[0] = 0.7f; e.params[1] = 1.6f; break;
    case sdf_engine::PrimitiveType::RoundedCylinder:
        e.params[0] = 0.7f; e.params[1] = 1.6f; e.params[2] = 0.12f; break;
    case sdf_engine::PrimitiveType::Cone:
        e.params[0] = 0.8f; e.params[1] = 1.6f; break;
    case sdf_engine::PrimitiveType::RoundedCone:
        e.params[0] = 0.8f; e.params[1] = 0.4f; e.params[2] = 1.6f; e.params[3] = 0.12f; break;
    case sdf_engine::PrimitiveType::Capsule:
        e.params[0] = 0.0f; e.params[1] = -0.6f; e.params[2] = 0.0f;
        e.params[3] = 0.0f; e.params[4] =  0.6f; e.params[5] = 0.0f; e.params[6] = 0.55f; break;
    case sdf_engine::PrimitiveType::RoundCone:
        e.params[0] = 0.0f; e.params[1] = -0.6f; e.params[2] = 0.0f;
        e.params[3] = 0.0f; e.params[4] =  0.6f; e.params[5] = 0.0f;
        e.params[6] = 0.65f; e.params[7] = 0.35f; break;
    case sdf_engine::PrimitiveType::Torus:
        e.params[0] = 0.75f; e.params[1] = 0.25f; break;
    case sdf_engine::PrimitiveType::Link:
        e.params[0] = 0.4f; e.params[1] = 0.5f; e.params[2] = 0.2f; break;
    case sdf_engine::PrimitiveType::HexPrism:
        e.params[0] = 0.7f; e.params[1] = 1.4f; break;
    case sdf_engine::PrimitiveType::Coin:
        e.params[0] = 0.8f; e.params[1] = 0.8f; break;
    case sdf_engine::PrimitiveType::StretchedCylinder:
        e.params[0] = 0.9f; e.params[1] = 0.5f; e.params[2] = 1.2f; break;
    case sdf_engine::PrimitiveType::Bicapsule:
        e.params[0] = 0.55f; e.params[1] = 0.35f; e.params[2] = 0.7f; break;
    case sdf_engine::PrimitiveType::Ellipsoid:
        e.params[0] = 1.6f; e.params[1] = 0.85f; e.params[2] = 1.2f; break;
    case sdf_engine::PrimitiveType::EllipticCylinder:
        e.params[0] = 1.5f; e.params[1] = 0.85f; e.params[2] = 1.4f; e.params[3] = 0.12f; break;
    case sdf_engine::PrimitiveType::TriQuadPrism:
        e.params[0] = 0.8f; e.params[1] = 0.35f; e.params[2] = -0.15f;
        e.params[3] = 0.65f; e.params[4] = 1.3f; e.params[5] = 0.1f; break;
    case sdf_engine::PrimitiveType::Rhombus:
        e.params[0] = 1.5f; e.params[1] = 1.8f; e.params[2] = 1.1f;
        e.params[3] = 0.25f; e.params[4] = 0.12f; break;
    case sdf_engine::PrimitiveType::TubeSeg:
        e.params[0] = 0.8f; e.params[1] = 0.45f; e.params[2] = 0.55f; e.params[3] = 1.1f;
        e.params[4] = 0.4f; e.params[5] = 0.1f; e.params[6] = 0.1f;
        e.params[7] = float(2 | (1 << 2) | (0 << 4) | (2 << 6) | (8 << 8)); break;
    case sdf_engine::PrimitiveType::TubeArc:
        e.params[0] = 1.1f; e.params[1] = 0.85f; e.params[2] = 0.4f; e.params[3] = 0.35f;
        e.params[4] = 1.0f; e.params[5] = 0.4f; e.params[6] = 0.08f;
        e.params[7] = float(2 | (1 << 4) | (1 << 6) | (8 << 8)) + 0.5f; break;
    case sdf_engine::PrimitiveType::PolygonPrism:
        e.params[0] = 0.85f; e.params[1] = 0.5f; e.params[2] = 1.4f;
        e.params[3] = 5.0f; e.params[4] = 0.4f; e.params[5] = 0.08f; e.params[6] = 0.0f; break;
    case sdf_engine::PrimitiveType::ProfileSweep:
        e.params[0] = 0.9f; e.params[1] = 0.75f; e.params[2] = 0.8f; e.params[3] = 0.25f;
        e.params[4] = 0.08f; e.params[5] = 0.35f; e.params[6] = 0.08f; e.params[7] = 0.0f; break;
    case sdf_engine::PrimitiveType::Contour2D:
        e.params[0] = 0.0f; e.params[1] = 0.0f; e.params[2] = 0.8f; e.params[3] = 0.08f;
        e.params[4] = 1.1f; e.params[5] = 0.9f; e.params[6] = 0.0f; e.params[7] = 0.0f; break;
    case sdf_engine::PrimitiveType::TubeCurve:
    default:
        e.params[0] = 0.0f; e.params[1] = 0.0f; e.params[2] = 0.7f; e.params[3] = 0.5f;
        e.params[4] = 0.8f; e.params[5] = 0.0f; e.params[6] = 0.0f; e.params[7] = 0.0f; break;
    }
    return e;
}

void seed_canonical_k4_k5_bricks(sdf_lod::LodFp32Renderer& renderer) {
    // Seed a fixed camera-independent set of bricks at k=4 ([-5.6..5.6]^3 -> 8^3 = 512 bricks)
    // and k=5 ([-5.6..5.6]^3 -> 4^3 = 64 bricks) so zero memory eviction occurs.
    std::vector<sdf_lod::BrickMetaGPU> entries;
    entries.reserve(576u);
    for (int z = -4; z < 4; ++z) {
        for (int y = -4; y < 4; ++y) {
            for (int x = -4; x < 4; ++x) {
                entries.push_back({pack_lo(x, y), pack_hi(z, 4u), 0u, 0u});
            }
        }
    }
    for (int z = -2; z < 2; ++z) {
        for (int y = -2; y < 2; ++y) {
            for (int x = -2; x < 2; ++x) {
                entries.push_back({pack_lo(x, y), pack_hi(z, 5u), 0u, 0u});
            }
        }
    }
    renderer.test_only_force_hash_lookup_batch(entries);
}

void assert_k4_digests_equal(const std::vector<sdf_lod::LodFp32Renderer::LodBrickDigest>& inc,
                             const std::vector<sdf_lod::LodFp32Renderer::LodBrickDigest>& full,
                             const char* phase_label) {
    if (inc.size() != full.size()) {
        throw std::runtime_error(std::string(phase_label) + " brick count mismatch: inc=" +
                                 std::to_string(inc.size()) + " full=" + std::to_string(full.size()));
    }
    for (size_t i = 0; i < inc.size(); ++i) {
        if (inc[i].key_lo != full[i].key_lo || inc[i].key_hi != full[i].key_hi ||
            inc[i].meta_digest != full[i].meta_digest || inc[i].voxel_digest != full[i].voxel_digest) {
            throw std::runtime_error(std::string(phase_label) + " bitwise G5 mismatch at sorted brick #" +
                                     std::to_string(i));
        }
    }
}

void test_g5_gpu_incremental_vs_full_fuzz(BenchGpuBudget& budget) {
    std::mt19937_64 rng(0x65DF22026ULL);

    // 1. Fixed large-margin scene across nested groups (depth <= 8) and diverse primitives.
    sdf_lod::LodSceneConfig cfg{};
    cfg.min_coarse_level = 6;
    cfg.max_coarse_level = 7;
    cfg.max_coarse_bricks = 4096;
    cfg.min_lod_level = 4;

    sdf_lod::LodRendererOptions opt{};
    opt.slot_shift_x = 5; opt.slot_shift_y = 5; opt.slot_count_z = 32; // 32768 slots (no eviction)
    opt.meta_pool_cap = 65536;
    opt.hash_table_pow2 = 17;
    opt.max_bake_per_frame = 2048;

    sdf_lod::LodFp32Renderer r_inc(256, 256, opt);
    sdf_lod::LodFp32Renderer r_full(256, 256, opt);

    // Anchor box corners (-24..24) keep coarse domain fixed at [-25..25]^3 without eviction pressure.
    auto make_initial_scene = [&](std::vector<sdf_engine::Edit>& edits, std::vector<sdf::BrickInstruction>& inst) {
        edits.clear();
        inst.clear();
        edits.push_back(make_rand_gpu_edit(rng, 0u, 1.0f));
        edits.back().type = sdf_engine::PrimitiveType::Box;
        edits.back().op = sdf_engine::Operation::Union;
        edits.back().blend = sdf_engine::BlendMode::None;
        edits.back().blend_radius_k = 0.0f;
        edits.back().transform = sdf::make_transform({-24.0f, -24.0f, -24.0f}, {0, 0, 0, 1}, 1.0f);
        edits.back().params[0] = 1.0f; edits.back().params[1] = 1.0f; edits.back().params[2] = 1.0f;
        inst.push_back({sdf::BrickInstructionKind::Edit, 0u, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f});

        edits.push_back(edits[0]);
        edits.back().transform = sdf::make_transform({24.0f, 24.0f, 24.0f}, {0, 0, 0, 1}, 1.0f);
        inst.push_back({sdf::BrickInstructionKind::Edit, 1u, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f});

        // Include explicit high-scale 0.25..4.0 primitives on first sequence
        {
            auto big_rc = make_rand_gpu_edit(rng, 0u, 2.0f);
            big_rc.type = sdf_engine::PrimitiveType::RoundCone;
            big_rc.op = sdf_engine::Operation::Union;
            big_rc.transform = sdf::make_transform({0.0f, 0.0f, 0.0f}, {0.0f, 0.38268f, 0.0f, 0.92388f}, 4.0f);
            constexpr float kBigRcParams[8]{0.0f, -0.6f, 0.0f, 0.0f, 0.6f, 0.0f, 0.65f, 0.35f};
            std::copy_n(kBigRcParams, 8, big_rc.params);
            edits.push_back(big_rc);
            inst.push_back({sdf::BrickInstructionKind::Edit, 2u, big_rc.op, big_rc.blend, big_rc.blend_radius_k});
        }

        unsigned depth = 0;
        for (int i = 0; i < 36; ++i) {
            const uint32_t act = uint32_t(rng() % 6u);
            if (act == 0u && depth < 7u) {
                inst.push_back({sdf::BrickInstructionKind::Begin});
                ++depth;
                continue;
            }
            if (act == 1u && depth > 0u) {
                const auto g = make_rand_gpu_edit(rng, depth - 1u, 3.0f);
                inst.push_back({sdf::BrickInstructionKind::End, 0u, g.op, g.blend, g.blend_radius_k});
                --depth;
                continue;
            }
            const auto e = make_rand_gpu_edit(rng, depth, 4.5f);
            const uint32_t ei = static_cast<uint32_t>(edits.size());
            edits.push_back(e);
            inst.push_back({sdf::BrickInstructionKind::Edit, ei, e.op, e.blend, e.blend_radius_k});
        }
        while (depth > 0u) {
            const auto g = make_rand_gpu_edit(rng, depth - 1u, 3.0f);
            inst.push_back({sdf::BrickInstructionKind::End, 0u, g.op, g.blend, g.blend_radius_k});
            --depth;
        }
    };

    uint64_t total_ops_applied = 0;
    uint32_t verified_checkpoints = 0;
    uint32_t incremental_steps = 0;
    uint32_t total_steps = 0;

    // 25 independent random sequences; each mutates 400 random ops (10,000 total GPU CSG operations)
    // using incremental patch batches, structural add/remove, undo/redo, and verifies bit-exact k>=4 digests!
    for (uint32_t seq_run = 0; seq_run < 25u; ++seq_run) {
        std::vector<sdf_engine::Edit> edits;
        std::vector<sdf::BrickInstruction> inst;
        make_initial_scene(edits, inst);

        auto base_sc = sdf_lod::build_lod_scene_data(edits, inst, cfg);
        r_inc.set_scene(base_sc, &budget);
        seed_canonical_k4_k5_bricks(r_inc);

        // Save undo stack snapshots and run incremental mutations
        struct UndoEntry {
            std::vector<sdf_engine::Edit> edits;
            std::vector<sdf::BrickInstruction> inst;
            sdf::DirtyRegion dirty;
        };
        std::vector<UndoEntry> undo_stack;

        constexpr uint32_t steps_per_run = 20u;
        constexpr uint32_t ops_per_step = 20u; // 25 * 20 * 20 = 10,000 random ops
        for (uint32_t s = 0; s < steps_per_run; ++s) {
            const uint32_t kind = s % 4u;
            if (kind == 0u || kind == 1u) {
                // Batch of 20 random in-place edit mutations (all 14 primitives, scales 0.25..4, blend k)
                std::vector<std::pair<uint32_t, sdf_engine::Edit>> patches;
                patches.reserve(ops_per_step);
                for (uint32_t m = 0; m < ops_per_step; ++m) {
                    const uint32_t idx = 2u + uint32_t(rng() % (edits.size() - 2u));
                    unsigned edepth = 0u;
                    for (uint32_t p = 0; p < uint32_t(inst.size()); ++p) {
                        if (inst[p].kind == sdf::BrickInstructionKind::Begin) ++edepth;
                        else if (inst[p].kind == sdf::BrickInstructionKind::End) --edepth;
                        else if (inst[p].kind == sdf::BrickInstructionKind::Edit && inst[p].edit_index == idx) break;
                    }
                    auto ne = make_rand_gpu_edit(rng, edepth, 6.0f);
                    edits[idx] = ne;
                    patches.emplace_back(idx, ne);
                }
                const auto ist = r_inc.update_edits_incremental(patches, true, &budget);
                if (ist.select_overflow != 0u) {
                    throw std::runtime_error("G5 fuzz hit select overflow: " + std::to_string(ist.select_overflow));
                }
                ++total_steps;
                if (ist.fell_back_to_full) {
                    seed_canonical_k4_k5_bricks(r_inc);
                } else {
                    ++incremental_steps;
                }
                total_ops_applied += ops_per_step;
            } else if (kind == 2u && undo_stack.size() < 4u) {
                // Structural add of multiple random edits with DirtyRegion
                sdf::DirtyRegion d;
                UndoEntry prev{edits, inst, {}};
                for (uint32_t m = 0; m < ops_per_step; ++m) {
                    auto ne = make_rand_gpu_edit(rng, 0u, 4.5f);
                    const uint32_t ei = static_cast<uint32_t>(edits.size());
                    edits.push_back(ne);
                    inst.push_back({sdf::BrickInstructionKind::Edit, ei, ne.op, ne.blend, ne.blend_radius_k});
                    if (auto b = sdf::edit_influence_bounds0(ne)) d.add_box(*b);
                }
                prev.dirty = d;
                undo_stack.push_back(std::move(prev));

                auto new_sc = sdf_lod::build_lod_scene_data(edits, inst, cfg);
                new_sc.k_top = r_inc.scene().k_top;
                new_sc.coarse_first = r_inc.scene().coarse_first;
                new_sc.coarse_grid = r_inc.scene().coarse_grid;
                const auto ast = r_inc.apply_scene_dirty(new_sc, d, true, &budget);
                ++total_steps;
                if (ast.fell_back_to_full) seed_canonical_k4_k5_bricks(r_inc);
                else ++incremental_steps;
                total_ops_applied += ops_per_step;
            } else {
                // Undo or modify fallback
                if (!undo_stack.empty()) {
                    const auto entry = std::move(undo_stack.back());
                    undo_stack.pop_back();
                    edits = entry.edits;
                    inst = entry.inst;
                    auto new_sc = sdf_lod::build_lod_scene_data(edits, inst, cfg);
                    new_sc.k_top = r_inc.scene().k_top;
                    new_sc.coarse_first = r_inc.scene().coarse_first;
                    new_sc.coarse_grid = r_inc.scene().coarse_grid;
                    const auto ast = r_inc.apply_scene_dirty(new_sc, entry.dirty, true, &budget);
                    ++total_steps;
                    if (ast.fell_back_to_full) seed_canonical_k4_k5_bricks(r_inc);
                    else ++incremental_steps;
                    total_ops_applied += ops_per_step;
                } else {
                    std::vector<std::pair<uint32_t, sdf_engine::Edit>> patches;
                    for (uint32_t m = 0; m < ops_per_step; ++m) {
                        const uint32_t idx = 2u + uint32_t(rng() % (edits.size() - 2u));
                        auto ne = make_rand_gpu_edit(rng, 0u, 4.5f);
                        edits[idx] = ne;
                        patches.emplace_back(idx, ne);
                    }
                    const auto ist = r_inc.update_edits_incremental(patches, true, &budget);
                    ++total_steps;
                    if (ist.fell_back_to_full) seed_canonical_k4_k5_bricks(r_inc);
                    else ++incremental_steps;
                    total_ops_applied += ops_per_step;
                }
            }
        }

        // Synchronize instruction op/blend metadata (note: patch path only updates Edit structs,
        // while instructions retain metadata for Edit, which shaders read from gEdits for Edit instructions).
        const auto inc_digests = r_inc.test_only_hash_k4_bricks(4u, &budget);

        auto clean_sc = sdf_lod::build_lod_scene_data(edits, inst, cfg);
        clean_sc.k_top = r_inc.scene().k_top;
        clean_sc.coarse_first = r_inc.scene().coarse_first;
        clean_sc.coarse_grid = r_inc.scene().coarse_grid;
        r_full.set_scene(clean_sc, &budget);
        seed_canonical_k4_k5_bricks(r_full);
        const auto full_digests = r_full.test_only_hash_k4_bricks(4u, &budget);

        assert_k4_digests_equal(inc_digests, full_digests, "G5_GPU_Fuzz");
        ++verified_checkpoints;
    }

    std::printf("[PASS] test_g5_gpu_incremental_vs_full_fuzz (ops=%llu, inc_steps=%u/%u, checkpoints=%u, mismatches=0)\n",
                static_cast<unsigned long long>(total_ops_applied), incremental_steps, total_steps, verified_checkpoints);
}

void test_g5_eviction_order_determinism(BenchGpuBudget& budget) {
    // ENGINE_DESIGN §1.1 G5 clarification: same scene + same camera sequence -> bit-identical eviction order.
    std::vector<sdf_engine::Edit> edits;
    std::vector<sdf::BrickInstruction> inst;
    for (int i = 0; i < 6; ++i) {
        sdf_engine::Edit e{};
        e.type = sdf_engine::PrimitiveType::RoundedBox;
        e.op = sdf_engine::Operation::Union;
        e.blend = sdf_engine::BlendMode::Smooth;
        e.blend_radius_k = 0.5f;
        e.transform = sdf::make_transform({-10.0f + float(i) * 4.0f, 0.0f, 0.0f}, {0, 0, 0, 1}, 1.0f);
        e.params[0] = 6.0f; e.params[1] = 6.0f; e.params[2] = 6.0f; e.params[3] = 0.6f;
        edits.push_back(e);
        inst.push_back({sdf::BrickInstructionKind::Edit, uint32_t(i), e.op, e.blend, e.blend_radius_k});
    }
    sdf_lod::LodSceneConfig cfg{};
    cfg.min_coarse_level = 6;
    cfg.max_coarse_level = 6;
    cfg.min_lod_level = 2;
    const auto sc = sdf_lod::build_lod_scene_data(edits, inst, cfg);

    // Deliberately tight 256-slot atlas so LRU eviction & tombstone rehash fire repeatedly.
    sdf_lod::LodRendererOptions tight{};
    tight.slot_shift_x = 3; tight.slot_shift_y = 3; tight.slot_count_z = 4; // 256 slots
    tight.meta_pool_cap = 2048;
    tight.hash_table_pow2 = 12;
    tight.max_bake_per_frame = 256;
    tight.evict_target_free_slots = 48;

    auto run_sequence = [&](std::vector<sdf_lod::LodFp32Renderer::LodBrickDigest>& out_digests,
                            std::vector<uint32_t>& out_tomb_trace) {
        sdf_lod::LodFp32Renderer renderer(256, 256, tight);
        renderer.set_scene(sc, &budget);
        for (int f = 0; f < 24; ++f) {
            const float ang = float(f) * 0.25f;
            const float ex = 18.0f * std::sin(ang);
            const float ez = -18.0f * std::cos(ang);
            const float len = std::sqrt(ex * ex + ez * ez);
            const std::array<float, 3> fwd{-ex / len, 0.0f, -ez / len};
            const std::array<float, 3> rgt{-fwd[2], 0.0f, fwd[0]};
            sdf_lod::LodCameraParams cam{};
            cam.eye = {ex, 1.0f, ez};
            cam.forward = fwd;
            cam.right = rgt;
            cam.up = {0.0f, 1.0f, 0.0f};
            cam.proj_scale_x = 0.36397f;
            cam.proj_scale_y = 0.36397f;
            cam.lod_scale = 1.0f;
            const auto st = renderer.render_step(cam, false, false, nullptr, &budget);
            out_tomb_trace.push_back(st.tombstones);
            out_tomb_trace.push_back(st.free_slots);
            out_tomb_trace.push_back(st.accepted_bakes);
            out_tomb_trace.push_back(st.raw_requests);
        }
        out_digests = renderer.test_only_hash_k4_bricks(0u, &budget);
    };

    std::vector<sdf_lod::LodFp32Renderer::LodBrickDigest> d1, d2;
    std::vector<uint32_t> t1, t2;
    run_sequence(d1, t1);
    run_sequence(d2, t2);

    if (t1 != t2) {
        for (size_t i = 0; i < t1.size(); i += 4) {
            if (t1[i] != t2[i] || t1[i + 1] != t2[i + 1] || t1[i + 2] != t2[i + 2] || t1[i + 3] != t2[i + 3]) {
                throw std::runtime_error("Eviction trace mismatch at frame " + std::to_string(i / 4) +
                    ": t1=(tomb=" + std::to_string(t1[i]) + ",fs=" + std::to_string(t1[i + 1]) +
                    ",acc=" + std::to_string(t1[i + 2]) + ",raw=" + std::to_string(t1[i + 3]) +
                    ") t2=(tomb=" + std::to_string(t2[i]) + ",fs=" + std::to_string(t2[i + 1]) +
                    ",acc=" + std::to_string(t2[i + 2]) + ",raw=" + std::to_string(t2[i + 3]) + ")");
            }
        }
    }
    assert_k4_digests_equal(d1, d2, "G5_Eviction_Cache_Set");
    bool saw_eviction = false;
    for (size_t i = 0; i < t1.size(); i += 4) {
        if (t1[i] > 0u) { saw_eviction = true; break; }
    }
    if (!saw_eviction) {
        throw std::runtime_error("Eviction test never triggered LRU eviction under 256-slot cap");
    }
    std::printf("[PASS] test_g5_eviction_order_determinism (frames=24, slots=256, bricks=%zu, identical trace/keys/voxels)\n",
                d1.size());
}

} // namespace

int main() {
    return run_guarded_bench([](BenchGpuBudget& budget) {
        try {
            test_g5_gpu_incremental_vs_full_fuzz(budget);
            test_g5_eviction_order_determinism(budget);
            std::printf("G5_DETERMINISM_TESTS_ALL_PASSED\n");
            return 0;
        } catch (const std::exception& ex) {
            std::fprintf(stderr, "G5_DETERMINISM_TEST_FAILED: %s\n", ex.what());
            return 1;
        }
    });
}
