#include "camera_frame_readback.h"
#include "render_bytecode.h"
#include "../shaders/camera_render_layout.hlsli"

#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <span>
#include <stdexcept>

namespace {
using Packet = std::span<const uint32_t, camera_frame_words>;

constexpr uint32_t bits(float value) { return std::bit_cast<uint32_t>(value); }

sdf::PackedCameraScene zero_field() {
    sdf_engine::Edit edit{};
    edit.type = sdf_engine::PrimitiveType::Box;
    edit.op = sdf_engine::Operation::Union;
    edit.blend = sdf_engine::BlendMode::None;
    edit.params[0] = edit.params[1] = edit.params[2] = 2.0f;
    const std::array edits{edit};
    const std::array instructions{sdf::BrickInstruction{sdf::BrickInstructionKind::Edit, 0}};
    const sdf::BrickProgram program(edits, instructions, 1.0f);
    const std::array placements{sdf::AtlasBrickPlacement{{0, 0, 0}, {0, 0, 0}}};
    const auto resident = sdf::ResidentRenderScene::prepare(program, 1.0f, placements, {8, 8, 8});
    // Нулевые узлы задают совпадающий луч и точно нулевой градиент для диагностики камеры.
    const std::array<int16_t, 8 * 8 * 8> raw{};
    return sdf::pack_camera_scene(resident.certify(raw));
}

void expect_word(Packet packet, uint32_t offset, uint32_t expected) {
    if (packet[offset] == expected) return;
    std::fprintf(stderr, "CAMERA_DISPLAY_FAIL word=%u expected=0x%08x actual=0x%08x\n",
        offset, expected, packet[offset]);
    throw std::runtime_error("Unexpected camera display packet word");
}

void expect_double(Packet packet, uint32_t offset, double expected) {
    const uint64_t raw = uint64_t(packet[offset]) | (uint64_t(packet[offset + 1]) << 32);
    const double actual = std::bit_cast<double>(raw);
    if (actual == expected) return;
    std::fprintf(stderr, "CAMERA_DISPLAY_FAIL double_word=%u expected=%g actual=%g\n", offset, expected, actual);
    throw std::runtime_error("Unexpected camera display geometry value");
}

void expect_zero_words(Packet packet, uint32_t begin, uint32_t end) {
    for (uint32_t offset = begin; offset < end; ++offset) expect_word(packet, offset, 0);
}

void expect_event(Packet packet, uint32_t offset, double parameter) {
    expect_double(packet, offset, parameter);
    expect_double(packet, offset + 2, 0);
    expect_double(packet, offset + 4, 1);
    expect_word(packet, offset + 6, 1);
}

void verify_packet(Packet packet) {
    constexpr uint32_t expected_flags = camera_render_flag_written | camera_render_flag_cell |
        camera_render_flag_nodes | camera_render_flag_time | camera_render_flag_singular;
    constexpr uint32_t diagnostic_red = 0xff0000ffu;
    constexpr uint32_t entry_provenance = 1;
    struct Word { uint32_t offset, value; };
    constexpr Word expected[]{
        {camera_frame_off_magic, camera_frame_magic}, {camera_frame_off_version, camera_frame_version},
        {camera_frame_off_status, camera_render_coincident}, {camera_frame_off_stage, camera_render_stage_shade},
        {camera_frame_off_reason, camera_render_shade_arithmetic}, {camera_frame_off_detail, 0},
        {camera_frame_off_ray, 0}, {camera_frame_off_job, 0}, {camera_frame_off_bricks, 1},
        {camera_frame_off_cells, 1}, {camera_frame_off_visited, 1}, {camera_frame_off_depth, 0},
        {camera_frame_off_flags, expected_flags}, {camera_frame_off_enclosure_valid, 1},
        {camera_frame_off_provenance, entry_provenance}, {camera_frame_off_rgba, diagnostic_red},
    };
    for (const auto& word : expected) expect_word(packet, word.offset, word.value);
    expect_zero_words(packet, camera_frame_off_cell_lower, camera_frame_off_u);
    expect_zero_words(packet, camera_frame_off_view_depth, camera_frame_off_nodes);
    expect_zero_words(packet, camera_frame_off_nodes, camera_frame_off_reserved);
    expect_zero_words(packet, camera_frame_off_reserved, camera_frame_words);

    // Совпадение даёт локальный диапазон [0,1] и заключает позицию в точке входа.
    expect_double(packet, camera_frame_off_u, 0);
    expect_double(packet, camera_frame_off_u + 2, 1);
    expect_double(packet, camera_frame_off_time, 0);
    expect_double(packet, camera_frame_off_time + 2, 0);
    for (uint32_t axis = 0; axis < 3; ++axis) {
        const double expected_position = axis == 0 ? 0.0 : 0.25;
        const uint32_t local = camera_frame_off_local_position + 4 * axis;
        const uint32_t lattice = camera_frame_off_position + 4 * axis;
        expect_double(packet, local, expected_position);
        expect_double(packet, local + 2, expected_position);
        expect_double(packet, lattice, expected_position);
        expect_double(packet, lattice + 2, expected_position);
    }
    expect_event(packet, camera_frame_off_entry, 0);
    expect_event(packet, camera_frame_off_exit, 1);
    expect_double(packet, camera_frame_off_provenance_u, 0);
}

int run(BenchGpuBudget& budget) {
    const auto scene = zero_field();
    constexpr CameraFrameRawRay ray{bits(0), bits(0.25f), bits(0.25f),
        bits(1), bits(0), bits(0), bits(0), bits(7)};
    constexpr auto max_bits = bits((std::numeric_limits<float>::max)());
    // Базис конечен и невырожден. Глубина порядка −FLT_MAX² переполняет binary32.
    constexpr std::array display{bits(1), bits(0), bits(0), max_bits,
        bits(1), bits(0), bits(0), bits(0), bits(1), bits(0), bits(0), bits(0), max_bits};
    constexpr std::array<uint8_t, 64 * 64 * 4> matcap{};
    constexpr std::array<CameraFrameRawRay, 1> rays{ray};
    const auto frame = camera_frame_readback(budget, scene, render_bytecode, rays, display, matcap, 1, 1, 20);
    if (!frame.raw_upload_equal) throw std::runtime_error("Camera display raw upload mismatch");
    if (frame.packets.size() != camera_frame_words) throw std::runtime_error("Expected one complete camera display packet");
    verify_packet(Packet(frame.packets));
    std::printf("CAMERA_DISPLAY_OK case=coincident_depth_overflow raw_upload_equal=1 render_gpu_ms=%.9g\n",
        frame.render_gpu_ms);
    return 0;
}
}

int main() { return run_guarded_bench(run); }
