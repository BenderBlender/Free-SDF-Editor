#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "../bench/oracle_validator.h"

#include <array>
#include <cmath>

namespace {
OracleEdit edit(OracleShape shape, OracleOp op,
                std::array<float, 3> center, std::array<float, 3> size) {
    OracleEdit e{};
    for (int i = 0; i < 3; ++i) {
        e.center[i] = center[static_cast<std::size_t>(i)];
        e.size[i] = size[static_cast<std::size_t>(i)];
    }
    e.shape = shape;
    e.op = op;
    return e;
}
}

TEST_CASE("First-hit oracle rejects 2.6 mm early front on Box-DifferenceCylinderZ", "[first_hit]") {
    const std::array scene{
        edit(OracleShape::Box, OracleOp::Union, {0, 0, -4.1f}, {10, 10, 1.4f}),
        edit(OracleShape::CylinderZ, OracleOp::Difference, {0, 0, -4.5f}, {8, 1.6f, 0})
    };
    // При x=7.9995 луч проходит внутри резца, остаётся только отрезок [-2.9,-2.7].
    REQUIRE(oracle_reference_depth(scene, 7.9995, 0.0) == Catch::Approx(-2.9).margin(1e-6));
}

TEST_CASE("First-hit oracle returns miss through a full bore", "[first_hit]") {
    const std::array scene{
        edit(OracleShape::Box, OracleOp::Union, {0, 0, 0}, {5, 5, 5}),
        edit(OracleShape::CylinderZ, OracleOp::Difference, {0, 0, 0}, {2, 6, 0})
    };
    REQUIRE(std::isinf(oracle_reference_depth(scene, 0, 0)));
}

TEST_CASE("First-hit oracle distinguishes near-tangent sphere rays", "[first_hit]") {
    const std::array scene{edit(OracleShape::Sphere, OracleOp::Union, {0, 0, 0}, {5, 0, 0})};
    const double x_inside = 4.999;
    const double expected = -std::sqrt(25.0 - x_inside * x_inside);
    REQUIRE(oracle_reference_depth(scene, x_inside, 0) == Catch::Approx(expected).margin(1e-6));
    REQUIRE(std::isinf(oracle_reference_depth(scene, 5.001, 0)));
}

TEST_CASE("First-hit oracle treats exact sphere tangency as a point hit", "[first_hit][tangent]") {
    const std::array scene{edit(OracleShape::Sphere, OracleOp::Union, {0, 0, 0}, {5, 0, 0})};
    // Интервальный oracle считает вырожденный отрезок [0,0] попаданием.
    REQUIRE(oracle_reference_depth(scene, 5.0, 0) == Catch::Approx(0.0));
}

TEST_CASE("First-hit oracle preserves a thin remaining wall after subtraction", "[first_hit]") {
    const std::array scene{
        edit(OracleShape::Box, OracleOp::Union, {0, 0, 0}, {5, 5, 5}),
        edit(OracleShape::Box, OracleOp::Difference, {0, 0, -4.985f}, {5, 5, 0.01f})
    };
    REQUIRE(oracle_reference_depth(scene, 0, 0) == Catch::Approx(-5.0).margin(1e-6));
}

TEST_CASE("First-hit oracle applies ordered Union and Difference edits", "[first_hit][order]") {
    const auto base = edit(OracleShape::Box, OracleOp::Union, {0, 0, 0}, {5, 5, 5});
    const auto cutter = edit(OracleShape::Box, OracleOp::Difference, {0, 0, -3}, {5, 5, 2});
    const auto refill = edit(OracleShape::Box, OracleOp::Union, {0, 0, -3}, {5, 5, 1});
    const std::array difference_then_union{base, cutter, refill};
    const std::array union_then_difference{base, refill, cutter};
    REQUIRE(oracle_reference_depth(difference_then_union, 0, 0) == Catch::Approx(-4.0));
    REQUIRE(oracle_reference_depth(union_then_difference, 0, 0) == Catch::Approx(-1.0));
}
