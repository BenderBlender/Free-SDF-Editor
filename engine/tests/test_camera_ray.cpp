#include "render.h"
#include "../shaders/camera_ray.hlsli"
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
using Axes = std::array<int32_t, 3>;
using Size = std::array<uint32_t, 3>;
using Field = std::function<int32_t(int32_t, int32_t, int32_t)>;

uint32_t bits(float value) { return std::bit_cast<uint32_t>(value); }
uint32_t integer(int32_t value) { return std::bit_cast<uint32_t>(value); }

CameraRayBits ray(std::array<float, 3> origin, std::array<float, 3> direction,
                  float near_value = 0, float far_value = 14) {
    CameraRayBits result{};
    for (uint32_t axis = 0; axis < 3; ++axis) {
        result.origin[axis] = bits(origin[axis]); result.direction[axis] = bits(direction[axis]);
    }
    result.near_bits = bits(near_value); result.far_bits = bits(far_value);
    return result;
}

struct Fixture {
    const sdf::PackedCameraScene packed;
    std::vector<std::byte> input;
    std::optional<std::vector<int16_t>> changed_raw;
    Size extent{};
    CameraRenderConstants frame{};
    uint32_t jobs, lookup, summaries;

    explicit Fixture(sdf::PackedCameraScene scene)
        : packed(std::move(scene)), input(packed.bytes().begin(), packed.bytes().end()),
          extent(packed.snapshot().scene().atlas_extent()),
          jobs(word(camera_scene_off_jobs * 4u)), lookup(word(camera_scene_off_lookup * 4u)),
          summaries(word(camera_scene_off_summaries * 4u)) {}

    CameraRenderIO io() const {
        const auto raw = changed_raw ? std::span<const int16_t>(*changed_raw) : packed.snapshot().raw_atlas();
        return {input, raw, {extent[0], extent[1], extent[2]}};
    }
    std::vector<int16_t>& corrupt_raw() {
        const auto raw = packed.snapshot().raw_atlas();
        if (!changed_raw) changed_raw.emplace(raw.begin(), raw.end());
        return *changed_raw;
    }
    void word(uint32_t address, uint32_t value) {
        if (address > input.size() || sizeof(value) > input.size() - address)
            throw std::out_of_range("fixture word address");
        std::memcpy(input.data() + address, &value, sizeof(value));
    }
    uint32_t word(uint32_t address) const {
        if (address > input.size() || sizeof(uint32_t) > input.size() - address)
            throw std::out_of_range("fixture word address");
        uint32_t value;
        std::memcpy(&value, input.data() + address, sizeof(value));
        return value;
    }
    void header(uint32_t index, uint32_t value) { word(index * 4, value); }
    void set_ray(CameraRayBits value) {
        for (uint32_t axis = 0; axis < 3; ++axis) {
            word(frame.ray_offset + axis * 4, value.origin[axis]);
            word(frame.ray_offset + 12 + axis * 4, value.direction[axis]);
        }
        word(frame.ray_offset + 24, value.near_bits); word(frame.ray_offset + 28, value.far_bits);
    }
    CameraRayHit trace() const { return camera_render_trace(io(), frame, 0); }
};

void append_frame(Fixture& out, uint32_t scene_bytes) {
    const uint32_t display_offset = scene_bytes + camera_render_ray_bytes;
    const uint32_t input_bytes = display_offset + camera_render_display_words * uint32_t(sizeof(uint32_t));
    out.frame = {0, 1, input_bytes, scene_bytes, scene_bytes, display_offset, 1, 1, 20, camera_frame_words, 0};
    out.input.resize(out.frame.input_bytes);
    out.set_ray(ray({0, .25f, .25f}, {1, 0, 0}));
    // Display block нужен диапазону wire; geometry не подменяет им исходный ray.
    for (uint32_t word : {0u, 4u, 8u, 12u}) out.word(out.frame.display_offset + 4 * word, bits(1.0f));
}

