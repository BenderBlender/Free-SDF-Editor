#include "sdf_bounds.h"
#include "sdf_cpu_api.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <array>
#include <cmath>
#include <iterator>
#include <limits>
#include <stdexcept>

namespace {
using Catch::Matchers::WithinAbs;
using sdf::Vec3;
using sdf_engine::PrimitiveType;
using sdf_engine::Transform;

constexpr float tolerance = 2.0e-4f;

struct Shape {
    PrimitiveType type;
    float params[8];
    sdf::Bounds3 expected;
    std::array<float, 3> surface;
};

constexpr Shape shapes[] = {
    {PrimitiveType::Box, {4, 6, 8}, {{-2, -3, -4}, {2, 3, 4}}, {2, -3, -4}},
    {PrimitiveType::RoundedBox, {4, 6, 8, 1}, {{-2, -3, -4}, {2, 3, 4}}, {0, 0, 4}},
    {PrimitiveType::Cylinder, {3, 8}, {{-3, -4, -3}, {3, 4, 3}}, {0, -4, -3}},
    {PrimitiveType::RoundedCylinder, {3, 8, 1}, {{-3, -4, -3}, {3, 4, 3}}, {3, 0, 0}},
    {PrimitiveType::Cone, {3, 8}, {{-3, 0, -3}, {3, 8, 3}}, {0, 8, 0}},
    {PrimitiveType::RoundedCone, {4, 2, 8, 0}, {{-4, -4, -4}, {4, 4, 4}}, {4, 0, -4}},
    {PrimitiveType::Capsule, {-2, 3, -5, 4, -7, 8, 2},
        {{-4, -9, -7}, {6, 5, 10}}, {6, -7, 8}},
    {PrimitiveType::RoundCone, {-5, 3, -4, 6, -3, 5, 2, 4},
        {{-7, -7, -6}, {10, 5, 9}}, {10, -3, 5}},
    {PrimitiveType::Torus, {7, 2}, {{-9, -2, -9}, {9, 2, 9}}, {0, 2, 7}},
    {PrimitiveType::Link, {5, 4, 1.5f}, {{-5.5f, -10.5f, -1.5f}, {5.5f, 10.5f, 1.5f}}, {0, 10.5f, 0}},
    {PrimitiveType::HexPrism, {3, 8}, {{-3.4641016f, -3, -4}, {3.4641016f, 3, 4}}, {3.4641016f, 0, 0}},
    {PrimitiveType::Coin, {5, 2}, {{-5, -5, -1}, {5, 5, 1}}, {5, 0, 0}},
    {PrimitiveType::StretchedCylinder, {14, 3, 8}, {{-7, -3, -4}, {7, 3, 4}}, {7, 0, 4}},
    {PrimitiveType::Bicapsule, {2, 4, 7}, {{-4, -4, -2}, {4, 4, 11}}, {0, 0, 11}},
    {PrimitiveType::Ellipsoid, {8, 4, 6}, {{-4, -2, -3}, {4, 2, 3}}, {4, 0, 0}},
    {PrimitiveType::EllipticCylinder, {8, 4, 6, 1}, {{-4, -2, -3}, {4, 2, 3}}, {4, 0, 0}},
    {PrimitiveType::TriQuadPrism, {5, 2, 1, 4, 6, 1}, {{-6, -5, -4}, {6, 5, 4}}, {0, -5, 0}},
    {PrimitiveType::Rhombus, {10, 12, 8, 2, 1}, {{-5, -6, -4}, {5, 6, 4}}, {0, 0, 4}},
    {PrimitiveType::TubeSeg, {5, 2, 4, 1, 2, 0.5f, 0, 2114}, {{-4, -4, -7}, {4, 4, 5}}, {0, 0, -7}},
    {PrimitiveType::TubeArc, {6, 1.0f, 2, 2, 1, 3, 0.5f, 2129},
        {{1.2418138f, -2, -7.0488259f}, {8, 2, 7.0488259f}}, {8, 0, 0}},
    {PrimitiveType::PolygonPrism, {8, 4, 12, 5, 0.4f, 0.0f, 0, 0},
        {{-8, -8, -6}, {8, 8, 6}}, {0, 8, -6}},
    {PrimitiveType::ProfileSweep, {6, 5, 4, 2, 0, 0, 0, 0},
        {{-6, -5, -4}, {6, 5, 4}}, {5, 4, 0}},
    {PrimitiveType::Contour2D, {0, 0, 8, 1, 10, 6, 0, 0},
        {{-6, -4, -4}, {6, 4, 4}}, {6, 0, 0}},
    {PrimitiveType::TubeCurve, {0, 0, 4, 3, 5, 0, 0, 0},
        {{-4, -3, -5}, {4, 3, 5}}, {4, 0, 0}},
    {PrimitiveType::Gear, {8.0f, 6.0f, 2.25f, 0.35f, 0.0f, 0.0f, 2.0f, 12.0f},
        {{-9.0f, -9.0f, -3.0f}, {9.0f, 9.0f, 3.0f}}, {9.0f, 0.0f, 0.0f}},
};
static_assert(std::size(shapes) == static_cast<unsigned>(PrimitiveType::COUNT));

void require_bounds(const sdf::Bounds3& actual, const sdf::Bounds3& expected,
                    float margin = tolerance) {
    for (int axis = 0; axis < 3; ++axis) {
        CAPTURE(axis);
        REQUIRE_THAT(actual.lower[axis], WithinAbs(expected.lower[axis], margin));
        REQUIRE_THAT(actual.upper[axis], WithinAbs(expected.upper[axis], margin));
    }
}

void require_contains(const sdf::Bounds3& bounds, const std::array<float, 3>& point) {
    for (int axis = 0; axis < 3; ++axis) {
        CAPTURE(axis, point[axis], bounds.lower[axis], bounds.upper[axis]);
        REQUIRE(point[axis] >= bounds.lower[axis]);
        REQUIRE(point[axis] <= bounds.upper[axis]);
    }
}
} // namespace

