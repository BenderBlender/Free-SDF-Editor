#include "render.h"
#include "../bench/oracle_native_scene.h"
#include "../bench/oracle_scene.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <set>
#include <span>
#include <stdexcept>
#include <tuple>
#include <utility>
#include <vector>

namespace {
using Brick = std::array<int32_t, 3>;
using Slot = std::array<uint32_t, 3>;
using Index = std::array<uint32_t, 3>;
using sdf::AtlasBakeJob;
using sdf::AtlasBrickPlacement;
using sdf::AtlasSample;
using sdf::BrickInstruction;
using sdf::BrickInstructionKind;
using sdf::BrickProgram;
using sdf::CertifiedRenderScene;
using sdf::RenderBrickSign;
using sdf::ResidentRenderScene;
using sdf_engine::BlendMode;
using sdf_engine::Edit;
using sdf_engine::Operation;
using sdf_engine::PrimitiveType;

constexpr float spacing = 1.0f;
constexpr float band = 0.8660254037844386f;
constexpr size_t real_jobs = 1456;
constexpr std::array<uint32_t, 3> real_extent{104, 112, 64};
constexpr std::array<uint32_t, 3> real_grid{26, 14, 4};
constexpr std::array<uint32_t, 3> real_slots{13, 14, 8};
constexpr Brick real_first{-13, -7, -2};
constexpr int16_t unwritten = std::numeric_limits<int16_t>::min();

std::vector<Edit> make_real_edits() {
    const auto source = make_oracle_scene(1000);
    return native_oracle_edits(source);
}

std::vector<BrickInstruction> make_instructions(size_t count) {
    std::vector<BrickInstruction> result;
    result.reserve(count);
    for (uint32_t i = 0; i < count; ++i) result.push_back({BrickInstructionKind::Edit, i});
    return result;
}

BrickProgram make_real_program(std::span<const Edit> edits, std::span<const BrickInstruction> instructions) {
    return BrickProgram(edits, instructions, band);
}

std::vector<AtlasBrickPlacement> make_real_placements(bool permute = true) {
    std::vector<AtlasBrickPlacement> result(real_jobs);
    for (uint32_t job = 0; job < real_jobs; ++job) {
        const uint32_t logical = job;
        result[job].brick = {real_first[0] + int32_t(logical % real_grid[0]),
                             real_first[1] + int32_t(logical / real_grid[0] % real_grid[1]),
                             real_first[2] + int32_t(logical / (real_grid[0] * real_grid[1]))};
        const uint32_t physical = permute ? (37u * job + 17u) % uint32_t(real_jobs) : job;
        result[job].slot = {physical % real_slots[0], physical / real_slots[0] % real_slots[1],
                            physical / (real_slots[0] * real_slots[1])};
    }
    return result;
}

std::vector<AtlasSample> make_real_samples() {
    std::vector<AtlasSample> result(32);
    constexpr uint32_t slice = real_grid[0] * real_grid[1];
    for (uint32_t i = 0; i < result.size(); ++i) {
        result[i] = {{3.25f, 3.5f, i < 16 ? 3.75f : 2.75f}, slice + (53 * i + 41) % slice};
    }
    return result;
}

size_t linear(Slot p, std::array<uint32_t, 3> extent) {
    return (size_t(p[2]) * extent[1] + p[1]) * extent[0] + p[0];
}

size_t expected_physical_offset(Slot slot, Index local, std::array<uint32_t, 3> extent) {
    return linear({slot[0] * 8 + local[0], slot[1] * 8 + local[1], slot[2] * 8 + local[2]}, extent);
}

AtlasBrickPlacement one_brick(Brick brick, Slot slot = {0, 0, 0}) {
    return {brick, slot};
}

BrickProgram make_box_program(float x = 0.0f) {
    Edit edit{};
    edit.type = PrimitiveType::Box;
    edit.op = Operation::Union;
    edit.blend = BlendMode::None;
    edit.transform.position[0] = x;
    edit.params[0] = edit.params[1] = edit.params[2] = 2.0f;
    const std::array edits{edit};
    const std::array instructions{BrickInstruction{BrickInstructionKind::Edit, 0}};
    return BrickProgram(edits, instructions, 1.0f);
}

std::vector<int16_t> empty_raw(std::array<uint32_t, 3> extent) {
    return std::vector<int16_t>(size_t(extent[0]) * extent[1] * extent[2], unwritten);
}

void write_job_codes(std::vector<int16_t>& raw, std::array<uint32_t, 3> extent,
                     const AtlasBakeJob& job, const auto& value_at_global) {
    for (uint32_t z = 0; z < 8; ++z)
        for (uint32_t y = 0; y < 8; ++y)
            for (uint32_t x = 0; x < 8; ++x) {
                const int32_t gx = job.lattice_base[0] + int32_t(x);
                const int32_t gy = job.lattice_base[1] + int32_t(y);
                const int32_t gz = job.lattice_base[2] + int32_t(z);
                const Slot p{job.atlas_base[0] + x, job.atlas_base[1] + y, job.atlas_base[2] + z};
                raw[linear(p, extent)] = value_at_global(gx, gy, gz);
            }
}

std::vector<int16_t> raw_for_scene(const ResidentRenderScene& scene, int16_t constant = 9) {
    auto raw = empty_raw(scene.atlas_extent());
    for (const auto& job : scene.jobs()) {
        write_job_codes(raw, scene.atlas_extent(), job,
                        [constant](int32_t, int32_t, int32_t) { return constant; });
    }
    return raw;
}

uint64_t pairwise_shared_node_count(std::span<const AtlasBakeJob> jobs) {
    // Перебор всех пар и пересечения их целочисленных глобальных node-boxes;
    // эталон не использует lookup или перечень соседних направлений production.
    uint64_t pairs = 0;
    for (size_t i = 0; i < jobs.size(); ++i) {
        for (size_t j = i + 1; j < jobs.size(); ++j) {
            uint64_t common = 1;
            bool overlaps = true;
            for (size_t axis = 0; axis < 3; ++axis) {
                const int64_t a0 = jobs[i].lattice_base[axis];
                const int64_t a1 = a0 + 7;
                const int64_t b0 = jobs[j].lattice_base[axis];
                const int64_t b1 = b0 + 7;
                const int64_t lo = std::max(a0, b0), hi = std::min(a1, b1);
                if (hi < lo) { overlaps = false; break; }
                common *= uint64_t(hi - lo + 1);
            }
            if (overlaps) pairs += common;
        }
    }
    return pairs;
}

uint64_t unique_global_nodes(std::span<const AtlasBakeJob> jobs) {
    std::set<std::tuple<int32_t, int32_t, int32_t>> nodes;
    for (const auto& job : jobs)
        for (int32_t z = 0; z < 8; ++z)
            for (int32_t y = 0; y < 8; ++y)
                for (int32_t x = 0; x < 8; ++x)
                    nodes.emplace(job.lattice_base[0] + x, job.lattice_base[1] + y, job.lattice_base[2] + z);
    return nodes.size();
}

void fill_global_codes(std::vector<int16_t>& raw, std::array<uint32_t, 3> extent,
                       std::span<const AtlasBakeJob> jobs) {
    std::array<int32_t, 3> low{std::numeric_limits<int32_t>::max(), std::numeric_limits<int32_t>::max(),
                               std::numeric_limits<int32_t>::max()};
    for (const auto& job : jobs)
        for (size_t axis = 0; axis < 3; ++axis) low[axis] = std::min(low[axis], job.lattice_base[axis]);
    for (const auto& job : jobs) {
        write_job_codes(raw, extent, job, [low](int32_t x, int32_t y, int32_t z) {
            // Для этой пары кирпичей ось укладывается в 15 узлов; смешанно-радиксный
            // код уникален по глобальным координатам и не повторяет seam-обход.
            const uint32_t encoded = uint32_t(x - low[0]) * 225u + uint32_t(y - low[1]) * 15u + uint32_t(z - low[2]);
            return int16_t(encoded + 1u);
        });
    }
}

void verify_seam_orientations(std::span<const Brick> deltas, uint64_t expected_pairs) {
    const auto program = make_box_program();
    constexpr std::array<uint32_t, 3> extent{32, 32, 32};
    const Brick first{5, 5, 5};
    for (const Brick delta : deltas) {
        const Brick second{first[0] + delta[0], first[1] + delta[1], first[2] + delta[2]};
        const std::array placements{one_brick(first, {0, 0, 0}), one_brick(second, {3, 3, 3})};
        const auto scene = ResidentRenderScene::prepare(program, spacing, placements, extent);
        const auto raw_size = size_t(extent[0]) * extent[1] * extent[2];
        auto raw = empty_raw(extent);
        fill_global_codes(raw, extent, scene.jobs());

        // У диагональной пары нет ни одного face-соседа в двухэлементной сцене.
        const unsigned axes = unsigned(delta[0] != 0) + unsigned(delta[1] != 0) + unsigned(delta[2] != 0);
        if (axes > 1) {
            for (size_t axis = 0; axis < 3; ++axis) {
                for (int step : {-1, 1}) {
                    Brick face = first;
                    face[axis] += step;
                    REQUIRE(scene.lookup(face) == sdf::render_missing_job);
                }
            }
        }
        REQUIRE(scene.jobs().size() == 2);
        REQUIRE(raw.size() == raw_size);
        const auto certified = scene.certify(raw);
        REQUIRE(pairwise_shared_node_count(scene.jobs()) == expected_pairs);
        REQUIRE(certified.shared_node_pairs() == pairwise_shared_node_count(scene.jobs()));

        // Положительная ось пересекает local 7→0, отрицательная 0→7.
        Index second_local{};
        for (size_t axis = 0; axis < 3; ++axis) {
            if (delta[axis] > 0) second_local[axis] = 0;
            else if (delta[axis] < 0) second_local[axis] = 7;
            else second_local[axis] = 3;
        }
        ++raw[scene.physical_offset(1, second_local)];
        REQUIRE_THROWS_AS(scene.certify(raw), std::invalid_argument);
    }
}

} // namespace