Fixture packed_field(std::span<const sdf::AtlasBrickPlacement> placements, Size extent, const Field& field) {
    sdf_engine::Edit edit{};
    edit.type = sdf_engine::PrimitiveType::Box;
    edit.op = sdf_engine::Operation::Union;
    edit.blend = sdf_engine::BlendMode::None;
    edit.params[0] = edit.params[1] = edit.params[2] = 2.0f;
    const std::array edits{edit};
    const std::array instructions{sdf::BrickInstruction{sdf::BrickInstructionKind::Edit, 0}};
    const sdf::BrickProgram program(edits, instructions, 1.0f);
    const auto resident = sdf::ResidentRenderScene::prepare(program, 1.0f, placements, extent);
    std::vector<int16_t> raw(size_t(resident.atlas_texel_count()), std::numeric_limits<int16_t>::min());
    // Поле задаём аналитически, но lookup, общие узлы и сводки проходят штатный сертификат.
    for (uint32_t index = 0; index < resident.jobs().size(); ++index) {
        const auto& base = resident.jobs()[index].lattice_base;
        for (uint32_t z = 0; z < 8; ++z)
            for (uint32_t y = 0; y < 8; ++y)
                for (uint32_t x = 0; x < 8; ++x) {
                    const int32_t value = field(base[0] + int32_t(x), base[1] + int32_t(y), base[2] + int32_t(z));
                    if (value < -32767 || value > 32767) throw std::out_of_range("fixture raw code");
                    raw[resident.physical_offset(index, {x, y, z})] = int16_t(value);
                }
    }
    Fixture out(sdf::pack_camera_scene(resident.certify(raw)));
    append_frame(out, uint32_t(out.packed.bytes().size()));
    return out;
}

Fixture empty_fixture() { return packed_field({}, {8, 8, 8}, [](int, int, int) { return 0; }); }

Fixture fixture(Axes first, Size grid, Field field, std::vector<bool> present = {}) {
    const uint32_t logical_count = grid[0] * grid[1] * grid[2];
    if (present.empty()) present.assign(logical_count, true);
    if (present.size() != logical_count) throw std::invalid_argument("fixture occupancy size");
    const uint32_t count = uint32_t(std::count(present.begin(), present.end(), true));
    if (count == 0) throw std::invalid_argument("use empty_fixture for no resident bricks");
    std::vector<sdf::AtlasBrickPlacement> placements;
    placements.reserve(count);
    for (uint32_t logical = 0; logical < logical_count; ++logical) {
        if (!present[logical]) continue;
        const Axes brick{first[0] + int32_t(logical % grid[0]),
                         first[1] + int32_t(logical / grid[0] % grid[1]),
                         first[2] + int32_t(logical / (grid[0] * grid[1]))};
        // Обратные physical slots отличают адресацию raw от logical lookup.
        placements.push_back({brick, {count - 1u - uint32_t(placements.size()), 0, 0}});
    }
    auto out = packed_field(placements, {8u * count, 8, 8}, field);
    REQUIRE(out.packed.snapshot().scene().first_brick() == first);
    REQUIRE(out.packed.snapshot().scene().grid_extent() == grid);
    return out;
}

Fixture unit_plane() { return fixture({0, 0, 0}, {1, 1, 1}, [](int x, int, int) { return 2 * x - 1; }); }
Axes cell_lower(const CameraRayHit& hit) {
    return {hit.cell.cell_lower[0], hit.cell.cell_lower[1], hit.cell.cell_lower[2]};
}

void require_zero_region(const CameraRayHit& hit) {
    REQUIRE(hit.cell.enclosure_valid == 0);
    REQUIRE(hit.cell.local.lo == 0); REQUIRE(hit.cell.local.hi == 0);
    REQUIRE(cell_exact_zero(hit.cell.time));
    REQUIRE(hit.cell.provenance.kind == 0);
    REQUIRE(hit.cell.provenance.entry.valid == 0); REQUIRE(hit.cell.provenance.exit.valid == 0);
    REQUIRE(hit.cell.provenance.u == 0);
    for (uint32_t axis = 0; axis < 3; ++axis) {
        REQUIRE(cell_exact_zero(hit.cell.local_position.axis[axis]));
        REQUIRE(cell_exact_zero(hit.cell.position.axis[axis]));
    }
}

void require_no_geometry(const CameraRayHit& hit) {
    REQUIRE(hit.flags == 0); REQUIRE(hit.job == UINT32_MAX);
    REQUIRE(hit.current_entry.valid == 0); REQUIRE(hit.current_exit.valid == 0);
    REQUIRE((cell_lower(hit) == Axes{0, 0, 0}));
    for (int value : hit.nodes) REQUIRE(value == 0);
    require_zero_region(hit);
}

