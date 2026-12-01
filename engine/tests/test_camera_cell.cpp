#include "../bench/camera_cell_fixture.h"
#include <catch2/catch_test_macros.hpp>

TEST_CASE("Preview certificate covers closed boxes at either side of an eighth", "[camera_cell]") {
    // Ровно x=1/8 — корень: округление верхней границы внутрь потеряло бы касание.
    const int nodes[8]{-1, 7, -1, 7, -1, 7, -1, 7};
    const auto point = [](double x) {
        return camera_cell_point(cell_point(x), cell_point(0.5), cell_point(0.5));
    };
    REQUIRE_FALSE(camera_cell_box_no_root(nodes, point(0), point(0.125)));
    REQUIRE_FALSE(camera_cell_box_no_root(nodes, point(cell_next_down(0.125)), point(cell_next_up(0.125))));
    REQUIRE(camera_cell_box_no_root(nodes, point(1.0), point(0.25)));
    const int touching[8]{0, 1, 1, 1, 1, 1, 1, 1};
    const auto origin = camera_cell_point(cell_point(0), cell_point(0), cell_point(0));
    REQUIRE_FALSE(camera_cell_box_no_root(touching, origin, point(1)));
}

#include <bit>
#include <cstdint>
#include <iterator>
#include <limits>

TEST_CASE("Camera cell packets preserve endpoints, controls and first-root metadata", "[camera_cell]") {
    using namespace camera_cell_fixture;
    REQUIRE(std::size(camera_cell_cases) == 78);
    uint32_t resolved = 0, with_provenance = 0, controls_certified = 0;
    for (uint32_t i = 0; i < std::size(camera_cell_cases); ++i) {
        const auto& test = camera_cell_cases[i];
        INFO(test.name);
        const Packet packet = cpu_packet(test, i);
        REQUIRE(verify(test, packet, i));
        resolved += test.must_resolve != 0;
        with_provenance += test.must_report_provenance != 0;
        controls_certified += test.certified_zero_controls != 0;
    }
    REQUIRE(resolved > 0);
    REQUIRE(with_provenance > 0);
    REQUIRE(controls_certified > 0);
}

TEST_CASE("Raw camera cell multiply packets match corpus singleton declarations", "[camera_cell]") {
    using namespace camera_cell_fixture;
    REQUIRE(std::size(camera_cell_mul_cases) == 23);
    for (uint32_t i = 0; i < std::size(camera_cell_mul_cases); ++i) {
        const auto& test = camera_cell_mul_cases[i];
        INFO(test.name);
        const Packet packet = cpu_packet(test, i);
        REQUIRE(verify(test, packet, i));
    }
}

TEST_CASE("cell_mid encloses positive half minimum subnormal", "[camera_cell]") {
    const double minimum_subnormal = std::bit_cast<double>(uint64_t{1});
    const CellInterval midpoint = cell_mid(cell_point(minimum_subnormal), cell_point(0.0));
    // Точное среднее лежит строго между +0 и minsub; zero singleton потерял бы
    // search-path enclosure и мог бы дать ложный Bernstein сертификат.
    REQUIRE(std::bit_cast<uint64_t>(midpoint.lo) == 0x8000000000000001ull);
    REQUIRE(std::bit_cast<uint64_t>(midpoint.hi) == 0x0000000000000001ull);
    REQUIRE((midpoint.lo != 0.0 || midpoint.hi != 0.0));
}

TEST_CASE("Prepared camera cell refusal clears diagnostic controls", "[camera_cell]") {
    using namespace camera_cell_fixture;
    const auto& test = camera_cell_cases[0];
    CameraDdaState state = segment_state(test);
    state.status = camera_dda_done;
    const CameraCellSegment refused = camera_cell_prepare(state);
    CellNode controls;
    controls.lo = controls.hi = 42;
    controls.depth = 99;
    for (auto& bound : controls.b) bound = cell_point(42);
    const CameraCellHit hit = camera_cell_first_hit_prepared(test.nodes, refused, test.tau_power, controls);
    REQUIRE(hit.local.status == 4);
    REQUIRE(hit.local.reason == camera_cell_invalid_state);
    REQUIRE(hit.cells == 0);
    REQUIRE(hit.enclosure_valid == 0);
    REQUIRE(controls.lo == 0);
    REQUIRE(controls.hi == 1);
    REQUIRE(controls.depth == 0);
    for (const auto& bound : controls.b) REQUIRE(cell_exact_zero(bound));
}

TEST_CASE("Camera cell rejects out-of-contract node, subdivision and face membership", "[camera_cell]") {
    using namespace camera_cell_fixture;
    const auto& test = camera_cell_cases[0];

    int invalid_nodes[8];
    for (uint32_t i = 0; i < 8; ++i) invalid_nodes[i] = test.nodes[i];
    invalid_nodes[0] = 32768;
    const auto node_result = camera_cell_first_hit(invalid_nodes, segment_state(test), test.tau_power);
    REQUIRE(node_result.local.status == 4);
    REQUIRE(node_result.local.reason == 10);

    const auto tau_result = camera_cell_first_hit(test.nodes, segment_state(test), 11);
    REQUIRE(tau_result.local.status == 4);
    REQUIRE(tau_result.local.reason == 12);

    auto bad_membership = segment_state(test);
    bad_membership.entry_faces ^= 1u;
    const auto membership_result = camera_cell_first_hit(test.nodes, bad_membership, test.tau_power);
    REQUIRE(membership_result.local.status == 4);
    REQUIRE(membership_result.local.reason == camera_cell_invalid_mask);
}