TEST_CASE("Resident scene preserves real 1000-edit BAKE bytes, constants and all logical lookups", "[resident_scene]") {
    const auto oracle = make_oracle_scene(1000);
    const auto edits = native_oracle_edits(oracle);
    const auto instructions = make_instructions(edits.size());
    const auto program = make_real_program(edits, instructions);
    const auto placements = make_real_placements();
    const auto samples = make_real_samples();

    const auto expected = sdf::pack_atlas_bake(program, spacing, placements, real_extent, samples);
    const auto scene = ResidentRenderScene::prepare(program, spacing, placements, real_extent, samples);
    REQUIRE(scene.bake().bytes == expected.bytes);
    REQUIRE(std::memcmp(&scene.bake().constants, &expected.constants, sizeof(expected.constants)) == 0);
    REQUIRE(scene.bake().constants.edit_count == 1000);
    REQUIRE(scene.bake().constants.job_count == real_jobs);
    REQUIRE(scene.bake().constants.sample_count == 32);
    REQUIRE(scene.bake().constants.spacing == spacing);
    REQUIRE(scene.bake().constants.band == band);
    REQUIRE(scene.bake().constants.evaluation_band == band);
    REQUIRE(scene.bake().constants.job_offset == 192100);
    REQUIRE(scene.bake().constants.job_offset + real_jobs * sizeof(AtlasBakeJob) == 238692);
    REQUIRE(scene.bake().bytes.size() == 239204);
    REQUIRE(scene.jobs().size() == real_jobs);
    REQUIRE(scene.atlas_texel_count() == 745472);
    REQUIRE(scene.atlas_extent() == real_extent);
    REQUIRE(scene.first_brick() == real_first);
    REQUIRE(scene.grid_extent() == real_grid);
    REQUIRE(scene.lookup_table().size() == real_jobs);
    for (uint32_t i = 0; i < real_jobs; ++i) REQUIRE(scene.lookup_table()[i] == i);
    REQUIRE((scene.world_lower() == std::array<float, 3>{-91, -49, -14}));
    REQUIRE((scene.world_upper() == std::array<float, 3>{91, 49, 14}));
    for (uint32_t i = 0; i < real_jobs; ++i) {
        const auto& placement = placements[i];
        const Brick expected_brick = placement.brick;
        REQUIRE(scene.lookup(expected_brick) == i);
        const auto& job = scene.jobs()[i];
        REQUIRE(job.lattice_base[0] == expected_brick[0] * 7);
        REQUIRE(job.lattice_base[1] == expected_brick[1] * 7);
        REQUIRE(job.lattice_base[2] == expected_brick[2] * 7);
        REQUIRE(job.atlas_base[0] == placement.slot[0] * 8);
        REQUIRE(job.atlas_base[1] == placement.slot[1] * 8);
        REQUIRE(job.atlas_base[2] == placement.slot[2] * 8);
        REQUIRE(scene.physical_offset(i, {7, 3, 6}) == expected_physical_offset(placement.slot, {7, 3, 6}, real_extent));
    }
    REQUIRE(scene.lookup({-14, -7, -2}) == sdf::render_missing_job);
    REQUIRE(scene.lookup({13, 6, 1}) == sdf::render_missing_job);
}

