#include <catch2/catch_test_macros.hpp>

#include "../shaders/atlas_dda.hlsli"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

namespace {
static_assert(sizeof(DdaRay) == 32 && offsetof(DdaRay, direction) == 12 &&
              offsetof(DdaRay, tau_power) == 24 && offsetof(DdaRay, field_index) == 28);

DdaRay ray(std::array<int, 3> origin, std::array<int, 3> direction, uint power = 20) {
    DdaRay result{};
    for (uint axis = 0; axis < 3; ++axis) {
        result.origin[axis] = origin[axis];
        result.direction[axis] = direction[axis];
    }
    result.tau_power = power;
    return result;
}

struct Segment {
    std::array<int, 3> cell;
    int lo, hi;
    bool operator==(const Segment&) const = default;
};

// Независимая проверка перечисляет все boxes, а не повторяет next-event DDA.
// Для выбранных направлений Fraction slab имеет целые концы; midpoint хранится
// с удвоенным числителем, поэтому здесь вообще нет float арифметики.
std::vector<Segment> enumerate_boxes(const DdaRay& input) {
    std::vector<Segment> result;
    for (int z = 0; z < 14; ++z)
        for (int y = 0; y < 14; ++y)
            for (int x = 0; x < 14; ++x) {
                const std::array<int, 3> cell{x, y, z};
                int lo = 0, hi = 8192;
                bool intersects = true;
                for (uint axis = 0; axis < 3; ++axis) {
                    const int lower = cell[axis] * 256, upper = lower + 256;
                    const int origin = input.origin[axis], direction = input.direction[axis];
                    if (direction == 0) {
                        intersects = intersects && origin >= lower && origin <= upper;
                    } else {
                        const int first = direction > 0 ? lower - origin : origin - upper;
                        const int last = direction > 0 ? upper - origin : origin - lower;
                        lo = std::max(lo, first);
                        hi = std::min(hi, last);
                    }
                }
                if (!intersects || lo >= hi) continue;
                bool owns = true;
                for (uint axis = 0; axis < 3; ++axis) {
                    const int midpoint_twice = 2 * input.origin[axis] + input.direction[axis] * (lo + hi);
                    const int owner = std::min(midpoint_twice / 512, 13);
                    owns = owns && owner == cell[axis];
                }
                if (owns) result.push_back({cell, lo, hi});
            }
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) { return a.lo < b.lo; });
    return result;
}

std::vector<Segment> traverse(const DdaRay& input) {
    std::vector<Segment> result;
    DdaState state = dda_begin(input);
    while (state.status == DDA_ACTIVE) {
        REQUIRE(state.segments == result.size() + 1);
        REQUIRE(state.t1 > state.t0);
        REQUIRE(state.t1 - state.t0 <= 256);
        REQUIRE(result.size() < 40);
        if (!result.empty()) REQUIRE(result.back().hi == state.t0);
        const DdaEndpoints endpoints = dda_endpoints(input, state);
        REQUIRE(endpoints.valid == 1);
        for (uint axis = 0; axis < 3; ++axis) {
            const double a = cell_coordinate(endpoints.a_bits[axis]).value;
            const double b = cell_coordinate(endpoints.b_bits[axis]).value;
            REQUIRE(a * 256 == input.origin[axis] + input.direction[axis] * state.t0 - 256 * state.cell[axis]);
            REQUIRE(b * 256 == input.origin[axis] + input.direction[axis] * state.t1 - 256 * state.cell[axis]);
        }
        REQUIRE(dda_cell_id(state) == uint(state.cell[0] + 14 * (state.cell[1] + 14 * state.cell[2])));
        result.push_back({{state.cell[0], state.cell[1], state.cell[2]}, state.t0, state.t1});
        state = dda_next(input, state);
    }
    REQUIRE(state.status == DDA_MISS);
    REQUIRE(state.reason == (result.empty() ? DDA_REASON_OUTSIDE_DOMAIN : DDA_REASON_COMPLETED_DOMAIN));
    REQUIRE(state.segments == result.size());
    REQUIRE(state.t0 == 0);
    REQUIRE(state.t1 == 0);
    return result;
}

std::array<int, 8> plane_nodes(const DdaState& state, int zero_x) {
    std::array<int, 8> result{};
    for (uint corner = 0; corner < 8; ++corner)
        result[corner] = state.cell[0] + int(corner & 1u) - zero_x;
    return result;
}
}

