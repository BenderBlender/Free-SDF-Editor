#include "render.h"
#include "../shaders/camera_render_layout.hlsli"
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

namespace {
using Brick = std::array<int32_t, 3>;
using Slot = std::array<uint32_t, 3>;
constexpr std::array<uint32_t, 3> extent{8, 8, 8};
constexpr int16_t unwritten = std::numeric_limits<int16_t>::min();
using sdf::AtlasBakeJob;
using sdf::AtlasBrickPlacement;
using sdf::BrickInstruction;
using sdf::BrickInstructionKind;
using sdf::BrickProgram;
using sdf::CertifiedRenderScene;
using sdf::PackedCameraScene;
using sdf::RenderBrickSign;
using sdf::ResidentRenderScene;
using sdf_engine::BlendMode;
using sdf_engine::Edit;
using sdf_engine::Operation;
using sdf_engine::PrimitiveType;

struct Fixture {
    ResidentRenderScene resident;
    CertifiedRenderScene certificate;
    std::vector<int16_t> source_raw;
};

BrickProgram one_box_program() {
    Edit edit{};
    edit.type = PrimitiveType::Box;
    edit.op = Operation::Union;
    edit.blend = BlendMode::None;
    edit.params[0] = edit.params[1] = edit.params[2] = 2.0f;
    const std::array edits{edit};
    const std::array instructions{BrickInstruction{BrickInstructionKind::Edit, 0}};
    return BrickProgram(edits, instructions, 1.0f);
}

Fixture one_brick_fixture(Brick brick, int16_t base_code) {
    const auto program = one_box_program();
    const std::array placements{AtlasBrickPlacement{brick, Slot{0, 0, 0}}};
    auto resident = ResidentRenderScene::prepare(program, 1.0f, placements, extent);
    std::vector<int16_t> raw(size_t(extent[0]) * extent[1] * extent[2], unwritten);
    for (uint32_t z = 0; z < 8; ++z)
        for (uint32_t y = 0; y < 8; ++y)
            for (uint32_t x = 0; x < 8; ++x) {
                const int32_t code = int32_t(base_code) + int32_t(x) + 2 * int32_t(y) + 3 * int32_t(z);
                raw[resident.physical_offset(0, {x, y, z})] = int16_t(code);
            }
    auto certificate = resident.certify(raw);
    return {std::move(resident), std::move(certificate), std::move(raw)};
}

Fixture empty_fixture() {
    const auto program = one_box_program();
    const std::span<const AtlasBrickPlacement> none;
    auto resident = ResidentRenderScene::prepare(program, 1.0f, none, extent);
    std::vector<int16_t> raw(size_t(extent[0]) * extent[1] * extent[2], unwritten);
    auto certificate = resident.certify(raw);
    return {std::move(resident), std::move(certificate), std::move(raw)};
}

uint32_t word(std::span<const std::byte> bytes, size_t index) {
    const size_t offset = index * sizeof(uint32_t);
    REQUIRE(offset <= bytes.size());
    REQUIRE(bytes.size() - offset >= sizeof(uint32_t));
    uint32_t value = 0;
    for (size_t i = 0; i < sizeof(uint32_t); ++i)
        value |= uint32_t(std::to_integer<uint8_t>(bytes[offset + i])) << (8 * i);
    return value;
}
int32_t signed_word(std::span<const std::byte> bytes, size_t index) {
    return std::bit_cast<int32_t>(word(bytes, index));
}

static_assert(std::is_same_v<decltype(std::declval<const PackedCameraScene&>().bytes()),
                             std::span<const std::byte>>);
static_assert(std::is_same_v<decltype(std::declval<const PackedCameraScene&>().snapshot()),
                             const CertifiedRenderScene&>);
}

