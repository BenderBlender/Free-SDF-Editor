#include "../bench/camera_cell_fixture.h"
#include "../bench/camera_dda_fixture.h"
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <iterator>

namespace {
// Поля идут явными словами, включая знак нуля и valid обоих событий. Padding C++ не читается.
template <size_t Size>
struct PacketWords {
    std::array<uint32_t, Size> words{};
    size_t cursor = 0;

    void add(uint32_t word) { words.at(cursor++) = word; }
    void add(double value) {
        const uint64_t bits = std::bit_cast<uint64_t>(value);
        add(uint32_t(bits));
        add(uint32_t(bits >> 32));
    }
    void add(CellInterval value) { add(value.lo); add(value.hi); }
    void add(CameraEvent value) {
        add(value.numerator_hi);
        add(value.numerator_lo);
        add(value.denominator);
        add(value.valid);
    }
    void add(CameraCellPoint value) {
        for (const auto axis : value.axis) add(axis);
    }
    void add(const int (&lower)[3]) {
        for (const auto axis : lower) add(std::bit_cast<uint32_t>(axis));
    }
    std::array<uint32_t, Size> finish() const {
        REQUIRE(cursor == Size);
        return words;
    }
};

auto prepared_words(const CameraCellSegment& segment) {
    PacketWords<53> out;
    out.add(segment.valid);
    out.add(segment.status);
    out.add(segment.reason);
    out.add(segment.detail);
    out.add(segment.cell_lower);
    out.add(segment.entry);
    out.add(segment.exit);
    out.add(segment.entry_time);
    out.add(segment.exit_time);
    out.add(segment.a);
    out.add(segment.b);
    return out.finish();
}

auto hit_words(const CameraCellHit& hit) {
    PacketWords<59> out;
    out.add(hit.local.status);
    out.add(hit.local.reason);
    out.add(hit.local.visited);
    out.add(hit.local.depth);
    out.add(hit.local.lo);
    out.add(hit.local.hi);
    out.add(hit.detail);
    out.add(hit.cells);
    out.add(hit.cell_lower);
    out.add(hit.enclosure_valid);
    out.add(hit.time);
    out.add(hit.local_position);
    out.add(hit.position);
    out.add(hit.provenance.kind);
    out.add(hit.provenance.entry);
    out.add(hit.provenance.exit);
    out.add(hit.provenance.u);
    return out.finish();
}

template <size_t Size>
void require_same_words(const std::array<uint32_t, Size>& checked,
                        const std::array<uint32_t, Size>& native) {
    const auto [expected, actual] = std::mismatch(checked.begin(), checked.end(), native.begin());
    if (expected != checked.end()) {
        CAPTURE(Size, std::distance(checked.begin(), expected));
        REQUIRE(*actual == *expected);
    }
}

CameraCellSegment check_prepare(const CameraDdaState& state) {
    REQUIRE(state.status == camera_dda_active);
    REQUIRE(state.reason == camera_dda_segment);
    REQUIRE(state.grid.pitch == 1);
    const auto checked = camera_cell_prepare(state);
    const auto native = camera_cell_prepare_native(state);
    require_same_words(prepared_words(checked), prepared_words(native));
    return native;
}

void check_hit(const CameraDdaState& state, const CameraCellSegment& native, const int (&nodes)[8], uint32_t tau) {
    const auto checked = camera_cell_first_hit(nodes, state, tau);
    CellNode controls{};
    const auto prepared = camera_cell_first_hit_prepared(nodes, native, tau, controls);
    require_same_words(hit_words(checked), hit_words(prepared));
    require_same_words(hit_words(checked), hit_words(camera_cell_render_hit(nodes, native, tau)));
}

constexpr uint32_t raw(float value) { return std::bit_cast<uint32_t>(value); }

void check_native_refusal(const CameraDdaState& state, uint32_t reason) {
    const auto native = camera_cell_prepare_native(state);
    REQUIRE(native.valid == 0);
    REQUIRE(native.status == 4);
    REQUIRE(native.reason == reason);
    auto expected = camera_cell_empty_segment();
    expected.reason = reason;
    require_same_words(prepared_words(expected), prepared_words(native));
}
}

TEST_CASE("Native camera prepare matches checked fields and hits on camera-cell fixtures", "[camera_native_prepare]") {
    using namespace camera_cell_fixture;
    REQUIRE(std::size(camera_cell_cases) == 78);
    for (const auto& test : camera_cell_cases) {
        INFO(test.name);
        const auto state = segment_state(test);
        REQUIRE(state.segments == test.segment_index + 1);
        const auto native = check_prepare(state);
        REQUIRE(native.valid == 1);
        check_hit(state, native, test.nodes, test.tau_power);
    }
}

TEST_CASE("Native camera prepare matches checked fields across full pitch-one DDA sequences", "[camera_native_prepare]") {
    using namespace camera_dda_fixture;
    constexpr int zero_nodes[8]{};
    constexpr int linear_nodes[8]{-3, -1, -1, 1, -1, 1, 1, 3};
    uint32_t compared = 0;
    uint32_t advanced = 0;
    for (const auto& test : camera_dda_cases) {
        if (test.pitch != 1) continue;
        INFO(test.name);
        auto state = begin(test);
        REQUIRE(state.status == test.begin_status);
        REQUIRE(state.reason == test.begin_reason);
        uint32_t sequence_count = 0;
        while (state.status == camera_dda_active) {
            CAPTURE(sequence_count, state.entry_faces, state.exit_faces);
            REQUIRE(sequence_count < test.segment_count);
            REQUIRE(state.segments == sequence_count + 1);
            const auto native = check_prepare(state);
            {
                INFO("zero nodes");
                check_hit(state, native, zero_nodes, 20);
            }
            {
                INFO("linear nodes");
                check_hit(state, native, linear_nodes, 20);
            }
            ++compared;
            advanced += sequence_count != 0;
            ++sequence_count;
            state = camera_dda_advance(state);
        }
        REQUIRE(sequence_count == test.segment_count);
        REQUIRE(state.status == test.terminal_status);
        REQUIRE(state.reason == test.terminal_reason);
    }
    REQUIRE(compared == 153);
    REQUIRE(advanced == 98);
}

TEST_CASE("Native camera prepare refuses terminal DDA states and an actual pitch-seven state", "[camera_native_prepare]") {
    const CameraRayBits ray{{raw(-1), raw(0.25f), raw(0.25f)}, {raw(1), raw(0), raw(0)}, raw(0), raw(9)};

    const CameraDdaGrid cell_grid{{0, 0, 0}, {1, 1, 1}, 1};
    const auto active_cell = camera_dda_begin(ray, cell_grid);
    REQUIRE(active_cell.status == camera_dda_active);
    const auto done = camera_dda_advance(active_cell);
    REQUIRE(done.status == camera_dda_done);
    check_native_refusal(done, camera_cell_invalid_state);

    const CameraDdaGrid off_ray_grid{{0, 1, 0}, {1, 2, 1}, 1};
    const auto miss = camera_dda_begin(ray, off_ray_grid);
    REQUIRE(miss.status == camera_dda_miss);
    check_native_refusal(miss, camera_cell_invalid_state);

    const CameraDdaGrid brick_grid{{0, 0, 0}, {7, 7, 7}, 7};
    const auto active_brick = camera_dda_begin(ray, brick_grid);
    REQUIRE(active_brick.status == camera_dda_active);
    REQUIRE(active_brick.reason == camera_dda_segment);
    check_native_refusal(active_brick, camera_cell_invalid_grid);
}
