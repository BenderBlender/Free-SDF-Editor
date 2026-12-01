#include "brick_atlas_layout.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <stdexcept>
#include <vector>

namespace {
using sdf::AtlasBrickPlacement;
using sdf::AtlasSample;
using sdf::BrickInstruction;
using sdf::BrickInstructionKind;
using sdf::pack_atlas_bake;
using sdf_engine::BlendMode;
using sdf_engine::Edit;
using sdf_engine::Operation;
using sdf_engine::PrimitiveType;

constexpr std::array<std::uint32_t, 3> kExtent{24, 16, 16};
constexpr float kSpacing = 0.1f;
constexpr float kBand = 0.0625f;

constexpr std::size_t kEditBytes = 128;
constexpr std::size_t kInstructionBytes = 20;
constexpr std::size_t kJobBytes = 32;
constexpr std::size_t kSampleBytes = 16;

Edit box(float x, Operation op = Operation::Union, BlendMode blend = BlendMode::None, float k = 0) {
    Edit edit{};
    edit.type = PrimitiveType::Box;
    edit.op = op;
    edit.blend = blend;
    edit.blend_radius_k = k;
    edit.transform.position[0] = x;
    edit.transform.position[1] = -1.05f;
    edit.transform.position[2] = 2.45f;
    edit.params[0] = edit.params[1] = edit.params[2] = 0.125f;
    return edit;
}

template <typename T>
T load(std::span<const std::byte> bytes, std::size_t address) {
    CAPTURE(address, bytes.size());
    REQUIRE(address <= bytes.size());
    REQUIRE(sizeof(T) <= bytes.size() - address);
    T word;
    std::memcpy(&word, bytes.data() + address, sizeof(word));
    return word;
}

struct JobWords {
    std::array<std::int32_t, 3> lattice;
    std::array<std::uint32_t, 3> atlas;
    std::uint32_t program_offset;
    std::uint32_t program_count;
};

JobWords load_job(std::span<const std::byte> bytes, std::size_t address) {
    return {{load<std::int32_t>(bytes, address), load<std::int32_t>(bytes, address + 4),
             load<std::int32_t>(bytes, address + 8)},
            {load<std::uint32_t>(bytes, address + 16), load<std::uint32_t>(bytes, address + 20),
             load<std::uint32_t>(bytes, address + 24)},
            load<std::uint32_t>(bytes, address + 12), load<std::uint32_t>(bytes, address + 28)};
}

using InstructionWords = std::array<std::uint32_t, 5>;

void require_program(std::span<const std::byte> bytes, const JobWords& job,
                     std::span<const InstructionWords> expected) {
    REQUIRE(job.program_count == expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        for (std::size_t word = 0; word < expected[i].size(); ++word) {
            CAPTURE(i, word);
            REQUIRE(load<std::uint32_t>(bytes, job.program_offset + i * kInstructionBytes + 4 * word) ==
                    expected[i][word]);
        }
    }
}

float world_sample(std::int32_t base, std::int32_t local, float spacing) {
    return static_cast<float>(base + local) * spacing;
}
} // namespace