TEST_CASE("Primitive bounds cover surface landmarks for all public types", "[bounds]") {
    for (const auto& shape : shapes) {
        CAPTURE(static_cast<unsigned>(shape.type));
        const auto bounds = sdf::primitive_bounds(shape.type, Transform{}, shape.params);
        require_bounds(bounds, shape.expected);
        const auto& p = shape.surface;
        REQUIRE_THAT(sdf::eval_primitive(shape.type, Vec3(p[0], p[1], p[2]), shape.params),
                     WithinAbs(0.0f, tolerance));
        require_contains(bounds, p);
    }
}

TEST_CASE("Primitive bounds retain planar, short, nested and coincident shapes", "[bounds]") {
    constexpr Shape degenerate[] = {
        {PrimitiveType::Cone, {3, 0}, {{-3, 0, -3}, {3, 0, 3}}, {3, 0, 0}},
        {PrimitiveType::RoundedCone, {2, 5, 0, 1}, {{-5, -5, 0}, {5, 5, 0}}, {5, 0, 0}},
        {PrimitiveType::Capsule, {-3, 2, -1, -3, 2, -1, 0}, {{-3, 2, -1}, {-3, 2, -1}}, {-3, 2, -1}},
        {PrimitiveType::RoundCone, {-2, 1, 3, 0, 1, 3, 5, 1},
            {{-7, -4, -2}, {3, 6, 8}}, {-7, 1, 3}},
        {PrimitiveType::Coin, {5, 0}, {{-5, -5, 0}, {5, 5, 0}}, {5, 0, 0}},
        {PrimitiveType::StretchedCylinder, {2, 3, 8}, {{-3, -3, -4}, {3, 3, 4}}, {3, 0, 4}},
        {PrimitiveType::Bicapsule, {2, 4, 0}, {{-4, -4, -4}, {4, 4, 4}}, {0, 0, -4}},
    };
    for (const auto& shape : degenerate) {
        CAPTURE(static_cast<unsigned>(shape.type));
        const auto bounds = sdf::primitive_bounds(shape.type, Transform{}, shape.params);
        require_bounds(bounds, shape.expected);
        const auto& p = shape.surface;
        REQUIRE_THAT(sdf::eval_primitive(shape.type, Vec3(p[0], p[1], p[2]), shape.params),
                     WithinAbs(0.0f, tolerance));
        require_contains(bounds, p);
    }
}