void require_time_contains(const CameraRayHit& hit, CameraEvent exact_time) {
    REQUIRE((hit.flags & camera_render_flag_time) != 0);
    REQUIRE(cell_valid_interval(hit.cell.time));
    const auto lower = camera_quotient_residual(exact_time, hit.cell.time.lo);
    const auto upper = camera_quotient_residual(exact_time, hit.cell.time.hi);
    REQUIRE(lower.valid == 1); REQUIRE(lower.order >= 0);
    REQUIRE(upper.valid == 1); REQUIRE(upper.order <= 0);
}

void require_same_event(CameraEvent actual, CameraEvent expected) {
    const auto order = camera_event_compare(actual, expected);
    REQUIRE(order.valid == 1);
    REQUIRE(order.order == 0);
}
}

TEST_CASE("Camera ray keeps symbolic interior root on the original ray", "[camera_ray]") {
    auto f = unit_plane();
    f.set_ray(ray({0, .25f, .25f}, {3, 0, 0}, 0, 1));
    const auto hit = f.trace();
    REQUIRE(hit.status == camera_render_hit); REQUIRE(hit.stage == camera_render_stage_cell);
    REQUIRE(hit.reason == 2); REQUIRE(hit.bricks == 1); REQUIRE(hit.cells == 1);
    REQUIRE(hit.visited == 2); REQUIRE(hit.depth == 1);
    REQUIRE(hit.cell.local.visited == 2); REQUIRE(hit.cell.local.depth == 1);
    REQUIRE(hit.job == 0); REQUIRE((cell_lower(hit) == Axes{0, 0, 0}));
    REQUIRE(hit.cell.local.lo == .5); REQUIRE(hit.cell.local.hi == .5);
    REQUIRE(hit.cell.provenance.kind == camera_cell_provenance_dyadic);
    REQUIRE(hit.cell.provenance.u == .5); REQUIRE(hit.cell.enclosure_valid == 1);
    // Точное 1/6 лежит строго между двумя соседними значениями binary64.
    const double lower = 1.0 / 6.0;
    REQUIRE(hit.cell.time.lo <= lower);
    REQUIRE(hit.cell.time.hi >= std::nextafter(lower, 1.0));
    REQUIRE(hit.cell.time.hi - hit.cell.time.lo < 1e-14);
    REQUIRE(hit.cell.position.axis[0].lo == .5); REQUIRE(hit.cell.position.axis[0].hi == .5);
    require_same_event(hit.current_entry, camera_event_parameter(bits(0)));
    require_same_event(hit.current_exit, camera_event_face(1, bits(0), bits(3)));
    require_same_event(hit.current_entry, hit.cell.provenance.entry);
    require_same_event(hit.current_exit, hit.cell.provenance.exit);
    REQUIRE(hit.flags == (camera_render_flag_cell | camera_render_flag_nodes | camera_render_flag_time));
    for (uint32_t corner = 0; corner < 8; ++corner) REQUIRE(hit.nodes[corner] == ((corner & 1) ? 1 : -1));
}

