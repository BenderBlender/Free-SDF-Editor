#include <catch2/catch_test_macros.hpp>

#include "../shaders/cell_intersection.hlsli"

#include <array>
#include <bit>
#include <cmath>
#include <limits>

namespace {
std::array<int, 8> diagonal_polynomial(int c0, int c1, int c2, int c3) {
    std::array<int, 8> nodes{};
    for (int z = 0; z < 2; ++z)
        for (int y = 0; y < 2; ++y)
            for (int x = 0; x < 2; ++x)
                nodes[x + 2 * y + 4 * z] = c0 + c1 * x + c2 * x * y + c3 * x * y * z;
    return nodes;
}

std::array<uint, 3> point(float x, float y, float z) {
    return {std::bit_cast<uint>(x), std::bit_cast<uint>(y), std::bit_cast<uint>(z)};
}

CellHit diagonal(const std::array<int, 8>& nodes, bool reverse = false, uint power = 20) {
    const auto a = reverse ? point(1, 1, 1) : point(0, 0, 0);
    const auto b = reverse ? point(0, 0, 0) : point(1, 1, 1);
    return cell_first_hit(nodes.data(), a.data(), b.data(), power);
}

void first_root(const CellHit& hit, double root) {
    REQUIRE(hit.status == 1);
    REQUIRE(hit.lo <= root);
    REQUIRE(hit.hi >= root);
    REQUIRE(hit.hi - hit.lo <= 0x1p-20);
    REQUIRE(hit.visited <= 1024);
    REQUIRE(hit.depth <= 48);
}
}

TEST_CASE("Cell directed arithmetic preserves exact dyadic values and outward rounding", "[cell_intersection][interval]") {
    const CellInterval exact = cell_bound_add(0.25, -0.25);
    REQUIRE(exact.lo == 0);
    REQUIRE(exact.hi == 0);

    const CellInterval tiny_positive = cell_bound_add(1.0, 0x1p-54);
    REQUIRE(tiny_positive.lo == 1.0);
    REQUIRE(tiny_positive.hi == std::nextafter(1.0, 2.0));
    const CellInterval tiny_negative = cell_bound_add(1.0, -0x1p-54);
    REQUIRE(tiny_negative.lo == std::nextafter(1.0, 0.0));
    REQUIRE(tiny_negative.hi == 1.0);

    // (1+2^-27)(1-2^-27) = 1-2^-54: остаток произведения отрицателен.
    const CellInterval product = cell_bound_mul(1.0 + 0x1p-27, 1.0 - 0x1p-27);
    REQUIRE(product.lo == std::nextafter(1.0, 0.0));
    REQUIRE(product.hi == 1.0);
    const CellInterval dyadic_product = cell_bound_mul(3.0, 0.125);
    REQUIRE(dyadic_product.lo == 0.375);
    REQUIRE(dyadic_product.hi == 0.375);

    REQUIRE(cell_next_up(-1.0) == std::nextafter(-1.0, 0.0));
    REQUIRE(cell_next_down(-1.0) == std::nextafter(-1.0, -2.0));
    REQUIRE(cell_next_up(0.0) == std::numeric_limits<double>::denorm_min());
}

TEST_CASE("Cell raw binary32 decoder retains subnormal coordinates", "[cell_intersection][bits]") {
    const auto smallest = cell_coordinate(1);
    REQUIRE(smallest.valid == 1);
    REQUIRE(smallest.value == 0x1p-149);
    REQUIRE(cell_coordinate(0x80000000u).valid == 1);
    REQUIRE(cell_coordinate(0x80000001u).valid == 0);
    REQUIRE(cell_coordinate(0x7f800000u).valid == 0);
    REQUIRE(cell_coordinate(0x7fc00000u).valid == 0);
    REQUIRE(cell_coordinate(0x3f800001u).valid == 0);
}