TEST_CASE("Primitive bounds transform an asymmetric cone far from the origin", "[bounds]") {
    constexpr float params[8] = {3, 8};
    constexpr float s = 0.70710678118f;
    const auto pose = sdf::make_transform(Vec3(100000, -200000, 300000),
                                         hlslpp::float4(0, 0, s, s), 4);
    // Поворот на +90° вокруг Z меняет рост конуса вдоль +Y на рост вдоль -X.
    const auto bounds = sdf::primitive_bounds(PrimitiveType::Cone, pose, params);
    require_bounds(bounds, {{99968, -200012, 299988}, {100000, -199988, 300012}}, 0.25f);
    require_contains(bounds, {99968, -200000, 300000});
    require_contains(bounds, {100000, -199988, 300000});
}

TEST_CASE("Rotated bounds contain interior and surface samples of the CPU field", "[bounds]") {
    constexpr float cos45 = 0.70710678118f;
    const auto pose = sdf::make_transform(Vec3(9, -5, 12),
                                         hlslpp::float4(0, 0.38268343236f, 0, 0.92387953251f), 2);
    for (const auto type : {PrimitiveType::Cone, PrimitiveType::Bicapsule}) {
        const float cone[8] = {3, 8};
        const float bicapsule[8] = {2, 4, 7};
        const float* params = type == PrimitiveType::Cone ? cone : bicapsule;
        const auto bounds = sdf::primitive_bounds(type, pose, params);
        int checked = 0;
        int surface = 0;
        for (int x = -4; x <= 4; ++x) {
            for (int y = -4; y <= 8; ++y) {
                for (int z = -4; z <= 11; ++z) {
                    // Прямое преобразование сетки независимо от матрицы обратного поворота.
                    const std::array<float, 3> point = {
                        9 + 2 * cos45 * (x + z), -5.0f + 2 * y, 12 + 2 * cos45 * (z - x)};
                    const float distance = sdf::eval_primitive_world(type,
                        Vec3(point[0], point[1], point[2]), pose, params);
                    REQUIRE(std::isfinite(distance));
                    if (distance <= tolerance) {
                        CAPTURE(static_cast<unsigned>(type), x, y, z, distance);
                        require_contains(bounds, point);
                        ++checked;
                        if (std::abs(distance) <= tolerance) ++surface;
                    }
                }
            }
        }
        REQUIRE(checked > 10);
        REQUIRE(surface > 2);
    }
}

TEST_CASE("Primitive bounds reject unknown IDs and invalid geometry parameters", "[bounds]") {
    float params[8] = {3, 8};
    const Transform pose{};
    REQUIRE_THROWS_AS(sdf::primitive_bounds(PrimitiveType::COUNT, pose, params),
                      std::invalid_argument);
    params[0] = std::numeric_limits<float>::quiet_NaN();
    REQUIRE_THROWS_AS(sdf::primitive_bounds(PrimitiveType::Cone, pose, params),
                      std::invalid_argument);
    params[0] = -1;
    REQUIRE_THROWS_AS(sdf::primitive_bounds(PrimitiveType::Cone, pose, params),
                      std::invalid_argument);

    float capsule[8] = {-2, 3, -5, 4, -7, 8, 2};
    REQUIRE_NOTHROW(sdf::primitive_bounds(PrimitiveType::Capsule, pose, capsule));
    capsule[6] = -1;
    REQUIRE_THROWS_AS(sdf::primitive_bounds(PrimitiveType::Capsule, pose, capsule),
                      std::invalid_argument);
    capsule[6] = 2;
    capsule[3] = std::numeric_limits<float>::quiet_NaN();
    REQUIRE_THROWS_AS(sdf::primitive_bounds(PrimitiveType::Capsule, pose, capsule),
                      std::invalid_argument);
}