TEST_CASE("Camera ray stops at missing and accepts a closed root before next missing", "[camera_ray]") {
    SECTION("Missing before resident root") {
        auto f = fixture({0, 0, 0}, {3, 1, 1},
            [](int x, int y, int) { return x <= 7 ? 7 - y : x - 17; }, {true, false, true});
        f.set_ray(ray({0, .25f, .25f}, {1, 0, 0}, 7, 21));
        const auto hit = f.trace();
        REQUIRE(hit.status == camera_render_unresolved); REQUIRE(hit.stage == camera_render_stage_lookup);
        REQUIRE(hit.reason == camera_render_lookup_missing); REQUIRE(hit.bricks == 1); REQUIRE(hit.cells == 0);
        REQUIRE(hit.visited == 0); REQUIRE(hit.job == UINT32_MAX);
        REQUIRE(hit.flags == camera_render_flag_time); REQUIRE(hit.current_entry.valid == 0);
        REQUIRE(hit.current_exit.valid == 0); REQUIRE(hit.cell.enclosure_valid == 0);
        REQUIRE(hit.cell.time.lo == 7); REQUIRE(hit.cell.time.hi == 14);
        for (int value : hit.nodes) REQUIRE(value == 0);

        f.set_ray(ray({0, .25f, .25f}, {1, 0, 0}, 0, 21));
        const auto after_cells = f.trace();
        REQUIRE(after_cells.status == camera_render_unresolved);
        REQUIRE(after_cells.stage == camera_render_stage_lookup);
        REQUIRE(after_cells.reason == camera_render_lookup_missing);
        REQUIRE(after_cells.bricks == 2); REQUIRE(after_cells.cells == 7);
        REQUIRE(after_cells.visited == 7); REQUIRE(after_cells.depth == 0);
        REQUIRE(after_cells.flags == camera_render_flag_time);
        REQUIRE(after_cells.job == UINT32_MAX);
        REQUIRE(after_cells.current_entry.valid == 0); REQUIRE(after_cells.current_exit.valid == 0);
        REQUIRE(after_cells.cell.provenance.kind == camera_cell_provenance_none);
        REQUIRE(after_cells.cell.time.lo == 7); REQUIRE(after_cells.cell.time.hi == 14);
        for (int value : after_cells.nodes) REQUIRE(value == 0);

        f.set_ray(ray({0, .25f, .25f}, {1, 0, 0}, 14, 21));
        const auto later = f.trace();
        REQUIRE(later.status == camera_render_hit); REQUIRE(later.job == 1);
        REQUIRE(later.bricks == 1); REQUIRE(later.cells == 3); REQUIRE(later.visited == 3);
        REQUIRE((cell_lower(later) == Axes{16, 0, 0}));
        REQUIRE(later.cell.time.lo == 17); REQUIRE(later.cell.time.hi == 17);
    }
    SECTION("Right boundary is returned before next missing lookup") {
        auto f = fixture({0, 0, 0}, {3, 1, 1}, [](int x, int, int) { return 7 - x; }, {true, false, true});
        const auto hit = f.trace();
        REQUIRE(hit.status == camera_render_hit); REQUIRE(hit.stage == camera_render_stage_cell); REQUIRE(hit.reason == 2);
        REQUIRE(hit.bricks == 1); REQUIRE(hit.cells == 7); REQUIRE(hit.visited == 7);
        REQUIRE((cell_lower(hit) == Axes{6, 0, 0}));
        REQUIRE(hit.cell.provenance.kind == camera_cell_provenance_exit);
        REQUIRE(hit.cell.local.lo == 1); REQUIRE(hit.cell.local.hi == 1);
        require_same_event(hit.current_entry, camera_event_parameter(bits(6)));
        require_same_event(hit.current_exit, camera_event_parameter(bits(7)));
        require_time_contains(hit, camera_event_parameter(bits(7)));
    }
    SECTION("Strict sign skips a brick but does not make the next hole empty") {
        auto f = fixture({0, 0, 0}, {3, 1, 1}, [](int, int, int) { return 1; }, {true, false, true});
        const auto hit = f.trace();
        REQUIRE(hit.status == camera_render_unresolved); REQUIRE(hit.reason == camera_render_lookup_missing);
        REQUIRE(hit.bricks == 2); REQUIRE(hit.cells == 0); REQUIRE(hit.cell.time.lo == 7); REQUIRE(hit.cell.time.hi == 14);
    }
}

TEST_CASE("Camera ray completes a child grid before entering the next brick", "[camera_ray]") {
    auto f = fixture({0, 0, 0}, {2, 1, 1}, [](int x, int y, int) { return 2 * x - 17 + y; });
    f.set_ray(ray({.25f, 0, .25f}, {2, 0, 0}, 0, 8));
    const auto hit = f.trace();
    // В первом brick summary допускает ноль вне луча. На луче проходят все семь ячеек.
    REQUIRE(hit.status == camera_render_hit); REQUIRE(hit.stage == camera_render_stage_cell);
    REQUIRE(hit.reason == 2); REQUIRE(hit.job == 1); REQUIRE(hit.bricks == 2);
    REQUIRE(hit.cells == 9); REQUIRE(hit.visited == 10); REQUIRE(hit.depth == 1);
    REQUIRE(hit.cell.local.visited == 2); REQUIRE(hit.cell.local.depth == 1);
    REQUIRE((cell_lower(hit) == Axes{8, 0, 0}));
    REQUIRE(hit.cell.provenance.kind == camera_cell_provenance_dyadic);
    require_same_event(hit.current_entry, camera_event_parameter(bits(3.875f)));
    require_same_event(hit.current_exit, camera_event_parameter(bits(4.375f)));
    REQUIRE(hit.cell.time.lo == 4.125); REQUIRE(hit.cell.time.hi == 4.125);
    REQUIRE(hit.cell.position.axis[0].lo == 8.5); REQUIRE(hit.cell.position.axis[0].hi == 8.5);
    const std::array expected_nodes{-1, 1, 0, 2, -1, 1, 0, 2};
    for (size_t corner = 0; corner < expected_nodes.size(); ++corner)
        REQUIRE(hit.nodes[corner] == expected_nodes[corner]);
}

