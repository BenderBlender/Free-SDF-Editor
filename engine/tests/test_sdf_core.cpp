// test_sdf_core.cpp — Basic sanity tests for SDF primitives and operations
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <algorithm>
#include <cmath>
#include "sdf_cpu_api.h"

using namespace sdf;
using Catch::Matchers::WithinAbs;

TEST_CASE("Box SDF inside", "[sdf_core]") {
    Vec3 p_inside(0.5f, 0.5f, 0.5f);
    Vec3 box_half_size(1.0f, 1.0f, 1.0f);
    float dist = box(p_inside, box_half_size);
    REQUIRE(dist < 0.0f);
}

TEST_CASE("Box SDF outside", "[sdf_core]") {
    Vec3 p_outside(2.0f, 0.0f, 0.0f);
    Vec3 box_half_size(1.0f, 1.0f, 1.0f);
    float dist = box(p_outside, box_half_size);
    REQUIRE(dist > 0.0f);
    REQUIRE_THAT(dist, WithinAbs(1.0f, 0.01f));
}

TEST_CASE("Smooth union blending", "[sdf_core]") {
    float d1 = 0.1f;  // distances close enough for k = 0.1
    float d2 = 0.15f;
    float k = 0.1f;
    float result = union_smooth(d1, d2, k);
    REQUIRE(result < d1);  // smooth union should be less than min
    REQUIRE(result > d1 - k);  // but not too much less
}

TEST_CASE("Sphere SDF uses Euclidean distance", "[sdf_core]") {
    REQUIRE_THAT(sphere(Vec3(3.0f, 4.0f, 0.0f), 5.0f), WithinAbs(0.0f, 0.001f));
    REQUIRE_THAT(sphere(Vec3(3.0f, 4.0f, 12.0f), 5.0f), WithinAbs(8.0f, 0.001f));
}

TEST_CASE("Smooth subtraction handles zero and positive smoothing widths", "[sdf_core]") {
    // Нулевая ширина совпадает с обычной разностью SDF.
    REQUIRE_THAT(subtract_smooth(-3.0f, -8.0f, 0.0f), WithinAbs(8.0f, 0.001f));
    REQUIRE_THAT(subtract_smooth(-3.0f, 9.0f, 0.0f), WithinAbs(-3.0f, 0.001f));
    // При k=4 середина перехода равна -1.
    REQUIRE_THAT(subtract_smooth(-2.0f, 2.0f, 4.0f), WithinAbs(-1.0f, 0.001f));
}

TEST_CASE("Zero-width smooth union and intersection are finite min and max", "[sdf_core]") {
    const float values[][2] = {{-3.0f, 9.0f}, {9.0f, -3.0f}, {2.0f, 2.0f}, {-2.0f, -2.0f}};
    for (const auto& pair : values) {
        const float d1 = pair[0];
        const float d2 = pair[1];
        const float united = union_smooth(d1, d2, 0.0f);
        const float intersected = intersect_smooth(d1, d2, 0.0f);
        REQUIRE(std::isfinite(united));
        REQUIRE(std::isfinite(intersected));
        REQUIRE_THAT(united, WithinAbs(std::min(d1, d2), 0.001f));
        REQUIRE_THAT(intersected, WithinAbs(std::max(d1, d2), 0.001f));
    }
}
