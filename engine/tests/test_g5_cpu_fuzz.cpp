#include "brick_program.h"
#include "sdf_bounds.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace {

sdf_engine::Edit make_random_edit(std::mt19937_64& rng, bool inside_brick, unsigned depth) {
    std::uniform_int_distribution<int> prim_dist(0, static_cast<int>(sdf_engine::PrimitiveType::COUNT) - 1);
    std::uniform_int_distribution<int> op_dist(0, depth > 0 ? static_cast<int>(sdf_engine::Operation::COUNT) - 1 : 1);
    std::uniform_int_distribution<int> blend_dist(0, static_cast<int>(sdf_engine::BlendMode::COUNT) - 1);
    std::uniform_real_distribution<float> pos_local(-1.5f, 2.5f);
    std::uniform_real_distribution<float> pos_far(12.0f, 90.0f);
    std::uniform_real_distribution<float> quat_dist(-1.0f, 1.0f);
    std::uniform_real_distribution<float> scale_dist(0.25f, 4.0f);
    std::uniform_real_distribution<float> k_dist(0.0f, 0.35f);
    std::uniform_int_distribution<int> coin(0, 1);

    sdf_engine::Edit e{};
    e.type = static_cast<sdf_engine::PrimitiveType>(prim_dist(rng));
    e.op = static_cast<sdf_engine::Operation>(op_dist(rng));
    e.blend = (coin(rng) == 0) ? sdf_engine::BlendMode::None : static_cast<sdf_engine::BlendMode>(blend_dist(rng));
    e.blend_radius_k = (e.blend == sdf_engine::BlendMode::None) ? 0.0f : k_dist(rng);

    const std::array<float, 3> p = inside_brick
        ? std::array<float, 3>{pos_local(rng), pos_local(rng), pos_local(rng)}
        : std::array<float, 3>{(coin(rng) ? 1.0f : -1.0f) * pos_far(rng), pos_local(rng), pos_local(rng)};

    hlslpp::float4 q(quat_dist(rng), quat_dist(rng), quat_dist(rng), quat_dist(rng));
    if (float(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w) < 1e-4f) {
        q = hlslpp::float4(0.0f, 0.0f, 0.0f, 1.0f);
    }
    e.transform = sdf::make_transform({p[0], p[1], p[2]}, q, scale_dist(rng));

    // Valid canonical base params for each of the 14 primitive types
    switch (e.type) {
    case sdf_engine::PrimitiveType::Box:
        e.params[0] = 0.8f; e.params[1] = 0.7f; e.params[2] = 0.9f; break;
    case sdf_engine::PrimitiveType::RoundedBox:
        e.params[0] = 0.9f; e.params[1] = 0.8f; e.params[2] = 0.7f; e.params[3] = 0.1f; break;
    case sdf_engine::PrimitiveType::Cylinder:
        e.params[0] = 0.45f; e.params[1] = 0.9f; break;
    case sdf_engine::PrimitiveType::RoundedCylinder:
        e.params[0] = 0.45f; e.params[1] = 0.9f; e.params[2] = 0.08f; break;
    case sdf_engine::PrimitiveType::Cone:
        e.params[0] = 0.5f; e.params[1] = 0.9f; break;
    case sdf_engine::PrimitiveType::RoundedCone:
        e.params[0] = 0.5f; e.params[1] = 0.25f; e.params[2] = 0.9f; e.params[3] = 0.08f; break;
    case sdf_engine::PrimitiveType::Capsule:
        e.params[0] = 0.0f; e.params[1] = -0.35f; e.params[2] = 0.0f;
        e.params[3] = 0.0f; e.params[4] =  0.35f; e.params[5] = 0.0f; e.params[6] = 0.35f; break;
    case sdf_engine::PrimitiveType::RoundCone:
        e.params[0] = 0.0f; e.params[1] = -0.35f; e.params[2] = 0.0f;
        e.params[3] = 0.0f; e.params[4] =  0.35f; e.params[5] = 0.0f;
        e.params[6] = 0.4f; e.params[7] = 0.22f; break;
    case sdf_engine::PrimitiveType::Torus:
        e.params[0] = 0.45f; e.params[1] = 0.18f; break;
    case sdf_engine::PrimitiveType::Link:
        e.params[0] = 0.25f; e.params[1] = 0.3f; e.params[2] = 0.14f; break;
    case sdf_engine::PrimitiveType::HexPrism:
        e.params[0] = 0.45f; e.params[1] = 0.8f; break;
    case sdf_engine::PrimitiveType::Coin:
        e.params[0] = 0.5f; e.params[1] = 0.45f; break;
    case sdf_engine::PrimitiveType::StretchedCylinder:
        e.params[0] = 0.5f; e.params[1] = 0.35f; e.params[2] = 0.7f; break;
    case sdf_engine::PrimitiveType::Bicapsule:
        e.params[0] = 0.35f; e.params[1] = 0.22f; e.params[2] = 0.45f; break;
    case sdf_engine::PrimitiveType::Ellipsoid:
        e.params[0] = 0.9f; e.params[1] = 0.5f; e.params[2] = 0.7f; break;
    case sdf_engine::PrimitiveType::EllipticCylinder:
        e.params[0] = 0.9f; e.params[1] = 0.5f; e.params[2] = 0.8f; e.params[3] = 0.08f; break;
    case sdf_engine::PrimitiveType::TriQuadPrism:
        e.params[0] = 0.45f; e.params[1] = 0.22f; e.params[2] = -0.1f;
        e.params[3] = 0.4f; e.params[4] = 0.7f; e.params[5] = 0.06f; break;
    case sdf_engine::PrimitiveType::Rhombus:
        e.params[0] = 0.9f; e.params[1] = 1.0f; e.params[2] = 0.6f;
        e.params[3] = -0.15f; e.params[4] = 0.08f; break;
    case sdf_engine::PrimitiveType::TubeSeg:
        e.params[0] = 0.45f; e.params[1] = 0.25f; e.params[2] = 0.35f; e.params[3] = 1.15f;
        e.params[4] = 0.25f; e.params[5] = 0.07f; e.params[6] = 0.1f;
        e.params[7] = float(2 | (0 << 2) | (2 << 4) | (1 << 6) | (8 << 8)); break;
    case sdf_engine::PrimitiveType::TubeArc:
        e.params[0] = 0.6f; e.params[1] = 0.75f; e.params[2] = 0.22f; e.params[3] = 0.18f;
        e.params[4] = 1.0f; e.params[5] = 0.22f; e.params[6] = 0.06f;
        e.params[7] = float(1 | (1 << 4) | (1 << 6) | (8 << 8)) + 0.25f; break;
    case sdf_engine::PrimitiveType::PolygonPrism:
        e.params[0] = 0.55f; e.params[1] = 0.35f; e.params[2] = 0.9f;
        e.params[3] = 5.0f; e.params[4] = 0.35f; e.params[5] = 0.06f; e.params[6] = 0.0f; break;
    case sdf_engine::PrimitiveType::ProfileSweep:
        e.params[0] = 0.6f; e.params[1] = 0.5f; e.params[2] = 0.55f; e.params[3] = 0.2f;
        e.params[4] = 0.06f; e.params[5] = 0.3f; e.params[6] = 0.05f; e.params[7] = 0.0f; break;
    case sdf_engine::PrimitiveType::Contour2D:
        e.params[0] = 0.0f; e.params[1] = 0.0f; e.params[2] = 0.6f; e.params[3] = 0.05f;
        e.params[4] = 0.8f; e.params[5] = 0.7f; e.params[6] = 0.0f; e.params[7] = 0.0f; break;
    case sdf_engine::PrimitiveType::TubeCurve:
    default:
        e.params[0] = 0.0f; e.params[1] = 0.0f; e.params[2] = 0.5f; e.params[3] = 0.4f;
        e.params[4] = 0.6f; e.params[5] = 0.0f; e.params[6] = 0.0f; e.params[7] = 0.0f; break;
    }
    return e;
}

} // namespace