TEST_CASE("Resident scene physical permutation changes only physical ownership", "[resident_scene]") {
    const auto edits = make_real_edits();
    const auto instructions = make_instructions(edits.size());
    const auto program = make_real_program(edits, instructions);
    const auto ordered = make_real_placements(false);
    const auto permuted = make_real_placements(true);
    const auto a = ResidentRenderScene::prepare(program, spacing, ordered, real_extent);
    const auto b = ResidentRenderScene::prepare(program, spacing, permuted, real_extent);
    std::set<Slot> unique_slots;
    for (uint32_t i = 0; i < real_jobs; ++i) {
        REQUIRE(a.lookup(ordered[i].brick) == i);
        REQUIRE(b.lookup(ordered[i].brick) == i);
        REQUIRE(a.jobs()[i].lattice_base[0] == b.jobs()[i].lattice_base[0]);
        REQUIRE(a.jobs()[i].lattice_base[1] == b.jobs()[i].lattice_base[1]);
        REQUIRE(a.jobs()[i].lattice_base[2] == b.jobs()[i].lattice_base[2]);
        REQUIRE(a.jobs()[i].program_count == b.jobs()[i].program_count);
        REQUIRE(a.jobs()[i].program_offset == b.jobs()[i].program_offset);
        const size_t bytes = size_t(a.jobs()[i].program_count) * sizeof(BrickInstruction);
        REQUIRE(std::memcmp(a.bake().bytes.data() + a.jobs()[i].program_offset,
                            b.bake().bytes.data() + b.jobs()[i].program_offset, bytes) == 0);
        REQUIRE(b.jobs()[i].atlas_base[0] == permuted[i].slot[0] * 8);
        REQUIRE(b.jobs()[i].atlas_base[1] == permuted[i].slot[1] * 8);
        REQUIRE(b.jobs()[i].atlas_base[2] == permuted[i].slot[2] * 8);
        unique_slots.insert(permuted[i].slot);
    }
    REQUIRE(unique_slots.size() == real_jobs);
}

