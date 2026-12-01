#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <array>
#include <cmath>
#include "sdf_core_cpu.h"

using Catch::Matchers::WithinAbs;

namespace {
constexpr float kTolerance = 1.0e-5f;

float point_distance(float3 a, float3 b) {
    const float dx = float(a.x) - float(b.x);
    const float dy = float(a.y) - float(b.y);
    const float dz = float(a.z) - float(b.z);
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

void require_lipschitz_pair(float3 p, float3 q, float3 a, float3 b, float ra, float rb) {
    const float dp = sdf_round_cone(p, a, b, ra, rb);
    const float dq = sdf_round_cone(q, a, b, ra, rb);
    CAPTURE(p.x, p.y, p.z, q.x, q.y, q.z, ra, rb, dp, dq);
    REQUIRE(std::abs(dp - dq) <= point_distance(p, q) + kTolerance);
}

const std::array<float3, 8> kComparisonPoints = {{
    float3(0.0f, 0.0f, 0.0f),
    float3(0.0f, 10.0f, 0.0f),
    float3(0.0f, 5.0f, 0.0f),
    float3(2.0f, 5.0f, 0.0f),
    float3(-3.0f, 7.0f, 1.0f),
    float3(4.0f, -2.0f, 0.0f),
    float3(1.5f, 12.0f, -2.0f),
    float3(-0.5f, 3.0f, 2.5f),
}};
}

TEST_CASE("Round cone has the expected poles, side and interior distance", "[sdf_core][round_cone]") {
    const float3 a(0.0f, 0.0f, 0.0f);
    const float3 b(0.0f, 10.0f, 0.0f);
    const float side_x = 2.0f / std::sqrt(0.96f);

    REQUIRE_THAT(sdf_round_cone(float3(0.0f, -3.0f, 0.0f), a, b, 3.0f, 1.0f),
                 WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(sdf_round_cone(float3(0.0f, 11.0f, 0.0f), a, b, 3.0f, 1.0f),
                 WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(sdf_round_cone(float3(side_x, 5.0f, 0.0f), a, b, 3.0f, 1.0f),
                 WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(sdf_round_cone(float3(0.0f, 5.0f, 0.0f), a, b, 3.0f, 1.0f),
                 WithinAbs(-2.0f, kTolerance));
}

TEST_CASE("Reversing round cone endpoints and radii preserves the shape", "[sdf_core][round_cone]") {
    const float3 a(0.0f, 0.0f, 0.0f);
    const float3 b(0.0f, 10.0f, 0.0f);

    for (const float3 p : kComparisonPoints) {
        const float forward = sdf_round_cone(p, a, b, 3.0f, 1.0f);
        const float reversed = sdf_round_cone(p, b, a, 1.0f, 3.0f);
        CAPTURE(p.x, p.y, p.z, forward, reversed);
        REQUIRE_THAT(forward, WithinAbs(reversed, kTolerance));
    }
}

TEST_CASE("Equal-radius round cone matches a capsule", "[sdf_core][round_cone]") {
    const float3 a(-1.0f, 2.0f, 0.5f);
    const float3 b(3.0f, 8.0f, -2.0f);
    constexpr float radius = 2.25f;
    const std::array<float3, 7> points = {{
        float3(-1.0f, 2.0f, 0.5f),
        float3(3.0f, 8.0f, -2.0f),
        float3(1.0f, 5.0f, -0.75f),
        float3(1.0f, 5.0f, 2.0f),
        float3(-4.0f, 4.0f, 1.0f),
        float3(4.0f, 10.0f, -3.0f),
        float3(2.0f, 4.0f, -5.0f),
    }};

    for (const float3 p : points) {
        REQUIRE_THAT(sdf_round_cone(p, a, b, radius, radius),
                     WithinAbs(sdf_capsule(p, a, b, radius), kTolerance));
    }
}

TEST_CASE("Contained round cones match the larger endpoint sphere in either order", "[sdf_core][round_cone]") {
    const float3 center(1.0f, -2.0f, 3.0f);
    const float3 shorter_end(1.0f, 1.0f, 3.0f);
    const std::array<float3, 6> points = {{
        float3(1.0f, -2.0f, 3.0f),
        float3(7.0f, -2.0f, 3.0f),
        float3(1.0f, -8.0f, 3.0f),
        float3(4.0f, 0.0f, 6.0f),
        float3(-1.5f, 2.0f, -0.5f),
        float3(1.0f, -2.0f, 10.0f),
    }};

    for (const float3 p : points) {
        const float larger_sphere = sdf_sphere(p - center, 6.0f);
        REQUIRE_THAT(sdf_round_cone(p, center, shorter_end, 6.0f, 1.0f),
                     WithinAbs(larger_sphere, kTolerance));
        REQUIRE_THAT(sdf_round_cone(p, shorter_end, center, 1.0f, 6.0f),
                     WithinAbs(larger_sphere, kTolerance));
    }

    const float3 tangent_end(1.0f, 3.0f, 3.0f);
    for (const float3 p : points) {
        const float larger_sphere = sdf_sphere(p - center, 6.0f);
        REQUIRE_THAT(sdf_round_cone(p, center, tangent_end, 6.0f, 1.0f),
                     WithinAbs(larger_sphere, kTolerance));
        REQUIRE_THAT(sdf_round_cone(p, tangent_end, center, 1.0f, 6.0f),
                     WithinAbs(larger_sphere, kTolerance));
    }
}

TEST_CASE("Zero-length round cone matches the larger sphere in either order", "[sdf_core][round_cone]") {
    const float3 center(-2.0f, 1.0f, 4.0f);
    const std::array<float3, 5> points = {{
        float3(-2.0f, 1.0f, 4.0f),
        float3(4.0f, 1.0f, 4.0f),
        float3(-2.0f, -5.0f, 4.0f),
        float3(0.0f, 3.0f, 7.0f),
        float3(-8.0f, 0.0f, 1.0f),
    }};

    for (const float3 p : points) {
        const float larger_sphere = sdf_sphere(p - center, 5.0f);
        REQUIRE_THAT(sdf_round_cone(p, center, center, 5.0f, 2.0f),
                     WithinAbs(larger_sphere, kTolerance));
        REQUIRE_THAT(sdf_round_cone(p, center, center, 2.0f, 5.0f),
                     WithinAbs(larger_sphere, kTolerance));
    }
}

TEST_CASE("Round cone distance satisfies the 1-Lipschitz bound", "[sdf_core][round_cone]") {
    const float3 a(0.0f, 0.0f, 0.0f);
    const float3 b(0.0f, 10.0f, 0.0f);
    for (size_t i = 0; i < kComparisonPoints.size(); ++i)
        for (size_t j = i + 1; j < kComparisonPoints.size(); ++j)
            require_lipschitz_pair(kComparisonPoints[i], kComparisonPoints[j], a, b, 3.0f, 1.0f);
}