TEST_CASE("Atlas jobs pack filtered brick programs at independent physical slots", "[sdf][brick_atlas_layout]") {
    const std::array edits{box(-1.9f), box(-0.9f), box(-1.4f),
                           box(4, Operation::Intersect, BlendMode::Smooth, 0.125f),
                           box(-1.0f, Operation::Difference, BlendMode::Chamfer, 0.03125f)};
    const std::array<BrickInstruction, 7> source{{
        {BrickInstructionKind::Edit, 0},
        {BrickInstructionKind::Edit, 1},
        {BrickInstructionKind::Begin},
        {BrickInstructionKind::Edit, 2},
        {BrickInstructionKind::Edit, 3},
        {BrickInstructionKind::End, 0, Operation::Union, BlendMode::Smooth, 0.25f},
        {BrickInstructionKind::Edit, 4},
    }};
    const std::array placements{AtlasBrickPlacement{{-3, -2, 3}, {2, 0, 1}},
                                AtlasBrickPlacement{{-2, -2, 3}, {0, 1, 0}}};
    const std::array samples{AtlasSample{{7, 2.25f, 1.5f}, 0}, AtlasSample{{0, 2.25f, 1.5f}, 1}};
    const auto packed = pack_atlas_bake(edits, source, kSpacing, kBand, placements, kExtent, samples);
    const sdf::BrickProgram program(edits, source, kBand);
    const auto reused = pack_atlas_bake(program, kSpacing, placements, kExtent, samples);
    REQUIRE(reused.bytes == packed.bytes);
    REQUIRE(std::memcmp(&reused.constants, &packed.constants, sizeof(packed.constants)) == 0);
    const auto& constants = packed.constants;

    // Строки ожидаемого GPU-формата независимы от CPU-выборки и её сериализации.
    constexpr InstructionWords begin{0, 0, 0, 0, 0};
    constexpr InstructionWords bridge{1, 2, 0, 0, 0};
    constexpr InstructionWords reset{3, 0, 0, 0, 0};
    constexpr InstructionWords end{2, 0, 0, 1, std::bit_cast<std::uint32_t>(0.25f)};
    // W=.46875 расширяет обе соседние выборки: листья 0, 1, 2 и 4 теперь
    // кандидаты в обоих brick; удалённый Intersect остаётся reset. Каждый
    // поток содержит 7 инструкций (140 байт), а constants по-прежнему 32 байта.
    constexpr std::array left_program{InstructionWords{1, 0, 0, 0, 0},
        InstructionWords{1, 1, 0, 0, 0}, begin, bridge, reset, end,
        InstructionWords{1, 4, 0, 0, 0}};
    constexpr auto right_program = left_program;

    const std::size_t left_offset = kEditBytes * edits.size();
    const std::size_t right_offset = left_offset + kInstructionBytes * left_program.size();
    const std::size_t jobs_offset = right_offset + kInstructionBytes * right_program.size();
    const std::size_t samples_offset = jobs_offset + kJobBytes * placements.size();
    REQUIRE(constants.edit_count == edits.size());
    REQUIRE(constants.job_offset == jobs_offset);
    REQUIRE(constants.job_count == placements.size());
    REQUIRE(constants.sample_offset == samples_offset);
    REQUIRE(constants.sample_count == samples.size());
    REQUIRE(constants.spacing == kSpacing);
    REQUIRE(constants.band == kBand);
    REQUIRE(constants.evaluation_band == program.evaluation_band());
    REQUIRE(constants.evaluation_band > kBand + 0.125f + 0.25f + 0.03125f);
    REQUIRE(sizeof(constants) == 32);
    REQUIRE(packed.bytes.size() == samples_offset + kSampleBytes * samples.size());
    for (std::size_t i = 0; i < edits.size(); ++i) {
        CAPTURE(i);
        REQUIRE(std::memcmp(packed.bytes.data() + i * kEditBytes, &edits[i], kEditBytes) == 0);
    }

    const auto left = load_job(packed.bytes, constants.job_offset);
    const auto right = load_job(packed.bytes, constants.job_offset + kJobBytes);
    REQUIRE((left.lattice == std::array<std::int32_t, 3>{-21, -14, 21}));
    REQUIRE((right.lattice == std::array<std::int32_t, 3>{-14, -14, 21}));
    REQUIRE((left.atlas == std::array<std::uint32_t, 3>{16, 0, 8}));
    REQUIRE((right.atlas == std::array<std::uint32_t, 3>{0, 8, 0}));
    REQUIRE(left.program_count == left_program.size());
    REQUIRE(right.program_count == right_program.size());
    REQUIRE(left.program_offset == left_offset);
    REQUIRE(right.program_offset == right_offset);
    require_program(packed.bytes, left, left_program);
    require_program(packed.bytes, right, right_program);

    std::vector<bool> occupied(kExtent[0] * kExtent[1] * kExtent[2]);
    for (const auto& job : {left, right}) {
        for (std::uint32_t z = 0; z < 8; ++z) {
            for (std::uint32_t y = 0; y < 8; ++y) {
                for (std::uint32_t x = 0; x < 8; ++x) {
                    const std::array texel{job.atlas[0] + x, job.atlas[1] + y, job.atlas[2] + z};
                    CAPTURE(x, y, z, job.program_offset);
                    REQUIRE(texel[0] < kExtent[0]);
                    REQUIRE(texel[1] < kExtent[1]);
                    REQUIRE(texel[2] < kExtent[2]);
                    const auto address = texel[0] + kExtent[0] * (texel[1] + kExtent[1] * texel[2]);
                    REQUIRE_FALSE(occupied[address]);
                    occupied[address] = true;
                }
            }
        }
    }

    // В мире шаг между кирпичами равен семи интервалам. На общей грани
    // оба задания вычисляют координату из одного целого индекса до умножения на 0.1f.
    for (std::int32_t z = 0; z < 8; ++z) {
        for (std::int32_t y = 0; y < 8; ++y) {
            CAPTURE(y, z);
            const std::array<std::int32_t, 3> local_left{7, y, z};
            const std::array<std::int32_t, 3> local_right{0, y, z};
            const std::array expected{-14, -14 + y, 21 + z};
            for (int axis = 0; axis < 3; ++axis) {
                const auto expected_bits = std::bit_cast<std::uint32_t>(expected[axis] * kSpacing);
                REQUIRE(std::bit_cast<std::uint32_t>(world_sample(left.lattice[axis], local_left[axis],
                                                                  constants.spacing)) == expected_bits);
                REQUIRE(std::bit_cast<std::uint32_t>(world_sample(right.lattice[axis], local_right[axis],
                                                                  constants.spacing)) == expected_bits);
            }
        }
    }
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const auto address = constants.sample_offset + i * kSampleBytes;
        for (int axis = 0; axis < 3; ++axis) {
            REQUIRE(load<float>(packed.bytes, address + 4 * axis) == samples[i].local[axis]);
        }
        REQUIRE(load<std::uint32_t>(packed.bytes, address + 12) == samples[i].job_index);
    }
}