TEST_CASE("G5 CPU BrickProgram::select_local matches eval_full bitwise across 10^4 random sequences",
          "[sdf][g5][brick_program]") {
    std::mt19937_64 rng(0x65FA220010000ULL);
    const sdf::Bounds3 brick{{-0.7f, -0.7f, -0.7f}, {0.7f, 0.7f, 0.7f}}; // level 4 brick shifted slightly
    constexpr float kBand = 0.2f; // level 4 band

    const std::array<sdf::Vec3, 4> probes{
        sdf::Vec3(-0.4f, -0.3f, 0.2f),
        sdf::Vec3(0.0f, 0.0f, 0.0f),
        sdf::Vec3(0.45f, 0.35f, -0.25f),
        sdf::Vec3(-0.1f, 0.55f, 0.5f)
    };

    uint64_t eval_count = 0;
    for (uint32_t seq_idx = 0; seq_idx < 10000u; ++seq_idx) {
        std::vector<sdf_engine::Edit> edits;
        std::vector<sdf::BrickInstruction> inst;
        const uint32_t op_count = 4u + static_cast<uint32_t>(seq_idx % 9u);

        unsigned depth = 0;
        for (uint32_t step = 0; step < op_count; ++step) {
            const uint32_t action = static_cast<uint32_t>(rng() % 10u);
            if (action == 0u && depth < 8u && step + 2u < op_count) {
                inst.push_back({sdf::BrickInstructionKind::Begin});
                ++depth;
                continue;
            }
            if (action == 1u && depth > 0u) {
                const auto e = make_random_edit(rng, true, depth - 1u);
                inst.push_back({sdf::BrickInstructionKind::End, 0u, e.op, e.blend, e.blend_radius_k});
                --depth;
                continue;
            }
            const bool local = (rng() % 3u) == 0u;
            const auto e = make_random_edit(rng, local, depth);
            const uint32_t ei = static_cast<uint32_t>(edits.size());
            edits.push_back(e);
            inst.push_back({sdf::BrickInstructionKind::Edit, ei, e.op, e.blend, e.blend_radius_k});
        }
        while (depth > 0u) {
            const auto e = make_random_edit(rng, true, depth - 1u);
            inst.push_back({sdf::BrickInstructionKind::End, 0u, e.op, e.blend, e.blend_radius_k});
            --depth;
        }
        if (edits.empty()) {
            const auto e = make_random_edit(rng, true, 0u);
            edits.push_back(e);
            inst.push_back({sdf::BrickInstructionKind::Edit, 0u, e.op, e.blend, e.blend_radius_k});
        }

        const sdf::BrickProgram prog(edits, inst, kBand, sdf::CullingMode::ConservativeAll);
        const auto local = prog.select_local(brick);
        for (const auto& p : probes) {
            const float v_full = prog.eval_full(p);
            const float v_sel = prog.eval_selected_with_band(local.instructions, local.evaluation_band, p);
            REQUIRE(std::bit_cast<uint32_t>(v_sel) == std::bit_cast<uint32_t>(v_full));
            ++eval_count;
        }
    }
    REQUIRE(eval_count == 40000u);
}
