#include "sdf_test_helpers.h"

#include <catch2/matchers/catch_matchers_floating_point.hpp>

using Catch::Matchers::WithinAbs;
using sdf::Vec3;

namespace {
constexpr float kTolerance = 1.0e-5f;

const std::array<Vec3, 6> kSamples = {{
    Vec3(0.0f, 0.0f, 0.0f),
    Vec3(1.0f, 0.5f, 0.4f),
    Vec3(-3.0f, 0.0f, -1.9f),
    Vec3(0.4f, 0.0f, 2.0f),
    Vec3(0.0f, 0.0f, 2.5f),
    Vec3(5.0f, 0.0f, -3.0f),
}};
} // namespace

TEST_CASE("Z frustum preserves cap planes and sloped side with rounding",
          "[sdf_core][frustum]") {
    const Vec3 bottom_edge(3.4f, 0.0f, -2.0f);
    const Vec3 top_edge(0.4f, 0.0f, 2.0f);
    REQUIRE_THAT(sdf::rounded_frustum_z(bottom_edge, 2.0f, 3.4f, 0.4f, 0.0f),
                 WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(sdf::rounded_frustum_z(top_edge, 2.0f, 3.4f, 0.4f, 0.0f),
                 WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(sdf::rounded_frustum_z(Vec3(4.0f, 0.0f, -2.8f), 2.0f, 3.4f, 0.4f, 0.0f),
                 WithinAbs(1.0f, kTolerance));

    for (const float rounding : {0.0f, 0.25f}) {
        CAPTURE(rounding);
        REQUIRE_THAT(sdf::rounded_frustum_z(Vec3(1.9f, 0.0f, 0.0f), 2.0f, 3.4f, 0.4f, rounding),
                     WithinAbs(0.0f, kTolerance));
        REQUIRE_THAT(sdf::rounded_frustum_z(Vec3(2.1f, 0.0f, 0.15f), 2.0f, 3.4f, 0.4f, rounding),
                     WithinAbs(0.25f, kTolerance));
        REQUIRE_THAT(sdf::rounded_frustum_z(Vec3(0.0f, 0.0f, 0.0f), 2.0f, 3.4f, 0.4f, rounding),
                     WithinAbs(-1.52f, kTolerance));
        REQUIRE_THAT(sdf::rounded_frustum_z(Vec3(0.0f, 0.0f, -2.0f), 2.0f, 3.4f, 0.4f, rounding),
                     WithinAbs(0.0f, kTolerance));
        REQUIRE_THAT(sdf::rounded_frustum_z(Vec3(0.0f, 0.0f, 2.0f), 2.0f, 3.4f, 0.4f, rounding),
                     WithinAbs(0.0f, kTolerance));
    }

    // Центр нижней дуги — пересечение плоскостей, сдвинутых внутрь на 0.25.
    REQUIRE_THAT(sdf::rounded_frustum_z(bottom_edge, 2.0f, 3.4f, 0.4f, 0.25f),
                 WithinAbs(std::sqrt(0.5f * 0.5f + 0.25f * 0.25f) - 0.25f, kTolerance));
    REQUIRE_THAT(sdf::rounded_frustum_z(Vec3(3.05f, 0.0f, -1.95f), 2.0f, 3.4f, 0.4f, 0.25f),
                 WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(sdf::rounded_frustum_z(Vec3(3.1f, 0.0f, -1.6f), 2.0f, 3.4f, 0.4f, 0.25f),
                 WithinAbs(0.0f, kTolerance));
}

TEST_CASE("Z frustum clamps rounding and reflects when cap radii exchange",
          "[sdf_core][frustum]") {
    for (const Vec3 p : kSamples) {
        const Vec3 reflected(float(p.x), float(p.y), -float(p.z));
        for (const float rounding : {0.25f, 100.0f}) {
            CAPTURE(p.x, p.y, p.z, rounding);
            REQUIRE_THAT(sdf::rounded_frustum_z(p, 2.0f, 3.4f, 0.4f, rounding),
                         WithinAbs(sdf::rounded_frustum_z(reflected, 2.0f, 0.4f, 3.4f, rounding),
                                   kTolerance));
        }
        // Верхний радиус ядра равен 0.4 - (1.25 - 0.75) * rounding.
        REQUIRE_THAT(sdf::rounded_frustum_z(p, 2.0f, 3.4f, 0.4f, 100.0f),
                     WithinAbs(sdf::rounded_frustum_z(p, 2.0f, 3.4f, 0.4f, 0.8f), kTolerance));
    }
    REQUIRE_THAT(sdf::rounded_frustum_z(Vec3(0.0f, 0.0f, 2.0f), 2.0f, 3.4f, 0.4f, 100.0f),
                 WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(sdf::rounded_frustum_z(Vec3(1.9f, 0.0f, 0.0f), 2.0f, 3.4f, 0.4f, 100.0f),
                 WithinAbs(0.0f, kTolerance));
}

TEST_CASE("Z frustum includes sharp cones, disks and rounded cylinders",
          "[sdf_core][frustum]") {
    for (const Vec3 p : kSamples) {
        CAPTURE(p.x, p.y, p.z);
        REQUIRE_THAT(sdf::rounded_frustum_z(p, 2.0f, 3.4f, 0.0f, 1.0f),
                     WithinAbs(sdf::rounded_frustum_z(p, 2.0f, 3.4f, 0.0f, 0.0f), kTolerance));
        const Vec3 cylinder_y(float(p.x), float(p.z), float(p.y));
        for (const float rounding : {0.0f, 0.25f, 100.0f}) {
            REQUIRE_THAT(sdf::rounded_frustum_z(p, 2.0f, 1.5f, 1.5f, rounding),
                         WithinAbs(sdf::rounded_cylinder(cylinder_y, 1.5f, 2.0f, rounding), kTolerance));
        }
    }
    REQUIRE_THAT(sdf::rounded_frustum_z(Vec3(0.0f, 0.0f, 2.0f), 2.0f, 3.4f, 0.0f, 1.0f),
                 WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(sdf::rounded_frustum_z(Vec3(0.0f, 0.0f, 0.0f), 0.0f, 2.0f, 0.5f, 1.0f),
                 WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(sdf::rounded_frustum_z(Vec3(1.0f, 0.0f, -0.75f), 0.0f, 0.5f, 2.0f, 1.0f),
                 WithinAbs(0.75f, kTolerance));
    REQUIRE_THAT(sdf::rounded_frustum_z(Vec3(2.6f, 0.0f, 0.8f), 0.0f, 2.0f, 0.5f, 1.0f),
                 WithinAbs(1.0f, kTolerance));
}

TEST_CASE("Z bicapsule has endpoint poles and a common tangent side",
          "[sdf_core][bicapsule]") {
    for (const Vec3 p : kSamples) {
        const Vec3 axis_point(0.0f, 0.0f, std::clamp(float(p.z), 0.0f, 2.5f));
        CAPTURE(p.x, p.y, p.z);
        REQUIRE_THAT(sdf::bicapsule_z(p, 1.5f, 1.5f, 2.5f),
                     WithinAbs(sdf::sphere(p - axis_point, 1.5f), kTolerance));
        const Vec3 reflected(float(p.x), float(p.y), 2.5f - float(p.z));
        REQUIRE_THAT(sdf::bicapsule_z(p, 3.0f, 1.5f, 2.5f),
                     WithinAbs(sdf::bicapsule_z(reflected, 1.5f, 3.0f, 2.5f), kTolerance));
    }
    REQUIRE_THAT(sdf::bicapsule_z(Vec3(0.0f, 0.0f, -3.0f), 3.0f, 1.5f, 2.5f),
                 WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(sdf::bicapsule_z(Vec3(0.0f, 0.0f, 4.0f), 3.0f, 1.5f, 2.5f),
                 WithinAbs(0.0f, kTolerance));
    // Нормаль общей касательной (0.8, 0, 0.6) даёт середину между точками касания.
    REQUIRE_THAT(sdf::bicapsule_z(Vec3(1.8f, 0.0f, 2.6f), 3.0f, 1.5f, 2.5f),
                 WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(sdf::bicapsule_z(Vec3(2.0f, 0.0f, 2.75f), 3.0f, 1.5f, 2.5f),
                 WithinAbs(0.25f, kTolerance));
}

TEST_CASE("Z bicapsule becomes the larger sphere for contained or coincident ends",
          "[sdf_core][bicapsule]") {
    for (const float span : {0.0f, 1.0f, 1.5f}) {
        for (const Vec3 p : kSamples) {
            CAPTURE(p.x, p.y, p.z, span);
            const Vec3 endpoint(0.0f, 0.0f, span);
            REQUIRE_THAT(sdf::bicapsule_z(p, 3.0f, 1.5f, span),
                         WithinAbs(sdf::sphere(p, 3.0f), kTolerance));
            REQUIRE_THAT(sdf::bicapsule_z(p, 1.5f, 3.0f, span),
                         WithinAbs(sdf::sphere(p - endpoint, 3.0f), kTolerance));
        }
    }
}

TEST_CASE("Z frustum and bicapsule are 1-Lipschitz on a grid",
          "[sdf_core][frustum][bicapsule]") {
    for (const float rounding : {0.0f, 0.25f, 100.0f}) {
        CAPTURE(rounding);
        sdf_test::require_grid_lipschitz([rounding](Vec3 p) {
            return sdf::rounded_frustum_z(p, 2.0f, 3.4f, 0.4f, rounding);
        }, Vec3(-4.0f, -4.0f, -3.0f), Vec3(4.0f, 4.0f, 3.0f));
    }
    for (const float span : {0.0f, 1.0f, 1.5f, 2.5f}) {
        CAPTURE(span);
        sdf_test::require_grid_lipschitz([span](Vec3 p) {
            return sdf::bicapsule_z(p, 3.0f, 1.5f, span);
        }, Vec3(-4.0f, -4.0f, -4.0f), Vec3(4.0f, 4.0f, 5.0f));
    }
}