TEST_CASE("Camera ray sign summaries preserve zero faces and terminal packet cleanup", "[camera_ray]") {
    for (int sign : {-1, 1}) {
        INFO(sign);
        auto f = fixture({0, 0, 0}, {2, 1, 1}, [sign](int, int, int) { return sign; });
        const auto hit = f.trace();
        REQUIRE(hit.status == camera_render_miss); REQUIRE(hit.stage == camera_render_stage_dda);
        REQUIRE(hit.reason == camera_dda_finished); REQUIRE(hit.bricks == 2); REQUIRE(hit.cells == 0);
        require_no_geometry(hit);
    }
    auto f = fixture({0, 0, 0}, {1, 1, 1}, [](int x, int, int) { return x; });
    const auto hit = f.trace();
    REQUIRE(hit.status == camera_render_hit); REQUIRE(hit.cells == 1);
    REQUIRE(hit.cell.provenance.kind == camera_cell_provenance_entry);
    require_time_contains(hit, camera_event_parameter(bits(0)));
}

TEST_CASE("Camera ray owns stationary negative seams and outer maxima", "[camera_ray]") {
    const auto base = fixture({-1, -1, -1}, {2, 2, 2}, [](int, int y, int) { return 2 * y + 1; });
    struct Case { const char* name; std::array<float, 3> origin; Axes expected; uint32_t job; };
    const Case cases[] = {
        {"negative minimum and stationary internal seam", {-7, -6.5f, 0}, {-7, -1, 0}, 4},
        {"negative stationary interior uses floor", {-.25f, -6.5f, -.25f}, {-1, -1, -1}, 0},
        {"outer maximum belongs to final cell", {7, -6.5f, 7}, {6, -1, 6}, 5},
    };
    for (const auto& test : cases) {
        INFO(test.name);
        auto f = base; f.set_ray(ray(test.origin, {-0.0f, 1, -0.0f}, 0, 20));
        const auto hit = f.trace();
        REQUIRE(hit.status == camera_render_hit); REQUIRE(cell_lower(hit) == test.expected); REQUIRE(hit.job == test.job);
        require_time_contains(hit, camera_event_parameter(bits(6)));
    }
    auto reverse = base; reverse.set_ray(ray({.25f, 6.5f, .25f}, {0, -2, 0}, 0, 20));
    const auto hit = reverse.trace();
    REQUIRE(hit.status == camera_render_hit); REQUIRE((cell_lower(hit) == Axes{0, -1, 0}));
    REQUIRE(hit.bricks == 2); REQUIRE(hit.cells == 1);
    require_time_contains(hit, camera_event_parameter(bits(3.5f)));
}

TEST_CASE("Camera ray keeps distinct events whose double enclosures overlap", "[camera_ray]") {
    auto f = fixture({0, 0, 0}, {1, 1, 1}, [](int x, int y, int z) {
        return x == 7 && y == 7 && z == 7 ? -1 : 1;
    });
    auto input = ray({0, 0, .25f}, {1, 1, -0.0f}, 0, 2);
    input.origin[0] = 0x80000001u; input.origin[1] = 0x80000002u;
    f.set_ray(input);
    const auto hit = f.trace();
    REQUIRE(hit.status == camera_render_miss); REQUIRE(hit.bricks == 1);
    // Между x=1+tiny и y=1+2tiny существует положительная cell(1,0,0).
    REQUIRE(hit.cells == 3); REQUIRE(hit.visited == 3);
    require_no_geometry(hit);
}