TEST_CASE("Atlas DDA matches exhaustive boxes in all 26 directions and reverse paths", "[atlas_dda][geometry]") {
    uint directions = 0;
    for (int dz = -1; dz <= 1; ++dz)
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dy == 0 && dz == 0) continue;
                ++directions;
                for (int offset : {0, 1, 127, 128, 255}) {
                    const std::array<int, 3> center{1536 + offset, 1664, 1792};
                    const std::array<int, 3> direction{dx, dy, dz};
                    std::array<int, 3> origin{}, reverse_origin{}, reverse_direction{};
                    for (uint axis = 0; axis < 3; ++axis) {
                        origin[axis] = center[axis] - 2048 * direction[axis];
                        reverse_origin[axis] = center[axis] + 2048 * direction[axis];
                        reverse_direction[axis] = -direction[axis];
                    }
                    const auto input = ray(origin, direction);
                    const auto reverse = ray(reverse_origin, reverse_direction);
                    const auto forward_trace = traverse(input), reverse_trace = traverse(reverse);
                    REQUIRE(forward_trace == enumerate_boxes(input));
                    REQUIRE(reverse_trace == enumerate_boxes(reverse));
                    REQUIRE(forward_trace.size() == reverse_trace.size());
                    for (size_t i = 0; i < forward_trace.size(); ++i) {
                        const auto& a = forward_trace[i];
                        const auto& b = reverse_trace[reverse_trace.size() - 1 - i];
                        REQUIRE(a.cell == b.cell);
                        REQUIRE(a.lo == 4096 - b.hi);
                        REQUIRE(a.hi == 4096 - b.lo);
                    }
                }
            }
    REQUIRE(directions == 26);
}

TEST_CASE("Atlas DDA owns negative entry and stationary boundary coordinates without nudging", "[atlas_dda][boundary]") {
    const auto negative = ray({1792, 3584, 256}, {-1, 0, 0});
    auto state = dda_begin(negative);
    REQUIRE(state.status == DDA_ACTIVE);
    REQUIRE(state.cell[0] == 6);
    REQUIRE(state.cell[1] == 13);
    REQUIRE(state.cell[2] == 1);
    REQUIRE(state.t0 == 0);
    REQUIRE(state.t1 == 256);
    const auto endpoints = dda_endpoints(negative, state);
    REQUIRE(std::bit_cast<float>(endpoints.a_bits[0]) == 1.0f);
    REQUIRE(std::bit_cast<float>(endpoints.b_bits[0]) == 0.0f);
    REQUIRE(std::bit_cast<float>(endpoints.a_bits[1]) == 1.0f);
    state = dda_next(negative, state);
    REQUIRE(state.cell[0] == 5);
    REQUIRE(state.t0 == 256);
    const auto positive = ray({1792, 3584, 256}, {1, 0, 0});
    REQUIRE(dda_begin(positive).cell[0] == 7);
    REQUIRE(traverse(negative) == enumerate_boxes(negative));
    REQUIRE(traverse(positive) == enumerate_boxes(positive));
}

TEST_CASE("Atlas DDA advances every exact tie and reaches the 40 segment bound", "[atlas_dda][ties]") {
    const auto corner = ray({-256, -256, -256}, {1, 1, 1});
    const auto trace = traverse(corner);
    REQUIRE(trace.size() == 14);
    for (size_t i = 0; i < trace.size(); ++i) {
        REQUIRE((trace[i].cell == std::array<int, 3>{int(i), int(i), int(i)}));
        REQUIRE(trace[i].lo == 256 * int(i + 1));
    }
    const auto edge = ray({-256, -256, 1792}, {1, 1, 0});
    REQUIRE(traverse(edge).size() == 14);
    REQUIRE(traverse(edge) == enumerate_boxes(edge));
    const auto separated = ray({-256, -255, -254}, {1, 1, 1});
    const auto maximal = traverse(separated);
    REQUIRE(maximal.size() == 40);
    REQUIRE(maximal == enumerate_boxes(separated));
}

TEST_CASE("Atlas DDA distinguishes a missed box from zero-length grazing", "[atlas_dda][slab]") {
    for (const auto& input : {ray({-1, 128, 128}, {0, 1, 0}), ray({-1, 128, 128}, {-1, 0, 0})}) {
        const auto state = dda_begin(input);
        REQUIRE(state.status == DDA_MISS);
        REQUIRE(state.reason == DDA_REASON_OUTSIDE_DOMAIN);
        REQUIRE(state.segments == 0);
    }
    const auto touch = ray({-256, 256, 128}, {1, -1, 0});
    const auto state = dda_begin(touch);
    REQUIRE(state.status == DDA_UNRESOLVED);
    REQUIRE(state.reason == DDA_REASON_GRAZING_DOMAIN);
    REQUIRE(state.t0 == 256);
    REQUIRE(state.t1 == 256);
    REQUIRE(state.segments == 0);
    REQUIRE(dda_endpoints(touch, state).valid == 0);
    REQUIRE(dda_next(touch, state).reason == DDA_REASON_GRAZING_DOMAIN);
    const auto outward = dda_begin(ray({0, 128, 128}, {-1, 0, 0}));
    REQUIRE(outward.status == DDA_UNRESOLVED);
    REQUIRE(outward.t0 == 0);
    REQUIRE(outward.t1 == 0);
}

