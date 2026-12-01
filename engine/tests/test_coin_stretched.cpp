#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <array>
#include <cmath>

#include "sdf_cpu_api.h"
#include "sdf_test_helpers.h"

using Catch::Matchers::WithinAbs;

namespace {
constexpr float kTolerance = 2.0e-5f;

} // вспомогательные параметры тестов

TEST_CASE("Coin keeps the requested outer dimensions and round bevel", "[sdf][coin]") {
    constexpr float radius = 6.0f;
    constexpr float half_height = 1.5f;
    const auto coin = [=](sdf::Vec3 p) {
        return sdf::coin_z(p, radius, half_height);
    };

    REQUIRE_THAT(coin(sdf::Vec3(0.0f, 0.0f, 0.0f)),
                 WithinAbs(-half_height, kTolerance));
    REQUIRE_THAT(coin(sdf::Vec3(radius, 0.0f, 0.0f)), WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(coin(sdf::Vec3(0.0f, 0.0f, half_height)),
                 WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(coin(sdf::Vec3(0.0f, 0.0f, -half_height)),
                 WithinAbs(0.0f, kTolerance));

    const float bevel = half_height / std::sqrt(2.0f);
    REQUIRE_THAT(coin(sdf::Vec3(radius - half_height + bevel, 0.0f, bevel)),
                 WithinAbs(0.0f, kTolerance));
}

TEST_CASE("Coin limits include a planar disk, sphere and vertical capsule", "[sdf][coin]") {
    constexpr float radius = 2.0f;
    REQUIRE_THAT(sdf::coin_z(sdf::Vec3(0.0f, 0.0f, 0.0f), radius, 0.0f),
                 WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(sdf::coin_z(sdf::Vec3(radius, 0.0f, 0.0f), radius, 0.0f),
                 WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(sdf::coin_z(sdf::Vec3(radius + 1.0f, 0.0f, 0.0f), radius, 0.0f),
                 WithinAbs(1.0f, kTolerance));
    REQUIRE_THAT(sdf::coin_z(sdf::Vec3(0.0f, 0.0f, 2.0f), radius, 0.0f),
                 WithinAbs(2.0f, kTolerance));

    const std::array<sdf::Vec3, 5> sphere_points = {{
        sdf::Vec3(0.0f, 0.0f, 0.0f), sdf::Vec3(2.0f, 0.0f, 0.0f),
        sdf::Vec3(0.0f, 1.0f, 1.0f), sdf::Vec3(2.5f, -1.0f, 0.5f),
        sdf::Vec3(-3.0f, 0.0f, 2.0f),
    }};
    for (const sdf::Vec3 p : sphere_points) {
        REQUIRE_THAT(sdf::coin_z(p, radius, radius),
                     WithinAbs(sdf::sphere(p, radius), kTolerance));
    }

    constexpr float tall_half_height = 3.0f;
    REQUIRE_THAT(sdf::coin_z(sdf::Vec3(0.0f, 0.0f, 0.0f), radius, tall_half_height),
                 WithinAbs(-radius, kTolerance));
    REQUIRE_THAT(sdf::coin_z(sdf::Vec3(radius, 0.0f, 0.0f), radius, tall_half_height),
                 WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(sdf::coin_z(sdf::Vec3(0.0f, 0.0f, tall_half_height), radius,
                             tall_half_height),
                 WithinAbs(0.0f, kTolerance));
    REQUIRE(std::isfinite(sdf::coin_z(sdf::Vec3(0.5f, -0.5f, 1.0f), 0.0f, 2.0f)));
    REQUIRE(std::isfinite(sdf::coin_z(sdf::Vec3(0.5f, -0.5f, 1.0f), 0.0f, 0.0f)));
}

TEST_CASE("Stretched cylinder has stadium bounds, straight and round sections",
          "[sdf][stretched_cylinder]") {
    constexpr float half_length = 7.0f;
    constexpr float radius = 3.0f;
    constexpr float half_height = 2.5f;
    const auto shape = [=](sdf::Vec3 p) {
        return sdf::stretched_cylinder_z(p, half_length, radius, half_height);
    };

    REQUIRE_THAT(shape(sdf::Vec3(0.0f, 0.0f, 0.0f)),
                 WithinAbs(-half_height, kTolerance));
    REQUIRE_THAT(shape(sdf::Vec3(7.0f, 0.0f, 0.0f)), WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(shape(sdf::Vec3(-7.0f, 0.0f, 0.0f)), WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(shape(sdf::Vec3(0.0f, 3.0f, 0.0f)), WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(shape(sdf::Vec3(0.0f, -3.0f, 0.0f)), WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(shape(sdf::Vec3(0.0f, 0.0f, 2.5f)), WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(shape(sdf::Vec3(0.0f, 0.0f, -2.5f)), WithinAbs(0.0f, kTolerance));

    REQUIRE_THAT(shape(sdf::Vec3(4.0f, 3.0f, 0.0f)), WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(shape(sdf::Vec3(7.0f, 0.0f, 0.0f)), WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(shape(sdf::Vec3(4.0f, 0.0f, 0.0f)),
                 WithinAbs(-half_height, kTolerance));
    REQUIRE_THAT(shape(sdf::Vec3(4.0f, 2.0f, 0.0f)), WithinAbs(-1.0f, kTolerance));
    const float arc_angle = 3.0f / std::sqrt(2.0f);
    REQUIRE_THAT(shape(sdf::Vec3(4.0f + arc_angle, arc_angle, 0.0f)),
                 WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(shape(sdf::Vec3(8.0f, 0.0f, 3.5f)),
                 WithinAbs(std::sqrt(2.0f), kTolerance));
    REQUIRE_THAT(shape(sdf::Vec3(0.0f, 4.0f, 3.5f)),
                 WithinAbs(std::sqrt(2.0f), kTolerance));
}

TEST_CASE("Stretched cylinder handles circular and rectangular degeneracies",
          "[sdf][stretched_cylinder]") {
    constexpr float radius = 3.0f;
    constexpr float half_height = 2.5f;
    const std::array<sdf::Vec3, 6> points = {{
        sdf::Vec3(0.0f, 0.0f, 0.0f), sdf::Vec3(3.0f, 0.0f, 0.0f),
        sdf::Vec3(0.0f, 3.0f, 0.0f), sdf::Vec3(0.0f, 0.0f, 2.5f),
        sdf::Vec3(4.0f, 2.0f, -3.0f), sdf::Vec3(-5.0f, 1.0f, 4.0f),
    }};
    for (const sdf::Vec3 p : points) {
        REQUIRE_THAT(sdf::stretched_cylinder_z(p, 2.0f, radius, half_height),
                     WithinAbs(sdf::cylinder(sdf::Vec3(float(p.x), float(p.z), float(p.y)),
                                             radius, half_height), kTolerance));
    }

    REQUIRE_THAT(sdf::stretched_cylinder_z(sdf::Vec3(0.0f, 0.0f, 0.0f),
                                            7.0f, 0.0f, half_height),
                 WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(sdf::stretched_cylinder_z(sdf::Vec3(7.0f, 0.0f, 0.0f),
                                            7.0f, 0.0f, half_height),
                 WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(sdf::stretched_cylinder_z(sdf::Vec3(0.0f, 0.0f, 2.5f),
                                            7.0f, 0.0f, half_height),
                 WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(sdf::stretched_cylinder_z(sdf::Vec3(0.0f, 1.0f, 0.0f),
                                            7.0f, 0.0f, half_height),
                 WithinAbs(1.0f, kTolerance));
    REQUIRE(std::isfinite(sdf::stretched_cylinder_z(sdf::Vec3(1.0f, 2.0f, 3.0f),
                                                      7.0f, 0.0f, 0.0f)));

    REQUIRE(std::isfinite(sdf::stretched_cylinder_z(sdf::Vec3(0.0f, 0.0f, 0.0f),
                                                     0.0f, 0.0f, 0.0f)));
}

TEST_CASE("Coin and stretched cylinder distances satisfy the grid Lipschitz bound",
          "[sdf][coin][stretched_cylinder][lipschitz]") {
    sdf_test::require_grid_lipschitz([](sdf::Vec3 p) {
        return sdf::coin_z(p, 6.0f, 1.5f);
    }, sdf::Vec3(-7.0f, -7.0f, -2.5f), sdf::Vec3(7.0f, 7.0f, 2.5f));

    sdf_test::require_grid_lipschitz([](sdf::Vec3 p) {
        return sdf::stretched_cylinder_z(p, 7.0f, 3.0f, 2.5f);
    }, sdf::Vec3(-8.0f, -4.0f, -3.5f), sdf::Vec3(8.0f, 4.0f, 3.5f));
}