TEST_CASE("Camera ray does not replace earlier unresolved tangency by later crossing", "[camera_ray]") {
    auto f = fixture({0, 0, 0}, {1, 1, 1}, [](int x, int y, int z) {
        return -3 + 22 * x - 51 * x * y + 36 * x * y * z;
    });
    f.set_ray(ray({0, 0, 0}, {1, 1, 1}, 0, 7));
    const auto hit = f.trace();
    // По диагонали F=(3s-1)^2(4s-3): касание1/3 предшествует crossing3/4.
    REQUIRE(hit.status == camera_render_unresolved); REQUIRE(hit.stage == camera_render_stage_cell);
    REQUIRE(hit.reason == 21); REQUIRE(hit.bricks == 1); REQUIRE(hit.cells == 1);
    REQUIRE(hit.visited > 1); REQUIRE(hit.visited == hit.cell.local.visited);
    REQUIRE(hit.depth == 20); REQUIRE(hit.depth == hit.cell.local.depth);
    REQUIRE((cell_lower(hit) == Axes{0, 0, 0})); REQUIRE(hit.cell.enclosure_valid == 1);
    require_time_contains(hit, camera_event_face(1, bits(0), bits(3)));
    REQUIRE(hit.cell.time.hi < .75);
    REQUIRE(hit.cell.provenance.kind == camera_cell_provenance_none);
    require_same_event(hit.current_entry, camera_event_parameter(bits(0)));
    require_same_event(hit.current_exit, camera_event_parameter(bits(1)));

    f.set_ray(ray({0, 0, 0}, {1, 1, 1}, .5f, 7));
    const auto later = f.trace();
    REQUIRE(later.status == camera_render_hit); REQUIRE(later.reason == 2);
    REQUIRE(later.cell.time.lo == .75); REQUIRE(later.cell.time.hi == .75);
}

TEST_CASE("Camera ray validates raw bits even for an empty scene", "[camera_ray]") {
    auto f = empty_fixture();
    auto hit = f.trace();
    REQUIRE(hit.status == camera_render_miss); REQUIRE(hit.bricks == 0); REQUIRE(hit.cells == 0);
    require_no_geometry(hit);
    std::vector<CameraRayBits> invalid;
    invalid.push_back(ray({0, 0, 0}, {0, -0.0f, 0}, 0, 1));
    auto value = ray({0, 0, 0}, {1, 0, 0}, 0, 1); value.origin[0] = 0x7fc00000u; invalid.push_back(value);
    value = ray({0, 0, 0}, {1, 0, 0}, 0, 1); value.direction[2] = 0x7f800000u; invalid.push_back(value);
    invalid.push_back(ray({0, 0, 0}, {1, 0, 0}, 2, 1));
    invalid.push_back(ray({0, 0, 0}, {1, 0, 0}, -1, 1));
    for (const auto& bad : invalid) {
        f.set_ray(bad); hit = f.trace();
        REQUIRE(hit.status == camera_render_invalid); REQUIRE(hit.stage == camera_render_stage_dda);
        REQUIRE(hit.reason == camera_dda_invalid_ray); require_no_geometry(hit);
    }
    value = ray({0, 0, 0}, {1, 0, 0}, -0.0f, 1); value.direction[0] = 1;
    f.set_ray(value); REQUIRE(f.trace().status == camera_render_miss);

    // Проверяем также допустимый пустой wire без allocation атласа.
    for (uint32_t axis = 0; axis < 3; ++axis) f.header(camera_scene_off_atlas_extent + axis, 0);
    const CameraRenderIO without_atlas{f.input, {}, {0, 0, 0}};
    const auto without_atlas_hit = camera_render_trace(without_atlas, f.frame, 0);
    REQUIRE(without_atlas_hit.status == camera_render_miss);
    REQUIRE(without_atlas_hit.bricks == 0); REQUIRE(without_atlas_hit.cells == 0);
    require_no_geometry(without_atlas_hit);
}

TEST_CASE("Camera ray reports point-only domain contact as grazing", "[camera_ray]") {
    auto f = unit_plane(); f.set_ray(ray({-1, 1, 0}, {1, -1, 0}, 0, 1));
    const auto hit = f.trace();
    REQUIRE(hit.status == camera_render_unresolved); REQUIRE(hit.stage == camera_render_stage_dda);
    REQUIRE(hit.reason == camera_dda_zero_slab); REQUIRE(hit.cells == 0); REQUIRE(hit.bricks == 0);
    REQUIRE(hit.flags == camera_render_flag_time); REQUIRE(hit.current_entry.valid == 0);
    REQUIRE(hit.current_exit.valid == 0); REQUIRE(hit.cell.enclosure_valid == 0);
    REQUIRE(hit.cell.time.lo == 1); REQUIRE(hit.cell.time.hi == 1);
}