TEST_CASE("Atlas DDA preserves the largest bounded tick event and outer-face rays", "[atlas_dda][bounds]") {
    const auto input = ray({-4096, 0, 3584}, {1, 0, 0});
    const auto trace = traverse(input);
    REQUIRE(trace == enumerate_boxes(input));
    REQUIRE(trace.size() == 14);
    REQUIRE(trace.front().lo == 4096);
    REQUIRE(trace.back().hi == 7680);
    REQUIRE(trace.front().cell[1] == 0);
    REQUIRE(trace.front().cell[2] == 13);
    const auto reverse = ray({4096, 0, 3584}, {-1, 0, 0});
    const auto reversed = traverse(reverse);
    REQUIRE(reversed == enumerate_boxes(reverse));
    REQUIRE(reversed.front().lo == 512);
    REQUIRE(reversed.back().hi == 4096);
}

TEST_CASE("Atlas DDA rejects malformed rays before integer arithmetic", "[atlas_dda][invalid]") {
    const auto valid = ray({-256, 128, 128}, {1, 0, 0});
    for (int bad : {-4097, 4097, std::numeric_limits<int>::min(), std::numeric_limits<int>::max()}) {
        auto input = valid;
        input.origin[1] = bad;
        const auto state = dda_begin(input);
        REQUIRE(state.status == DDA_INVALID);
        REQUIRE(state.reason == DDA_REASON_INVALID_RAY);
        REQUIRE(state.t0 == 0);
        REQUIRE(state.t1 == 0);
    }
    for (int bad : {-2, 2, std::numeric_limits<int>::min(), std::numeric_limits<int>::max()}) {
        auto input = valid;
        input.direction[2] = bad;
        REQUIRE(dda_begin(input).status == DDA_INVALID);
    }
    REQUIRE(dda_begin(ray({0, 0, 0}, {0, 0, 0})).status == DDA_INVALID);
    REQUIRE(dda_begin(ray({0, 0, 0}, {1, 0, 0}, 11)).status == DDA_INVALID);
    REQUIRE(dda_begin(ray({0, 0, 0}, {1, 0, 0}, 25)).status == DDA_INVALID);
    REQUIRE(dda_begin_limited(valid, 65).status == DDA_INVALID);
    auto unknown_field = valid;
    unknown_field.field_index = std::numeric_limits<uint>::max();
    REQUIRE(dda_begin(unknown_field).status == DDA_ACTIVE);
}

TEST_CASE("Atlas DDA budget retains the first unvisited interval and completion wins at exit", "[atlas_dda][budget]") {
    const auto input = ray({-256, 128, 128}, {1, 0, 0});
    auto state = dda_begin_limited(input, 0);
    REQUIRE(state.status == DDA_UNRESOLVED);
    REQUIRE(state.reason == DDA_REASON_TRAVERSAL_BUDGET);
    REQUIRE(state.segments == 0);
    REQUIRE(state.t0 == 256);
    REQUIRE(state.t1 == 512);
    state = dda_begin_limited(input, 2);
    state = dda_next(input, state);
    REQUIRE(state.status == DDA_ACTIVE);
    REQUIRE(state.segments == 2);
    state = dda_next(input, state);
    REQUIRE(state.status == DDA_UNRESOLVED);
    REQUIRE(state.reason == DDA_REASON_TRAVERSAL_BUDGET);
    REQUIRE(state.segments == 2);
    REQUIRE(state.cell[0] == 2);
    REQUIRE(state.t0 == 768);
    REQUIRE(state.t1 == 1024);
    const auto last = ray({13 * 256 + 1, 128, 128}, {1, 0, 0});
    state = dda_next(last, dda_begin_limited(last, 1));
    REQUIRE(state.status == DDA_MISS);
    REQUIRE(state.reason == DDA_REASON_COMPLETED_DOMAIN);
    REQUIRE(state.segments == 1);
}