TEST_CASE("Cell Bernstein controls retain direct trilinear sign", "[cell_intersection][bernstein]") {
    const auto nodes = diagonal_polynomial(-3, 22, -48, 32);
    const CellPolynomial polynomial = cell_polynomial(nodes.data());
    const CellNode controls = cell_controls(polynomial, cell_xyz(0, 0, 0), cell_xyz(1, 1, 1));
    const std::array<double, 4> expected{-9, 13, -13, 9};
    for (uint i = 0; i < 4; ++i) {
        REQUIRE(controls.b[i].lo == expected[i]);
        REQUIRE(controls.b[i].hi == expected[i]);
    }
    for (uint corner = 0; corner < 8; ++corner) {
        const auto value = cell_field(polynomial, cell_xyz(corner & 1, (corner >> 1) & 1, corner >> 2));
        REQUIRE(value.lo == nodes[corner]);
        REQUIRE(value.hi == nodes[corner]);
    }
}

TEST_CASE("Cell solver proves constant miss and coincident zero segment", "[cell_intersection]") {
    REQUIRE(diagonal(diagonal_polynomial(1, 0, 0, 0)).status == 0);
    REQUIRE(diagonal(diagonal_polynomial(-1, 0, 0, 0)).status == 0);
    REQUIRE(diagonal(diagonal_polynomial(0, 0, 0, 0)).status == 2);
}

TEST_CASE("Cell solver returns earliest of one two and three roots", "[cell_intersection][roots]") {
    first_root(diagonal(diagonal_polynomial(-1, 2, 0, 0)), 0.5);
    first_root(diagonal(diagonal_polynomial(3, -16, 16, 0)), 0.25);
    first_root(diagonal(diagonal_polynomial(-3, 22, -48, 32)), 0.25);
    first_root(diagonal(diagonal_polynomial(-3, 22, -48, 32), true), 0.25);
}

TEST_CASE("Cell solver brackets a non-dyadic first crossing", "[cell_intersection][roots]") {
    first_root(diagonal(diagonal_polynomial(-1, 3, 0, 0)), 1.0 / 3.0);
}

TEST_CASE("Cell solver separates proven tangency from unresolved non-dyadic tangency", "[cell_intersection][tangent]") {
    const auto exact = diagonal(diagonal_polynomial(1, -4, 4, 0));
    first_root(exact, 0.5);
    REQUIRE(exact.reason == 2);
    const auto uncertain = diagonal(diagonal_polynomial(1, -6, 9, 0));
    REQUIRE(uncertain.status == 3);
}

TEST_CASE("Cell solver owns exact endpoints and cannot hide an uncertain earlier endpoint", "[cell_intersection][boundary]") {
    first_root(diagonal(diagonal_polynomial(0, 1, 0, 0)), 0.0);
    first_root(diagonal(diagonal_polynomial(-1, 1, 0, 0)), 1.0);

    // Изолированная огибающая воспроизводит блокер независимого spec review:
    // правый ноль доказан, но неизвестный левый может быть более ранним корнем.
    CellNode root;
    root.lo = 0; root.hi = 1; root.depth = 0;
    root.b[0].lo = 0; root.b[0].hi = 1;
    root.b[1] = root.b[2] = cell_point(1);
    root.b[3] = cell_point(0);
    REQUIRE(cell_search(root, 20).status == 3);
}

TEST_CASE("Cell solver rejects malformed inputs before root search", "[cell_intersection][invalid]") {
    auto nodes = diagonal_polynomial(-1, 2, 0, 0);
    auto a = point(0, 0, 0), b = point(1, 1, 1);
    nodes[5] = -32768;
    REQUIRE(cell_first_hit(nodes.data(), a.data(), b.data(), 20).status == 4);
    nodes[5] = 32768;
    REQUIRE(cell_first_hit(nodes.data(), a.data(), b.data(), 20).status == 4);
    nodes = diagonal_polynomial(-1, 2, 0, 0);
    REQUIRE(cell_first_hit(nodes.data(), a.data(), a.data(), 20).status == 4);
    REQUIRE(cell_first_hit(nodes.data(), a.data(), b.data(), 11).status == 4);
    REQUIRE(cell_first_hit(nodes.data(), a.data(), b.data(), 25).status == 4);
    b[1] = 0x7fc00000u;
    REQUIRE(cell_first_hit(nodes.data(), a.data(), b.data(), 20).status == 4);
}