TEST_CASE("Atlas packing rejects invalid geometry, placement and samples", "[sdf][brick_atlas_layout]") {
    const std::array edits{box(0)};
    const std::array source{BrickInstruction{BrickInstructionKind::Edit, 0}};
    const std::array placements{AtlasBrickPlacement{{0, 0, 0}, {0, 0, 0}},
                                AtlasBrickPlacement{{1, 0, 0}, {1, 0, 0}}};
    const auto pack = [&](std::span<const AtlasBrickPlacement> jobs, std::array<std::uint32_t, 3> extent,
                          float spacing = kSpacing, float band = kBand,
                          std::span<const AtlasSample> samples = {}) {
        return pack_atlas_bake(edits, source, spacing, band, jobs, extent, samples);
    };
    for (const auto& extent : {std::array<std::uint32_t, 3>{0, 16, 16}, {24, 15, 16}, {24, 16, 2056}}) {
        REQUIRE_THROWS_AS(pack(placements, extent), std::invalid_argument);
    }
    auto bad_slots = placements;
    bad_slots[1].slot = bad_slots[0].slot;
    REQUIRE_THROWS_AS(pack(bad_slots, kExtent), std::invalid_argument);
    auto shared_brick = placements;
    shared_brick[1].brick = shared_brick[0].brick;
    REQUIRE_NOTHROW(pack(shared_brick, kExtent));
    for (int axis = 0; axis < 3; ++axis) {
        CAPTURE(axis);
        bad_slots = placements;
        bad_slots[1].slot[axis] = kExtent[axis] / 8;
        REQUIRE_THROWS_AS(pack(bad_slots, kExtent), std::invalid_argument);
    }
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    for (const float bad : {0.0f, -0.1f, inf, -inf, nan}) {
        CAPTURE(bad);
        REQUIRE_THROWS_AS(pack(placements, kExtent, bad), std::invalid_argument);
        REQUIRE_THROWS_AS(pack(placements, kExtent, kSpacing, bad), std::invalid_argument);
    }
    std::array samples{AtlasSample{{0, 7, 1.5f}, 1}};
    REQUIRE_NOTHROW(pack(placements, kExtent, kSpacing, kBand, samples));
    for (int axis = 0; axis < 3; ++axis) {
        for (const float bad : {-0.125f, 7.125f, inf, nan}) {
            CAPTURE(axis, bad);
            auto invalid = samples;
            invalid[0].local[axis] = bad;
            REQUIRE_THROWS_AS(pack(placements, kExtent, kSpacing, kBand, invalid), std::invalid_argument);
        }
    }
    samples[0].job_index = static_cast<std::uint32_t>(placements.size());
    REQUIRE_THROWS_AS(pack(placements, kExtent, kSpacing, kBand, samples), std::invalid_argument);
    const std::array malformed{BrickInstruction{BrickInstructionKind::Edit, 1}};
    REQUIRE_THROWS_AS(pack_atlas_bake(edits, malformed, kSpacing, kBand, placements, kExtent),
                      std::invalid_argument);
}

TEST_CASE("An empty atlas bake is valid and has no payload", "[sdf][brick_atlas_layout]") {
    const auto packed = pack_atlas_bake({}, {}, kSpacing, kBand, {}, {2048, 8, 8});
    REQUIRE(packed.bytes.empty());
    REQUIRE(packed.constants.edit_count == 0);
    REQUIRE(packed.constants.job_offset == 0);
    REQUIRE(packed.constants.job_count == 0);
    REQUIRE(packed.constants.sample_offset == 0);
    REQUIRE(packed.constants.sample_count == 0);
    REQUIRE(packed.constants.spacing == kSpacing);
    REQUIRE(packed.constants.band == kBand);
    REQUIRE(packed.constants.evaluation_band == kBand);
    REQUIRE(sizeof(packed.constants) == 32);
}

TEST_CASE("Atlas packing rejects distant grids that lose lattice resolution", "[sdf][brick_atlas_layout]") {
    const std::array edits{box(0)};
    const std::array source{BrickInstruction{BrickInstructionKind::Edit, 0}};
    for (const auto x : {3'000'000, -3'000'000, std::numeric_limits<std::int32_t>::max()}) {
        CAPTURE(x);
        const std::array placements{AtlasBrickPlacement{{x, 0, 0}, {0, 0, 0}}};
        try {
            (void)pack_atlas_bake(edits, source, kSpacing, kBand, placements, kExtent);
            FAIL("An invalid lattice coordinate was packed");
        } catch (const std::invalid_argument&) {
            SUCCEED();
        } catch (const std::overflow_error&) {
            SUCCEED();
        }
    }
}