TEST_CASE("Atlas DDA inside start searches the first zero instead of returning solid face", "[atlas_dda][roots]") {
    const auto input = ray({7 * 256 + 37, 128, 128}, {1, 0, 0});
    const auto state = dda_begin(input);
    const auto endpoints = dda_endpoints(input, state);
    const auto nodes = plane_nodes(state, 8);
    const auto local = cell_first_hit(nodes.data(), endpoints.a_bits, endpoints.b_bits, input.tau_power);
    const auto global = dda_global_hit(state, local);
    REQUIRE(global.status == DDA_HIT);
    REQUIRE(global.lo == 219);
    REQUIRE(global.hi == 219);
    REQUIRE(global.reason == ((2u << 16) | DDA_REASON_EXACT_BOUNDARY));
    REQUIRE(global.visited == local.visited);
    REQUIRE(global.depth == local.depth);
}

TEST_CASE("Atlas DDA accepts the closed exit root before a missing next brick", "[atlas_dda][prefix]") {
    const auto input = ray({-256, 128, 128}, {1, 0, 0});
    for (int zero_x : {7, 8}) {
        auto state = dda_begin(input);
        uint loaded = 0;
        CellHit answer{};
        while (state.status == DDA_ACTIVE) {
            if (state.cell[0] >= 7) {
                answer = cell_result(DDA_UNRESOLVED, DDA_REASON_MISSING_BRICK, 0, 0, state.t0, state.t1);
                break;
            }
            const auto endpoints = dda_endpoints(input, state);
            const auto nodes = plane_nodes(state, zero_x);
            const auto local = cell_first_hit(nodes.data(), endpoints.a_bits, endpoints.b_bits, input.tau_power);
            ++loaded;
            if (local.status != DDA_MISS) {
                answer = dda_global_hit(state, local);
                break;
            }
            state = dda_next(input, state);
        }
        REQUIRE(loaded == 7);
        if (zero_x == 7) {
            REQUIRE(answer.status == DDA_HIT);
            REQUIRE(answer.lo == 2048);
            REQUIRE(answer.hi == 2048);
            REQUIRE(state.cell[0] == 6);
        } else {
            REQUIRE(answer.status == DDA_UNRESOLVED);
            REQUIRE(answer.reason == DDA_REASON_MISSING_BRICK);
            REQUIRE(answer.lo == 2048);
            REQUIRE(state.cell[0] == 7);
        }
    }
}

TEST_CASE("Atlas DDA maps brackets outward and preserves uncertainty reasons", "[atlas_dda][interval]") {
    const auto input = ray({-4096, -4095, 128}, {1, 1, 0});
    const auto state = dda_begin(input);
    REQUIRE(state.t0 == 4096);
    REQUIRE(state.t1 == 4351);
    const auto tiny = dda_global_hit(state, cell_result(DDA_HIT, 1, 7, 3, 0x1p-54, 0x1p-54));
    REQUIRE(tiny.lo == 4096);
    REQUIRE(tiny.hi == std::nextafter(4096.0, 5000.0));
    const auto near_one = dda_global_hit(state, cell_result(DDA_HIT, 1, 7, 3, 1.0 - 0x1p-53, 1.0 - 0x1p-53));
    REQUIRE(near_one.lo == std::nextafter(4351.0, 0.0));
    REQUIRE(near_one.hi == 4351);
    for (uint power : {12u, 20u, 24u}) {
        const double width = std::ldexp(1.0, -int(power));
        const auto mapped = dda_global_hit(state, cell_result(DDA_HIT, 1, 1, power, 0.25, 0.25 + width));
        REQUIRE(mapped.lo == 4096 + 255 * 0.25);
        REQUIRE(mapped.hi == 4096 + 255 * (0.25 + width));
        REQUIRE(mapped.hi - mapped.lo <= 255 * width + 0x1p-38);
    }
    const auto coincident = dda_global_hit(state, cell_result(DDA_COINCIDENT, 0, 1, 0, 0, 1));
    REQUIRE(coincident.status == DDA_COINCIDENT);
    REQUIRE(coincident.reason == DDA_REASON_COINCIDENT_CELL);
    REQUIRE(coincident.lo == 4096);
    REQUIRE(coincident.hi == 4096);
    const auto unresolved = dda_global_hit(state, cell_result(DDA_UNRESOLVED, 21, 50, 20, 0.25, 0.5));
    REQUIRE(unresolved.status == DDA_UNRESOLVED);
    REQUIRE(unresolved.reason == ((21u << 16) | DDA_REASON_CELL_UNRESOLVED));
    REQUIRE(unresolved.lo == 4159.75);
    REQUIRE(unresolved.hi == 4223.5);
    const auto invalid = dda_global_hit(state, cell_result(DDA_INVALID, 10, 0, 0, 0, 1));
    REQUIRE(invalid.status == DDA_INVALID);
    REQUIRE(invalid.reason == ((10u << 16) | DDA_REASON_CELL_INVALID));
    REQUIRE(dda_global_hit(state, cell_result(DDA_MISS, 0, 1, 0, 0, 1)).status == DDA_INVALID);
}
