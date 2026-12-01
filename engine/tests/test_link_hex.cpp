#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <array>
#include <cmath>

#include "sdf_cpu_api.h"
#include "sdf_test_helpers.h"

using Catch::Matchers::WithinAbs;

namespace {
constexpr float kTolerance = 2.0e-5f;
constexpr float kLipschitzEpsilon = 2.0e-5f;
constexpr float kPi = 3.14159265358979323846f;

float point_distance(sdf::Vec3 a, sdf::Vec3 b) {
    const float dx = float(a.x) - float(b.x);
    const float dy = float(a.y) - float(b.y);
    const float dz = float(a.z) - float(b.z);
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

template <typename DistanceFunction, std::size_t N>
void require_lipschitz(const std::array<sdf::Vec3, N>& points,
                       DistanceFunction distance) {
    for (std::size_t i = 0; i < N; ++i) {
        for (std::size_t j = i + 1; j < N; ++j) {
            const float lhs = std::abs(distance(points[i]) - distance(points[j]));
            const float rhs = point_distance(points[i], points[j]) + kLipschitzEpsilon;
            CAPTURE(i, j, lhs, rhs);
            REQUIRE(lhs <= rhs);
        }
    }
}

sdf::Vec3 rotate_z(sdf::Vec3 p, float angle) {
    const float c = std::cos(angle);
    const float s = std::sin(angle);
    return sdf::Vec3(c * float(p.x) - s * float(p.y),
                     s * float(p.x) + c * float(p.y), float(p.z));
}

const std::array<sdf::Vec3, 8> kLipschitzPoints = {{
    sdf::Vec3(0.0f, 0.0f, 0.0f),
    sdf::Vec3(3.0f, 0.0f, 0.0f),
    sdf::Vec3(3.0f, 4.0f, 1.0f),
    sdf::Vec3(0.0f, 5.0f, 0.0f),
    sdf::Vec3(0.0f, 8.0f, 0.0f),
    sdf::Vec3(-2.5f, 6.5f, 1.75f),
    sdf::Vec3(4.25f, -2.0f, -1.5f),
    sdf::Vec3(0.5f, 2.0f, 3.0f),
}};
} // пространство имён тестовых вспомогательных функций

TEST_CASE("Link has the expected straight sections and bend", "[sdf][link_hex]") {
    const auto link = [](sdf::Vec3 p) { return sdf::link(p, 4.0f, 3.0f, 1.0f); };

    REQUIRE_THAT(link(sdf::Vec3(0.0f, 0.0f, 0.0f)), WithinAbs(2.0f, kTolerance));
    REQUIRE_THAT(link(sdf::Vec3(3.0f, 0.0f, 0.0f)), WithinAbs(-1.0f, kTolerance));
    REQUIRE_THAT(link(sdf::Vec3(3.0f, 4.0f, 1.0f)), WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(link(sdf::Vec3(0.0f, 5.0f, 0.0f)), WithinAbs(1.0f, kTolerance));
    REQUIRE_THAT(link(sdf::Vec3(0.0f, 7.0f, 0.0f)), WithinAbs(-1.0f, kTolerance));
    REQUIRE_THAT(link(sdf::Vec3(0.0f, 8.0f, 0.0f)), WithinAbs(0.0f, kTolerance));
}

TEST_CASE("Link reduces to a ring without straight sections", "[sdf][link_hex]") {
    constexpr float major_radius = 2.5f;
    constexpr float tube_radius = 0.75f;
    const std::array<sdf::Vec3, 6> points = {{
        sdf::Vec3(0.0f, 0.0f, 0.0f), sdf::Vec3(3.0f, 0.0f, 0.0f),
        sdf::Vec3(0.0f, 2.0f, 0.0f), sdf::Vec3(-1.0f, 2.0f, 1.0f),
        sdf::Vec3(4.0f, -3.0f, 0.5f), sdf::Vec3(1.0f, 0.0f, -2.0f),
    }};
    for (const sdf::Vec3 p : points) {
        const float rho = std::sqrt(float(p.x) * float(p.x) + float(p.y) * float(p.y));
        const float ring = std::sqrt((rho - major_radius) * (rho - major_radius) +
                                     float(p.z) * float(p.z)) - tube_radius;
        REQUIRE_THAT(sdf::link(p, 0.0f, major_radius, tube_radius),
                     WithinAbs(ring, kTolerance));
    }
}

TEST_CASE("Link has reflection and half-turn symmetry and is 1-Lipschitz",
          "[sdf][link_hex]") {
    for (const sdf::Vec3 p : kLipschitzPoints) {
        const float base = sdf::link(p, 4.0f, 3.0f, 1.0f);
        const std::array<sdf::Vec3, 3> symmetric = {{
            sdf::Vec3(-float(p.x), float(p.y), float(p.z)),
            sdf::Vec3(float(p.x), -float(p.y), float(p.z)),
            sdf::Vec3(-float(p.x), -float(p.y), float(p.z)),
        }};
        for (const sdf::Vec3 q : symmetric)
            REQUIRE_THAT(sdf::link(q, 4.0f, 3.0f, 1.0f), WithinAbs(base, kTolerance));
    }
    require_lipschitz(kLipschitzPoints, [](sdf::Vec3 p) {
        return sdf::link(p, 4.0f, 3.0f, 1.0f);
    });
}

TEST_CASE("Thick link and zero bend radius have explicit limiting distances",
          "[sdf][link_hex]") {
    REQUIRE_THAT(sdf::link(sdf::Vec3(0.0f, 0.0f, 0.0f), 4.0f, 3.0f, 5.0f),
                 WithinAbs(-4.0f, kTolerance));
    REQUIRE_THAT(sdf::link(sdf::Vec3(0.0f, 0.0f, 3.0f), 4.0f, 3.0f, 5.0f),
                 WithinAbs(-1.0f, kTolerance));
    REQUIRE_THAT(sdf::link(sdf::Vec3(0.0f, 0.0f, 4.0f), 4.0f, 3.0f, 5.0f),
                 WithinAbs(0.0f, kTolerance));
    // При нулевом радиусе изгиба звено вырождается в капсулу вдоль Y.
    REQUIRE_THAT(sdf::link(sdf::Vec3(0.0f, 3.0f, 0.0f), 2.0f, 0.0f, 0.5f),
                 WithinAbs(0.5f, kTolerance));
}

TEST_CASE("Hexagonal prism has the expected faces and cap", "[sdf][link_hex]") {
    const float apothem = std::sqrt(3.0f);
    const auto hex = [apothem](sdf::Vec3 p) {
        return sdf::hex_prism_z(p, apothem, 2.0f);
    };

    REQUIRE_THAT(hex(sdf::Vec3(0.0f, 0.0f, 0.0f)),
                 WithinAbs(-apothem, kTolerance));
    REQUIRE_THAT(hex(sdf::Vec3(2.0f, 0.0f, 0.0f)), WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(hex(sdf::Vec3(0.0f, apothem, 0.0f)), WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(hex(sdf::Vec3(0.0f, 0.0f, 2.0f)), WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(hex(sdf::Vec3(3.0f, 0.0f, 3.0f)),
                 WithinAbs(std::sqrt(2.0f), kTolerance));

    // Ближайшая точка лежит на наклонной стороне, а не на вертикали через вершину.
    REQUIRE_THAT(hex(sdf::Vec3(2.5f, apothem, 0.0f)),
                 WithinAbs(0.75f * apothem, kTolerance));
}

TEST_CASE("Hexagonal prism preserves sixfold symmetry and face centers", "[sdf][link_hex]") {
    const float apothem = std::sqrt(3.0f);
    const sdf::Vec3 sample(2.5f, 0.7f, 0.8f);
    const float base = sdf::hex_prism_z(sample, apothem, 2.0f);
    for (int step = 1; step < 6; ++step) {
        const sdf::Vec3 rotated = rotate_z(sample, 2.0f * kPi * float(step) / 6.0f);
        REQUIRE_THAT(sdf::hex_prism_z(rotated, apothem, 2.0f),
                     WithinAbs(base, kTolerance));
    }

    for (int face = 0; face < 6; ++face) {
        const sdf::Vec3 center = rotate_z(sdf::Vec3(0.0f, apothem, 0.0f),
                                           kPi / 3.0f * float(face));
        REQUIRE_THAT(sdf::hex_prism_z(center, apothem, 2.0f),
                     WithinAbs(0.0f, kTolerance));
    }

    const std::array<sdf::Vec3, 8> points = {{
        sdf::Vec3(0.0f, 0.0f, 0.0f), sdf::Vec3(2.0f, 0.0f, 0.0f),
        sdf::Vec3(0.0f, apothem, 0.0f), sdf::Vec3(0.0f, 0.0f, 2.0f),
        sdf::Vec3(3.0f, 0.0f, 3.0f), sdf::Vec3(2.5f, apothem, 0.0f),
        sdf::Vec3(-2.8f, 1.1f, -2.4f), sdf::Vec3(0.3f, -2.0f, 1.6f),
    }};
    require_lipschitz(points, [apothem](sdf::Vec3 p) {
        return sdf::hex_prism_z(p, apothem, 2.0f);
    });
}

TEST_CASE("Degenerate link and prism dimensions remain finite", "[sdf][link_hex]") {
    const std::array<sdf::Vec3, 5> points = {{
        sdf::Vec3(0.0f, 0.0f, 0.0f), sdf::Vec3(1.0f, 0.0f, 0.0f),
        sdf::Vec3(0.0f, 2.0f, 1.0f), sdf::Vec3(-1.5f, 0.5f, -0.75f),
        sdf::Vec3(3.0f, -2.0f, 2.5f),
    }};
    for (const sdf::Vec3 p : points) {
        REQUIRE(std::isfinite(sdf::link(p, 0.0f, 2.0f, 0.5f)));
        REQUIRE(std::isfinite(sdf::link(p, 2.0f, 0.0f, 0.5f)));
        REQUIRE(std::isfinite(sdf::link(p, 2.0f, 1.0f, 0.0f)));
        REQUIRE(std::isfinite(sdf::hex_prism_z(p, 0.0f, 2.0f)));
        REQUIRE(std::isfinite(sdf::hex_prism_z(p, 2.0f, 0.0f)));
    }
    REQUIRE_THAT(sdf::link(sdf::Vec3(1.0f, 0.0f, 0.0f), 2.0f, 1.0f, 0.0f),
                 WithinAbs(0.0f, kTolerance));
    REQUIRE_THAT(sdf::hex_prism_z(sdf::Vec3(0.0f, 0.0f, 1.0f), 2.0f, 0.0f),
                 WithinAbs(1.0f, kTolerance));
}

TEST_CASE("Link and hexagonal prism stay 1-Lipschitz across sampled geometry",
          "[sdf][link_hex][lipschitz]") {
    sdf_test::require_grid_lipschitz([](sdf::Vec3 p) {
        return sdf::link(p, 4.0f, 3.0f, 1.0f);
    }, sdf::Vec3(-5.0f, -8.5f, -2.5f), sdf::Vec3(5.0f, 8.5f, 2.5f));

    // При толщине выше радиуса изгиба ближайшая поверхность переходит на шов закрытого отверстия.
    sdf_test::require_grid_lipschitz([](sdf::Vec3 p) {
        return sdf::link(p, 4.0f, 3.0f, 5.0f);
    }, sdf::Vec3(-9.0f, -13.0f, -6.0f), sdf::Vec3(9.0f, 13.0f, 6.0f));

    const float apothem = std::sqrt(3.0f);
    sdf_test::require_grid_lipschitz([apothem](sdf::Vec3 p) {
        return sdf::hex_prism_z(p, apothem, 2.0f);
    }, sdf::Vec3(-3.0f, -3.0f, -3.0f), sdf::Vec3(3.0f, 3.0f, 3.0f));
}