TEST_CASE("Resident scene handles negative brick bounds and sparse missing keys", "[resident_scene]") {
    const auto program = make_box_program();
    const std::array placements{one_brick({-3, -2, -1}, {0, 0, 0}), one_brick({1, 1, 2}, {1, 0, 0})};
    const std::array<uint32_t, 3> extent{16, 8, 8};
    const auto scene = ResidentRenderScene::prepare(program, 0.5f, placements, extent);
    REQUIRE((scene.first_brick() == Brick{-3, -2, -1}));
    REQUIRE((scene.grid_extent() == std::array<uint32_t, 3>{5, 4, 4}));
    REQUIRE((scene.world_lower() == std::array<float, 3>{-10.5f, -7.0f, -3.5f}));
    REQUIRE((scene.world_upper() == std::array<float, 3>{7.0f, 7.0f, 10.5f}));
    REQUIRE(scene.lookup({-3, -2, -1}) == 0);
    REQUIRE(scene.lookup({1, 1, 2}) == 1);
    REQUIRE(scene.lookup({-2, -2, -1}) == sdf::render_missing_job);
    REQUIRE(scene.lookup({-4, -2, -1}) == sdf::render_missing_job);
    REQUIRE(scene.lookup({2, 1, 2}) == sdf::render_missing_job);
}