TEST_CASE("Strict nodal sign preserves complete miss tuple under cancellation and tiny segments", "[cell_intersection][nodal]") {
    const std::array<int, 8> magnitudes{1, 32767, 32767, 1, 32767, 1, 1, 32767};
    const std::array<uint, 3> zero{0, 0, 0}, tiny{1, 0, 0};
    for (int sign : {1, -1}) {
        std::array<int, 8> nodes{};
        for (size_t i = 0; i < nodes.size(); ++i) nodes[i] = sign * magnitudes[i];
        const std::array hits{diagonal(nodes), diagonal(nodes, true),
            cell_first_hit(nodes.data(), zero.data(), tiny.data(), 20)};
        for (const auto& hit : hits) {
            REQUIRE(hit.status == 0); REQUIRE(hit.reason == 0);
            REQUIRE(hit.visited == 1); REQUIRE(hit.depth == 0);
            REQUIRE(hit.lo == 0); REQUIRE(hit.hi == 1);
        }
    }
}

TEST_CASE("Nodal rejection validates raw coordinates and preserves failure priority", "[cell_intersection][nodal]") {
    std::array<int, 8> nodes{}; nodes.fill(1);
    const std::array<uint, 3> zero{0, 0, 0}, negative_zero{0x80000000u, 0, 0}, tiny{1, 0, 0};
    auto invalid = [](CellHit hit, uint reason) {
        REQUIRE(hit.status == 4); REQUIRE(hit.reason == reason);
        REQUIRE(hit.visited == 0); REQUIRE(hit.depth == 0);
        REQUIRE(hit.lo == 0); REQUIRE(hit.hi == 1);
    };
    invalid(cell_first_hit(nodes.data(), zero.data(), negative_zero.data(), 11), 13);
    REQUIRE(cell_first_hit(nodes.data(), zero.data(), tiny.data(), 20).status == 0);
    for (uint bad : {0x80000001u, 0x7fc00000u, 0x7f800000u, 0x3f800001u}) {
        std::array<uint, 3> endpoint{bad, 0, 0};
        invalid(cell_first_hit(nodes.data(), zero.data(), endpoint.data(), 11), 11);
        nodes[7] = -32768;
        invalid(cell_first_hit(nodes.data(), zero.data(), endpoint.data(), 11), 10);
        nodes[7] = 32768;
        invalid(cell_first_hit(nodes.data(), zero.data(), endpoint.data(), 11), 10);
        nodes[7] = 1;
    }
    for (uint tau : {11u, 25u}) invalid(cell_first_hit(nodes.data(), zero.data(), tiny.data(), tau), 12);
}

TEST_CASE("Zero corner keeps endpoint and subnormal roots on the full solver", "[cell_intersection][nodal]") {
    const std::array<uint, 3> zero{0, 0, 0}, tiny{1, 0, 0};
    for (int sign : {1, -1}) {
        std::array<int, 8> nodes{}; nodes.fill(sign); nodes[0] = 0;
        for (bool reverse : {false, true}) {
            const auto& a = reverse ? tiny : zero;
            const auto& b = reverse ? zero : tiny;
            CellHit hit = cell_first_hit(nodes.data(), a.data(), b.data(), 20);
            REQUIRE(hit.status == 1); REQUIRE(hit.reason == 2);
            REQUIRE(hit.lo == (reverse ? 1 : 0)); REQUIRE(hit.hi == hit.lo);
            first_root(diagonal(nodes, reverse), reverse ? 1 : 0);
        }
    }
    std::array<int, 8> nodes{};
    REQUIRE(cell_first_hit(nodes.data(), zero.data(), tiny.data(), 20).status == 2);
}