TEST_CASE("Packed camera scene writes exact metadata offsets, jobs, lookup and certified summaries", "[camera_scene_pack]") {
    auto fixture = one_brick_fixture({-2, 1, -1}, -1000);
    const auto packed = sdf::pack_camera_scene(fixture.certificate);
    const auto bytes = packed.bytes();
    REQUIRE(bytes.size() == 176);
    REQUIRE(word(bytes, camera_scene_off_magic) == camera_render_scene_magic);
    REQUIRE(word(bytes, camera_scene_off_version) == camera_render_scene_version);
    REQUIRE(word(bytes, camera_scene_off_bytes) == bytes.size());
    REQUIRE(word(bytes, camera_scene_off_job_count) == 1);
    REQUIRE(word(bytes, camera_scene_off_lookup_count) == 1);
    REQUIRE(word(bytes, camera_scene_off_jobs) == camera_render_scene_bytes);
    REQUIRE(word(bytes, camera_scene_off_lookup) == camera_render_scene_bytes + camera_render_job_bytes);
    REQUIRE(word(bytes, camera_scene_off_summaries) == camera_render_scene_bytes + camera_render_job_bytes + 4);

    REQUIRE(signed_word(bytes, camera_scene_off_first_brick) == -2);
    REQUIRE(signed_word(bytes, camera_scene_off_first_brick + 1) == 1);
    REQUIRE(signed_word(bytes, camera_scene_off_first_brick + 2) == -1);
    for (uint32_t axis = 0; axis < 3; ++axis) {
        REQUIRE(word(bytes, camera_scene_off_grid_extent + axis) == 1);
        REQUIRE(word(bytes, camera_scene_off_atlas_extent + axis) == 8);
    }
    REQUIRE(signed_word(bytes, camera_scene_off_lower) == -14);
    REQUIRE(signed_word(bytes, camera_scene_off_lower + 1) == 7);
    REQUIRE(signed_word(bytes, camera_scene_off_lower + 2) == -7);
    REQUIRE(signed_word(bytes, camera_scene_off_upper) == -7);
    REQUIRE(signed_word(bytes, camera_scene_off_upper + 1) == 14);
    REQUIRE(signed_word(bytes, camera_scene_off_upper + 2) == 0);
    for (uint32_t i = camera_scene_off_reserved; i < camera_render_scene_words; ++i)
        REQUIRE(word(bytes, i) == 0);

    const auto& job = fixture.resident.jobs()[0];
    const size_t job_word = camera_render_scene_bytes / sizeof(uint32_t);
    for (uint32_t axis = 0; axis < 3; ++axis)
        REQUIRE(signed_word(bytes, job_word + axis) == job.lattice_base[axis]);
    REQUIRE(word(bytes, job_word + 3) == job.program_offset);
    for (uint32_t axis = 0; axis < 3; ++axis)
        REQUIRE(word(bytes, job_word + 4 + axis) == job.atlas_base[axis]);
    REQUIRE(word(bytes, job_word + 7) == job.program_count);

    const size_t lookup_byte = word(bytes, camera_scene_off_lookup);
    REQUIRE(word(bytes, lookup_byte / sizeof(uint32_t)) == 0);
    const size_t summary_byte = word(bytes, camera_scene_off_summaries);
    const size_t summary_word = summary_byte / sizeof(uint32_t);
    REQUIRE(signed_word(bytes, summary_word) == -1000);
    REQUIRE(signed_word(bytes, summary_word + 1) == -958);
    REQUIRE(word(bytes, summary_word + 2) == uint32_t(RenderBrickSign::StrictNegative));
    REQUIRE(packed.snapshot().belongs_to(fixture.resident));
}

TEST_CASE("Packed camera scene owns certificate and raw bytes after old source changes", "[camera_scene_pack]") {
    auto fixture = one_brick_fixture({-3, 2, -1}, -900);
    const auto original_raw = std::vector<int16_t>(fixture.certificate.raw_atlas().begin(),
                                                    fixture.certificate.raw_atlas().end());
    const auto packed = sdf::pack_camera_scene(fixture.certificate);
    const std::vector<std::byte> original_bytes(packed.bytes().begin(), packed.bytes().end());
    REQUIRE(packed.snapshot().raw_atlas().data() != fixture.certificate.raw_atlas().data());
    REQUIRE(packed.snapshot().summaries().data() != fixture.certificate.summaries().data());

    auto other = one_brick_fixture({4, 0, 1}, 500);
    std::fill(fixture.source_raw.begin(), fixture.source_raw.end(), 0);
    fixture.certificate = other.certificate;

    REQUIRE(packed.snapshot().belongs_to(fixture.resident));
    REQUIRE_FALSE(packed.snapshot().belongs_to(other.resident));
    REQUIRE(std::equal(packed.snapshot().raw_atlas().begin(), packed.snapshot().raw_atlas().end(),
                       original_raw.begin(), original_raw.end()));
    REQUIRE(std::equal(packed.bytes().begin(), packed.bytes().end(),
                       original_bytes.begin(), original_bytes.end()));
    REQUIRE(signed_word(packed.bytes(), camera_scene_off_first_brick) == -3);
}

TEST_CASE("Empty certified camera scene packs a valid zero-count header", "[camera_scene_pack]") {
    auto fixture = empty_fixture();
    const auto packed = sdf::pack_camera_scene(fixture.certificate);
    const auto bytes = packed.bytes();
    REQUIRE(bytes.size() == camera_render_scene_bytes);
    REQUIRE(word(bytes, camera_scene_off_magic) == camera_render_scene_magic);
    REQUIRE(word(bytes, camera_scene_off_version) == camera_render_scene_version);
    REQUIRE(word(bytes, camera_scene_off_bytes) == camera_render_scene_bytes);
    REQUIRE(word(bytes, camera_scene_off_job_count) == 0);
    REQUIRE(word(bytes, camera_scene_off_lookup_count) == 0);
    REQUIRE(word(bytes, camera_scene_off_jobs) == camera_render_scene_bytes);
    REQUIRE(word(bytes, camera_scene_off_lookup) == camera_render_scene_bytes);
    REQUIRE(word(bytes, camera_scene_off_summaries) == camera_render_scene_bytes);
    for (uint32_t word_index = camera_scene_off_first_brick;
         word_index < camera_scene_off_atlas_extent; ++word_index)
        REQUIRE(word(bytes, word_index) == 0);
    for (uint32_t axis = 0; axis < 3; ++axis)
        REQUIRE(word(bytes, camera_scene_off_atlas_extent + axis) == 8);
    for (uint32_t word_index = camera_scene_off_reserved; word_index < camera_render_scene_words; ++word_index)
        REQUIRE(word(bytes, word_index) == 0);
    REQUIRE(packed.snapshot().summaries().empty());
    REQUIRE(packed.snapshot().raw_atlas().size() == 512);
}