TEST_CASE("Resident scene rejects duplicate logical and physical ownership", "[resident_scene]") {
    const auto program = make_box_program();
    const std::array<uint32_t, 3> extent{16, 8, 8};
    const std::array duplicate_logical{one_brick({0, 0, 0}, {0, 0, 0}), one_brick({0, 0, 0}, {1, 0, 0})};
    const std::array duplicate_physical{one_brick({0, 0, 0}, {0, 0, 0}), one_brick({1, 0, 0}, {0, 0, 0})};
    REQUIRE_THROWS_AS(ResidentRenderScene::prepare(program, spacing, duplicate_logical, extent), std::invalid_argument);
    REQUIRE_THROWS_AS(ResidentRenderScene::prepare(program, spacing, duplicate_physical, extent), std::invalid_argument);
}

TEST_CASE("Resident scene rejects huge dense lookup before allocation", "[resident_scene]") {
    const auto program = make_box_program();
    const std::array<uint32_t, 3> extent{16, 8, 8};
    const std::array huge{one_brick({0, 0, 0}, {0, 0, 0}), one_brick({50000, 50000, 50000}, {1, 0, 0})};
    REQUIRE_THROWS_AS(ResidentRenderScene::prepare(program, spacing, huge, extent), std::length_error);
}

TEST_CASE("Resident scene certification uses exact raw min and max for all sign classes", "[resident_scene]") {
    const auto program = make_box_program();
    const std::array placements{one_brick({0, 0, 0}, {0, 0, 0}), one_brick({2, 0, 0}, {1, 0, 0}),
                                one_brick({4, 0, 0}, {2, 0, 0}), one_brick({6, 0, 0}, {3, 0, 0})};
    const std::array<uint32_t, 3> extent{32, 8, 8};
    const auto scene = ResidentRenderScene::prepare(program, spacing, placements, extent);
    auto raw = empty_raw(extent);
    for (uint32_t job = 0; job < 4; ++job) {
        const int16_t values[] = {1, -32767, 0, -10};
        for (uint32_t z = 0; z < 8; ++z)
            for (uint32_t y = 0; y < 8; ++y)
                for (uint32_t x = 0; x < 8; ++x) {
                    int16_t code = values[job];
                    if (job == 0 && x == 7 && y == 7 && z == 7) code = 32767;
                    if (job == 1 && x == 7 && y == 7 && z == 7) code = -1;
                    if (job == 3 && x == 1) code = 0;
                    if (job == 3 && x == 2) code = 20;
                    const Slot point{placements[job].slot[0] * 8 + x,
                                     placements[job].slot[1] * 8 + y,
                                     placements[job].slot[2] * 8 + z};
                    raw[linear(point, extent)] = code;
                }
    }
    const auto certified = scene.certify(raw);
    REQUIRE(certified.summaries().size() == 4);
    REQUIRE(certified.summaries()[0].minimum == 1);
    REQUIRE(certified.summaries()[0].maximum == 32767);
    REQUIRE(certified.summaries()[0].sign == RenderBrickSign::StrictPositive);
    REQUIRE(certified.summaries()[1].minimum == -32767);
    REQUIRE(certified.summaries()[1].maximum == -1);
    REQUIRE(certified.summaries()[1].sign == RenderBrickSign::StrictNegative);
    REQUIRE(certified.summaries()[2].minimum == 0);
    REQUIRE(certified.summaries()[2].maximum == 0);
    REQUIRE(certified.summaries()[2].sign == RenderBrickSign::MayContainRoot);
    REQUIRE(certified.summaries()[3].minimum == -10);
    REQUIRE(certified.summaries()[3].maximum == 20);
    REQUIRE(certified.summaries()[3].sign == RenderBrickSign::MayContainRoot);
}