TEST_CASE("World bounds round outward even when the origin absorbs the entire extent", "[bounds]") {
    constexpr float box[8] = {2, 2, 2};
    constexpr float origin = 1.0e30f;
    const auto identity = hlslpp::float4(0, 0, 0, 1);
    const auto pose = sdf::make_transform(Vec3(origin, -origin, 0), identity, 1);
    const auto bounds = sdf::primitive_bounds(PrimitiveType::Box, pose, box);
    REQUIRE(bounds.lower[0] < origin);
    REQUIRE(bounds.upper[0] > origin);
    REQUIRE(bounds.lower[1] < -origin);
    REQUIRE(bounds.upper[1] > -origin);
    const auto edge = sdf::make_transform(Vec3(std::numeric_limits<float>::max(), 0, 0), identity, 1);
    REQUIRE_THROWS_AS(sdf::primitive_bounds(PrimitiveType::Box, edge, box), std::overflow_error);
}

TEST_CASE("Rhombus, TubeSeg, and TubeArc preserve 1-Lipschitz gradient and seamless G1 joins", "[sdf][lipschitz]") {
    constexpr float eps = 0.02f;
    const auto check_grad = [&](PrimitiveType type, const float p[8], float half_extent) {
        CAPTURE(static_cast<unsigned>(type));
        for (int ix = -4; ix <= 4; ++ix) {
            for (int iy = -3; iy <= 3; ++iy) {
                for (int iz = -4; iz <= 4; ++iz) {
                    const float x = float(ix) * (half_extent / 4.0f);
                    const float y = float(iy) * (half_extent / 3.0f);
                    const float z = float(iz) * (half_extent / 4.0f);
                    const float dfdx = (sdf::eval_primitive(type, Vec3(x + eps, y, z), p) -
                                        sdf::eval_primitive(type, Vec3(x - eps, y, z), p)) / (2.0f * eps);
                    const float dfdy = (sdf::eval_primitive(type, Vec3(x, y + eps, z), p) -
                                        sdf::eval_primitive(type, Vec3(x, y - eps, z), p)) / (2.0f * eps);
                    const float dfdz = (sdf::eval_primitive(type, Vec3(x, y, z + eps), p) -
                                        sdf::eval_primitive(type, Vec3(x, y, z - eps), p)) / (2.0f * eps);
                    const float g = std::sqrt(dfdx * dfdx + dfdy * dfdy + dfdz * dfdz);
                    REQUIRE(std::isfinite(g));
                    REQUIRE(g <= 1.005f);
                }
            }
        }
    };

    const float rhombus[8] = {10, 14, 6, 3.5f, 1.2f, 0, 0, 0};
    check_grad(PrimitiveType::Rhombus, rhombus, 9.0f);

    // Corrugated tapered TubeSeg with CoreSphere + Flat ends and BellowsTrap / SharpFin
    const float tube_bellows[8] = {8, 2.5f, 3.5f, 1.25f, 3.0f, 0.7f, 0.5f, float(2 | (1 << 2) | (2 << 4) | (1 << 6) | (8 << 8))};
    check_grad(PrimitiveType::TubeSeg, tube_bellows, 11.0f);

    const float tube_fin[8] = {8, 3.0f, 3.0f, 1.0f, 2.5f, 0.8f, 0.0f, float(3 | (0 << 2) | (2 << 4) | (2 << 6) | (6 << 8))};
    check_grad(PrimitiveType::TubeSeg, tube_fin, 11.0f);

    // Corrugated TubeArc with R >= 1.8 * r_max
    const float arc_corr[8] = {7.5f, 1.1f, 2.5f, 2.0f, 1.0f, 2.5f, 0.5f, float(1 | (1 << 4) | (1 << 6) | (8 << 8)) + 0.25f};
    check_grad(PrimitiveType::TubeArc, arc_corr, 10.0f);

    // Check continuity across a Flat G1 join between TubeSeg and TubeArc (no crevice, continuous distance & phase)
    const float R = 8.0f, r = 2.0f, P = 2.5f, A = 0.5f;
    const float seg_len = 5.0f; // full_len = 10 -> 4 periods exact
    const float seg_p[8] = {seg_len, r, r, 1.0f, P, A, 0.0f, float(2 | (1 << 4) | (1 << 6) | (8 << 8))};
    const float arc_theta_h = 0.78539816f; // pi/4 -> L_arc = 8 * pi/2 = 12.56637
    const float phase_join = std::fmod(2.0f * seg_len, P) / P;
    const float arc_p[8] = {R, arc_theta_h, r, r, 1.0f, P, A, float(2 | (1 << 4) | (1 << 6) | (8 << 8)) + phase_join};
    const float c = std::cos(arc_theta_h), s = std::sin(arc_theta_h);
    // Join plane: TubeSeg at z = +seg_len touches TubeArc at theta = -arc_theta_h (point (R*c, 0, -R*s), tangent (s, 0, c))
    // Local point on TubeSeg at (rx, ry, +seg_len) corresponds to TubeArc at ((R+rx)*c, ry, -(R+rx)*s).
    for (float off : {0.0f, 0.5f, 1.5f, 2.5f}) {
        const float d_seg = sdf::eval_primitive(PrimitiveType::TubeSeg, Vec3(off, 0.2f, seg_len), seg_p);
        const float d_arc = sdf::eval_primitive(PrimitiveType::TubeArc, Vec3((R + off) * c, 0.2f, -(R + off) * s), arc_p);
        REQUIRE_THAT(d_arc, WithinAbs(d_seg, 0.02f));
    }

    // P-033.2: PolygonPrism (Star + Cone + Torus), ProfileSweep (ChamferRect + TriQuad + Rhombus), Superellipsoid, EllipticCone
    const float poly_star_cone[8] = {8.0f, 2.5f, 12.0f, 5.0f, 0.45f, 0.6f, 0.0f, 0.0f};
    check_grad(PrimitiveType::PolygonPrism, poly_star_cone, 10.0f);
    const float poly_torus[8] = {2.5f, 2.5f, 6.0f, 5.0f, 0.35f, 0.3f, 2.0f, 0.0f};
    check_grad(PrimitiveType::PolygonPrism, poly_torus, 10.0f);

    const float ps_chamfer_cone[8] = {6.0f, 5.0f, 5.0f, 2.0f, 0.4f, 0.45f, 0.6f, 0.0f};
    check_grad(PrimitiveType::ProfileSweep, ps_chamfer_cone, 9.0f);
    const float ps_tri_torus[8] = {2.2f, 0.5f, 0.4f, 2.0f, 6.0f, 0.25f, 0.0f, 6.0f};
    check_grad(PrimitiveType::ProfileSweep, ps_tri_torus, 9.5f);
    const float ps_rhomb_rev[8] = {3.0f, 4.0f, 4.0f, 1.5f, 0.4f, 0.0f, 0.0f, 9.0f};
    check_grad(PrimitiveType::ProfileSweep, ps_rhomb_rev, 9.0f);

    const float super_259[8] = {12.0f, 8.0f, 10.0f, 2.59f, 0, 0, 0, 0};
    check_grad(PrimitiveType::Ellipsoid, super_259, 9.0f);
    const float super_45[8] = {10.0f, 10.0f, 10.0f, 4.5f, 0, 0, 0, 0};
    check_grad(PrimitiveType::Ellipsoid, super_45, 9.0f);
    const float super_07[8] = {10.0f, 10.0f, 10.0f, 0.7f, 0, 0, 0, 0};
    check_grad(PrimitiveType::Ellipsoid, super_07, 9.0f);
    const float ellip_cone[8] = {12.0f, 7.0f, 10.0f, 0.4f, 0.68f, 0, 0, 0};
    check_grad(PrimitiveType::EllipticCylinder, ellip_cone, 9.0f);
}