TEST_CASE("Camera ray rejects malformed metadata before node loads", "[camera_ray]") {
    struct Mutation { const char* name; std::function<void(Fixture&)> apply; uint32_t reason = camera_render_lookup_metadata; };
    const Mutation cases[] = {
        {"magic", [](auto& f) { f.header(0, 0); }},
        {"version", [](auto& f) { f.header(1, 2); }},
        {"prefix size differs", [](auto& f) { f.header(2, f.frame.scene_bytes + 4); }},
        {"reserved", [](auto& f) { f.header(23, 1); }},
        {"huge table offset", [](auto& f) { f.header(5, UINT32_MAX); }},
        {"unaligned table", [](auto& f) { f.header(5, f.jobs + 1); }},
        {"table points into header", [](auto& f) { f.header(5, 4); }},
        {"full job tail exceeds prefix", [](auto& f) { f.header(5, f.frame.scene_bytes - 28); }},
        {"lookup into appended ray", [](auto& f) { f.header(6, f.frame.scene_bytes); }},
        {"summary tail exceeds prefix", [](auto& f) { f.header(7, f.frame.scene_bytes - 8); }},
        {"overlapping tables", [](auto& f) { f.header(6, f.jobs + 4); }},
        {"huge count", [](auto& f) { f.header(3, UINT32_MAX); }},
        {"grid product mismatch", [](auto& f) { f.header(11, 2); }},
        {"signed brick product contract", [](auto& f) { f.header(8, integer(INT32_MAX)); }},
        {"incorrect lower lattice bound", [](auto& f) { f.header(camera_scene_off_lower, 1); }},
        {"incorrect upper lattice bound", [](auto& f) { f.header(camera_scene_off_upper, 6); }},
        {"lookup job index", [](auto& f) { f.word(f.lookup, 1); }},
        {"job lattice mismatch", [](auto& f) { f.word(f.jobs, integer(7)); }},
        {"physical slot alignment", [](auto& f) { f.word(f.jobs + 16, 1); }},
        {"physical slot outside", [](auto& f) { f.word(f.jobs + 16, 8); }},
        {"summary min greater than max", [](auto& f) { f.word(f.summaries, integer(100)); }},
        {"summary minimum outside code range", [](auto& f) { f.word(f.summaries, integer(-32768)); }},
        {"strict sign inconsistent with nodes summary", [](auto& f) { f.word(f.summaries + 8, 1); }},
        {"unknown sign", [](auto& f) { f.word(f.summaries + 8, 3); }},
        {"actual extent mismatch", [](auto& f) { f.extent[0] = 16; }, camera_render_snapshot_binding},
        {"actual raw count too short", [](auto& f) { f.corrupt_raw().pop_back(); }, camera_render_snapshot_binding},
        {"actual raw count too long", [](auto& f) { f.corrupt_raw().push_back(0); }, camera_render_snapshot_binding},
    };
    for (const auto& test : cases) {
        INFO(test.name);
        auto f = unit_plane(); test.apply(f);
        const auto hit = f.trace();
        REQUIRE(hit.status == camera_render_invalid); REQUIRE(hit.stage == camera_render_stage_lookup);
        REQUIRE(hit.reason == test.reason); REQUIRE(hit.cells == 0); REQUIRE(hit.visited == 0);
        REQUIRE((hit.flags & (camera_render_flag_cell | camera_render_flag_nodes)) == 0);
        REQUIRE(hit.current_entry.valid == 0); REQUIRE(hit.current_exit.valid == 0);
        for (int value : hit.nodes) REQUIRE(value == 0);
        REQUIRE(hit.cell.enclosure_valid == 0);
    }
}

TEST_CASE("Camera ray clears all nodes after a failed raw load", "[camera_ray]") {
    auto f = unit_plane(); f.corrupt_raw()[1] = -32768;
    const auto hit = f.trace();
    REQUIRE(hit.status == camera_render_invalid); REQUIRE(hit.stage == camera_render_stage_lookup);
    REQUIRE(hit.reason == camera_render_raw_code); REQUIRE(hit.cells == 0);
    REQUIRE((hit.flags & camera_render_flag_cell) != 0); REQUIRE((hit.flags & camera_render_flag_nodes) == 0);
    REQUIRE(hit.current_entry.valid == 1); REQUIRE(hit.current_exit.valid == 1);
    for (int value : hit.nodes) REQUIRE(value == 0);
    REQUIRE(hit.cell.enclosure_valid == 0);
}