TEST_CASE("Resident scene rejects occupied sentinel and any write to unused slot", "[resident_scene]") {
    const auto program = make_box_program();
    const std::array placements{one_brick({0, 0, 0}, {1, 0, 0})};
    const std::array<uint32_t, 3> extent{24, 8, 8};
    const auto scene = ResidentRenderScene::prepare(program, spacing, placements, extent);
    auto raw = raw_for_scene(scene);
    const auto valid_certificate = scene.certify(raw);
    REQUIRE(valid_certificate.unused_nodes() == 1024);
    raw[scene.physical_offset(0, {3, 4, 5})] = unwritten;
    REQUIRE_THROWS_AS(scene.certify(raw), std::invalid_argument);
    raw = raw_for_scene(scene);
    raw[expected_physical_offset({0, 0, 0}, {0, 0, 0}, extent)] = 0;
    REQUIRE_THROWS_AS(scene.certify(raw), std::invalid_argument);
}

TEST_CASE("Resident scene certifies all half-face orientations", "[resident_scene]") {
    constexpr std::array<Brick, 3> deltas{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    verify_seam_orientations(deltas, 64);
}

TEST_CASE("Resident scene certifies all half-edge orientations including negative axes", "[resident_scene]") {
    constexpr std::array<Brick, 6> deltas{{{1, 1, 0}, {-1, 1, 0}, {1, 0, 1}, {-1, 0, 1},
                                           {0, 1, 1}, {0, -1, 1}}};
    verify_seam_orientations(deltas, 8);
}

TEST_CASE("Resident scene certifies all half-corner orientations including mixed signs", "[resident_scene]") {
    constexpr std::array<Brick, 4> deltas{{{1, 1, 1}, {-1, 1, 1}, {1, -1, 1}, {-1, -1, 1}}};
    verify_seam_orientations(deltas, 1);
}

TEST_CASE("Resident scene checks empty ownership, raw size and physical offset boundaries", "[resident_scene]") {
    const auto program = make_box_program();
    const std::array<uint32_t, 3> extent{8, 8, 8};
    const std::span<const AtlasBrickPlacement> no_placements;
    const auto empty = ResidentRenderScene::prepare(program, spacing, no_placements, extent);
    REQUIRE(empty.jobs().empty());
    REQUIRE(empty.lookup_table().empty());
    REQUIRE(empty.lookup({0, 0, 0}) == sdf::render_missing_job);
    auto empty_atlas = empty_raw(extent);
    empty_atlas.pop_back();
    REQUIRE_THROWS_AS(empty.certify(empty_atlas), std::invalid_argument);
    empty_atlas.push_back(unwritten);
    const auto empty_certified = empty.certify(empty_atlas);
    REQUIRE(empty_certified.summaries().empty());
    REQUIRE(empty_certified.unused_nodes() == 512);

    const std::array placement{one_brick({0, 0, 0})};
    const auto resident = ResidentRenderScene::prepare(program, spacing, placement, extent);
    REQUIRE_THROWS_AS(resident.physical_offset(1, {0, 0, 0}), std::out_of_range);
    REQUIRE_THROWS_AS(resident.physical_offset(0, {8, 0, 0}), std::out_of_range);
    REQUIRE_THROWS_AS(resident.physical_offset(0, {0, 0, 8}), std::out_of_range);
}

TEST_CASE("Resident scene owns immutable snapshot and certificate revision", "[resident_scene]") {
    std::vector<std::byte> expected_bytes;
    sdf::AtlasBakeConstants expected_constants{};
    auto scene = [&]() {
        auto edits = make_real_edits();
        auto instructions = make_instructions(edits.size());
        auto program = make_real_program(edits, instructions);
        auto placements = make_real_placements();
        auto samples = make_real_samples();
        auto direct = sdf::pack_atlas_bake(program, spacing, placements, real_extent, samples);
        expected_bytes = direct.bytes;
        expected_constants = direct.constants;
        auto result = ResidentRenderScene::prepare(program, spacing, placements, real_extent, samples);
        std::fill(edits.begin(), edits.end(), Edit{});
        std::fill(instructions.begin(), instructions.end(), BrickInstruction{});
        std::fill(placements.begin(), placements.end(), AtlasBrickPlacement{});
        std::fill(samples.begin(), samples.end(), AtlasSample{});
        return result;
    }();
    REQUIRE(scene.bake().bytes == expected_bytes);
    REQUIRE(std::memcmp(&scene.bake().constants, &expected_constants, sizeof(expected_constants)) == 0);
    REQUIRE(scene.lookup({-13, -7, -2}) == 0);

    auto raw = raw_for_scene(scene, 37);
    auto certificate = scene.certify(raw);
    const auto owned_code = certificate.raw_atlas()[scene.physical_offset(0, {0, 0, 0})];
    std::fill(raw.begin(), raw.end(), 0);
    REQUIRE(certificate.raw_atlas()[scene.physical_offset(0, {0, 0, 0})] == owned_code);
    REQUIRE(certificate.belongs_to(scene));
    REQUIRE(certificate.scene().lookup({-13, -7, -2}) == 0);

    auto changed_edits = make_real_edits();
    changed_edits[0].transform.position[0] += 0.25f;
    const auto changed_instructions = make_instructions(changed_edits.size());
    const auto changed_program = make_real_program(changed_edits, changed_instructions);
    const auto same_layout = make_real_placements();
    const auto other_scene = ResidentRenderScene::prepare(changed_program, spacing, same_layout, real_extent);
    REQUIRE_FALSE(certificate.belongs_to(other_scene));
    REQUIRE(certificate.belongs_to(scene));
}

TEST_CASE("Resident scene derives global shared-node pair counts independently", "[resident_scene]") {
    const auto edits = make_real_edits();
    const auto instructions = make_instructions(edits.size());
    const auto program = make_real_program(edits, instructions);
    const auto placements = make_real_placements();
    const auto scene = ResidentRenderScene::prepare(program, spacing, placements, real_extent);
    auto raw = raw_for_scene(scene, 123);
    const auto certified = scene.certify(raw);
    const uint64_t occupied_nodes = uint64_t(real_jobs) * 512;
    const uint64_t unique_nodes_formula = uint64_t(7 * real_grid[0] + 1) * (7 * real_grid[1] + 1) * (7 * real_grid[2] + 1);
    REQUIRE(occupied_nodes == 745472);
    REQUIRE(unique_nodes_formula == 525393);
    REQUIRE(occupied_nodes - unique_nodes_formula == 220079);
    REQUIRE(unique_global_nodes(scene.jobs()) == unique_nodes_formula);
    const uint64_t independent_pairs = pairwise_shared_node_count(scene.jobs());
    REQUIRE(independent_pairs == 303740);
    REQUIRE(certified.shared_node_pairs() == independent_pairs);
    REQUIRE(certified.shared_node_pairs() != occupied_nodes - unique_nodes_formula);
    REQUIRE(certified.unused_nodes() == 0);
    REQUIRE(certified.summaries().size() == real_jobs);
    REQUIRE(std::all_of(certified.summaries().begin(), certified.summaries().end(), [](const auto& item) {
        return item.minimum == 123 && item.maximum == 123 && item.sign == RenderBrickSign::StrictPositive;
    }));
}
