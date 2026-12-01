#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include "../bench/oracle_validator.h"

#include <array>
#include <cmath>

namespace {

OracleEdit make_edit(OracleShape shape, OracleOp op,
                     std::array<float, 3> center, std::array<float, 3> size) {
    OracleEdit edit{};
    for (int i = 0; i < 3; ++i) {
        edit.center[i] = center[static_cast<std::size_t>(i)];
        edit.size[i] = size[static_cast<std::size_t>(i)];
    }
    edit.shape = shape;
    edit.op = op;
    return edit;
}

} // namespace

TEST_CASE("Oracle reports front-facing recess depth", "[oracle_validator]") {
    const std::array edits{
        make_edit(OracleShape::Box, OracleOp::Union, {0, 0, 0}, {5, 5, 5}),
        make_edit(OracleShape::Box, OracleOp::Difference, {0, 0, -4}, {5, 5, 2})
    };
    REQUIRE(oracle_reference_depth(edits, 0.0, 0.0) == Catch::Approx(-2.0));
}

TEST_CASE("Oracle reports a miss through a cut-through hole", "[oracle_validator]") {
    const std::array edits{
        make_edit(OracleShape::Box, OracleOp::Union, {0, 0, 0}, {5, 5, 5}),
        make_edit(OracleShape::CylinderZ, OracleOp::Difference, {0, 0, 0}, {2, 6, 0})
    };
    REQUIRE(std::isinf(oracle_reference_depth(edits, 0.0, 0.0)));
}

TEST_CASE("Oracle allows union after a difference", "[oracle_validator]") {
    const std::array edits{
        make_edit(OracleShape::Box, OracleOp::Union, {0, 0, 0}, {5, 5, 5}),
        make_edit(OracleShape::Box, OracleOp::Difference, {0, 0, -3}, {5, 5, 2}),
        make_edit(OracleShape::Box, OracleOp::Union, {0, 0, -3}, {5, 5, 1})
    };
    REQUIRE(oracle_reference_depth(edits, 0.0, 0.0) == Catch::Approx(-4.0));
}

TEST_CASE("Oracle computes sphere and cylinder Z intervals", "[oracle_validator]") {
    const std::array sphere_edits{
        make_edit(OracleShape::Sphere, OracleOp::Union, {0, 0, 2}, {5, 0, 0})
    };
    const std::array cylinder_edits{
        make_edit(OracleShape::CylinderZ, OracleOp::Union, {0, 0, 3}, {4, 6, 0})
    };
    REQUIRE(oracle_reference_depth(sphere_edits, 3.0, 4.0) == Catch::Approx(2.0));
    REQUIRE(oracle_reference_depth(cylinder_edits, 0.0, 4.0) == Catch::Approx(-3.0));
    REQUIRE(std::isinf(oracle_reference_depth(cylinder_edits, 3.0, 4.0)));
}

TEST_CASE("Oracle returns infinity for a ray missing all shapes", "[oracle_validator]") {
    const std::array edits{
        make_edit(OracleShape::Box, OracleOp::Union, {0, 0, 0}, {1, 1, 1})
    };
    REQUIRE(std::isinf(oracle_reference_depth(edits, 2.0, 0.0)));
    REQUIRE(std::isinf(oracle_reference_depth(std::span<const OracleEdit>{}, 0.0, 0.0)));
}
