#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <array>
#include <cmath>
#include "sdf_core_cpu.h"

using Catch::Matchers::WithinAbs;

namespace {
constexpr float kTolerance = 1.0e-5f;
constexpr float kLipschitzEpsilon = 1.0e-5f;

float point_distance(float3 a, float3 b) {
    const float dx = float(a.x) - float(b.x);
    const float dy = float(a.y) - float(b.y);
    const float dz = float(a.z) - float(b.z);
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

template <typename DistanceFunction, std::size_t N>
void require_lipschitz(const std::array<float3, N>& points, DistanceFunction distance) {
    for (std::size_t i = 0; i < N; ++i) {
        for (std::size_t j = i + 1; j < N; ++j) {
            const float lhs = std::abs(distance(points[i]) - distance(points[j]));
            const float rhs = point_distance(points[i], points[j]) + kLipschitzEpsilon;
            CAPTURE(i, j, lhs, rhs);
            REQUIRE(lhs <= rhs);
        }
    }
}

const std::array<float3, 10> kLipschitzPoints = {{
    float3(0.0f, 0.0f, 0.0f),
    float3(2.0f, 1.0f, -1.0f),
    float3(-3.5f, 0.5f, 1.25f),
    float3(4.5f, -3.5f, 2.5f),
    float3(5.0f, 0.0f, 0.0f),
    float3(0.0f, 4.0f, 0.0f),
    float3(5.0f, 4.0f, 0.0f),
    float3(-6.0f, -5.0f, 4.0f),
    float3(1.0f, -2.0f, 3.0f),
    float3(-1.0f, 2.0f, -3.0f),
}};
} // namespace

TEST_CASE("Rounded box uses outer dimensions and radius", "[sdf_core][rounded_shapes]") {
    const float3 half_extents(5.0f, 4.0f, 3.0f);

    REQUIRE_THAT(sdf_rounded_box(float3(0.0f, 0.0f, 0.0f), half_extents, 1.0f),
                 WithinAbs(-3.0f, kTolerance));
    REQUIRE_THAT(sdf_rounded_box(float3(5.0f, 0.0f, 0.0f), half_extents, 1.0f),
                 WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(sdf_rounded_box(float3(5.0f, 4.0f, 3.0f), half_extents, 1.0f),
                 WithinAbs(std::sqrt(3.0f) - 1.0f, kTolerance));
}

TEST_CASE("Rounded Y cylinder uses outer dimensions and radius", "[sdf_core][rounded_shapes]") {
    constexpr float outer_radius = 5.0f;
    constexpr float outer_half_height = 4.0f;

    REQUIRE_THAT(sdf_rounded_cylinder_y(float3(5.0f, 0.0f, 0.0f), outer_radius,
                                        outer_half_height, 1.0f),
                 WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(sdf_rounded_cylinder_y(float3(0.0f, 4.0f, 0.0f), outer_radius,
                                        outer_half_height, 1.0f),
                 WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(sdf_rounded_cylinder_y(float3(5.0f, 4.0f, 0.0f), outer_radius,
                                        outer_half_height, 1.0f),
                 WithinAbs(std::sqrt(2.0f) - 1.0f, kTolerance));
}

TEST_CASE("Rounded boxes define radius edge cases", "[sdf_core][rounded_shapes]") {
    const float3 half_extents(5.0f, 4.0f, 3.0f);
    const std::array<float3, 6> points = {{
        float3(0.0f, 0.0f, 0.0f),
        float3(5.0f, 0.0f, 0.0f),
        float3(5.0f, 4.0f, 3.0f),
        float3(-2.0f, 1.0f, 2.0f),
        float3(6.0f, -5.0f, 4.0f),
        float3(0.25f, -3.5f, 2.75f),
    }};

    for (const float3 p : points) {
        const float ordinary = sdf_box(p, half_extents);
        REQUIRE_THAT(sdf_rounded_box(p, half_extents, 0.0f), WithinAbs(ordinary, kTolerance));
        REQUIRE_THAT(sdf_rounded_box(p, half_extents, -2.0f),
                     WithinAbs(sdf_rounded_box(p, half_extents, 0.0f), kTolerance));
        REQUIRE_THAT(sdf_rounded_box(p, half_extents, 99.0f),
                     WithinAbs(sdf_rounded_box(p, half_extents, 3.0f), kTolerance));
    }
}

TEST_CASE("Rounded Y cylinders define radius edge cases", "[sdf_core][rounded_shapes]") {
    constexpr float outer_radius = 5.0f;
    constexpr float outer_half_height = 4.0f;
    const std::array<float3, 6> points = {{
        float3(0.0f, 0.0f, 0.0f),
        float3(5.0f, 0.0f, 0.0f),
        float3(0.0f, 4.0f, 0.0f),
        float3(5.0f, 4.0f, 0.0f),
        float3(-3.0f, 1.5f, 2.0f),
        float3(6.0f, -5.0f, -1.0f),
    }};

    for (const float3 p : points) {
        const float ordinary = sdf_capped_cylinder_y(p, outer_radius, outer_half_height);
        REQUIRE_THAT(sdf_rounded_cylinder_y(p, outer_radius, outer_half_height, 0.0f),
                     WithinAbs(ordinary, kTolerance));
        REQUIRE_THAT(sdf_rounded_cylinder_y(p, outer_radius, outer_half_height, -2.0f),
                     WithinAbs(sdf_rounded_cylinder_y(p, outer_radius, outer_half_height, 0.0f),
                               kTolerance));
        REQUIRE_THAT(sdf_rounded_cylinder_y(p, outer_radius, outer_half_height, 99.0f),
                     WithinAbs(sdf_rounded_cylinder_y(p, outer_radius, outer_half_height, 4.0f),
                               kTolerance));
    }
}

TEST_CASE("Rounded shape distances satisfy the 1-Lipschitz bound", "[sdf_core][rounded_shapes]") {
    const float3 half_extents(5.0f, 4.0f, 3.0f);
    require_lipschitz(kLipschitzPoints, [half_extents](float3 p) {
        return sdf_rounded_box(p, half_extents, 1.0f);
    });
    require_lipschitz(kLipschitzPoints, [](float3 p) {
        return sdf_rounded_cylinder_y(p, 5.0f, 4.0f, 1.0f);
    });
}