TEST_CASE("Camera ray checks CPU frame lengths and complete appended records", "[camera_ray]") {
    // HLSL input_bytes — trusted host allocation contract. Независимые span
    // length mismatches ниже относятся только к CPU-domain, не к shader guard.
    struct Mutation { const char* name; std::function<void(Fixture&)> apply; };
    const Mutation cases[] = {
        {"wrapped dimensions match one ray", [](auto& f) { f.frame.width = UINT32_MAX; f.frame.height = UINT32_MAX; }},
        {"CB length smaller than actual span", [](auto& f) { f.frame.input_bytes -= 4; }},
        {"CB length greater than actual span", [](auto& f) { f.frame.input_bytes += 4; }},
        {"zero width", [](auto& f) { f.frame.width = 0; }},
        {"dimension product overflow", [](auto& f) { f.frame.width = UINT32_MAX; f.frame.height = 2; }},
        {"ray count differs", [](auto& f) { f.frame.ray_count = 2; }},
        {"output words differ", [](auto& f) { f.frame.output_words = 95; }},
        {"diagnostic output origin is nonzero", [](auto& f) { f.frame.output_ray_origin = 1; }},
        {"first ray outside", [](auto& f) { f.frame.first_ray = 1; }},
        {"ray starts in metadata", [](auto& f) { f.frame.ray_offset -= 4; }},
        {"display starts in metadata", [](auto& f) { f.frame.display_offset = 0; }},
        {"ray record truncated", [](auto& f) { f.frame.ray_offset = f.frame.input_bytes - 28; }},
        {"display record truncated", [](auto& f) { f.input.resize(f.input.size() - 4); f.frame.input_bytes -= 4; }},
        {"ray and display overlap", [](auto& f) { f.frame.display_offset = f.frame.ray_offset; }},
        {"unaligned ray", [](auto& f) { ++f.frame.ray_offset; }},
        {"scene prefix outside allocation", [](auto& f) { f.frame.scene_bytes = UINT32_MAX; }},
    };
    for (const auto& test : cases) {
        INFO(test.name);
        auto f = unit_plane(); test.apply(f);
        const auto hit = f.trace();
        REQUIRE(hit.status == camera_render_invalid); REQUIRE(hit.stage == camera_render_stage_lookup);
        REQUIRE(hit.reason == camera_render_lookup_metadata); REQUIRE(hit.bricks == 0);
        require_no_geometry(hit);
    }
    auto f = unit_plane();
    const auto outside = camera_render_trace(f.io(), f.frame, 1);
    REQUIRE(outside.status == camera_render_invalid); require_no_geometry(outside);
    f.frame.tau_power = 11;
    const auto bad_tau = f.trace();
    REQUIRE(bad_tau.status == camera_render_invalid); REQUIRE(bad_tau.stage == camera_render_stage_cell);
    REQUIRE(bad_tau.reason == 12); require_no_geometry(bad_tau);
}

TEST_CASE("Camera viewport tile markers preserve global order and refuse wraparound", "[camera_ray]") {
    constexpr bool viewport = true;
    constexpr bool diagnostic = false;
    const CameraRenderConstants defaults{};
    REQUIRE(defaults.output_ray_origin == 0);
    REQUIRE(camera_render_output_origin_valid(0, 65535, diagnostic));
    REQUIRE_FALSE(camera_render_output_origin_valid(1, 1, diagnostic));
    REQUIRE(camera_render_output_origin_valid(0, 65535, viewport));
    REQUIRE(camera_render_viewport_marker(0, 0) == 1);
    REQUIRE(camera_render_viewport_marker(0, 65534) == 65535);
    REQUIRE(camera_render_output_origin_valid(65535, 65535, viewport));
    REQUIRE(camera_render_viewport_marker(65535, 0) == 65536);
    REQUIRE(camera_render_viewport_marker(65535, 65534) == 131070);

    constexpr uint32_t tail_origin = UINT32_MAX - 9u;
    REQUIRE(camera_render_output_origin_valid(tail_origin, 9, viewport));
    REQUIRE(camera_render_viewport_marker(tail_origin, 8) == UINT32_MAX);
    REQUIRE_FALSE(camera_render_output_origin_valid(tail_origin, 10, viewport));
    REQUIRE_FALSE(camera_render_output_origin_valid(UINT32_MAX, 1, viewport));
}
