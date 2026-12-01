#pragma once
#include "camera_cell_trace.hlsli"
#include <algorithm>
#include <array>
#include <cmath>
#include <bit>
#include <cstdint>
#include <iterator>
#include <span>

namespace camera_cell_fixture {
struct CameraCellCase {
    const char* name;
    uint32_t ray[8];
    int32_t lower[3], upper[3];
    uint32_t pitch, segment_index;
    int32_t nodes[8];
    uint32_t tau_power, must_resolve, must_report_provenance, expected_kind;
    uint32_t zero_faces, certified_zero_controls, expected_provenance;
};
struct CameraCellMulCase {
    const char* name;
    uint64_t a_bits, b_bits;
    uint32_t identity_exact;
};
#include "camera_cell_cases.inc"

using Input = std::array<uint32_t, camera_cell_input_words>;
using Packet = std::array<uint32_t, camera_cell_packet_words>;

inline void store_double(uint32_t* out, double value) {
    const uint64_t bits = std::bit_cast<uint64_t>(value);
    out[0] = uint32_t(bits); out[1] = uint32_t(bits >> 32);
}
inline double read_double(const uint32_t* words) {
    return std::bit_cast<double>(uint64_t(words[0]) | (uint64_t(words[1]) << 32));
}
inline uint64_t raw_double(double value) { return std::bit_cast<uint64_t>(value); }
inline void store_interval(uint32_t* out, CellInterval value) {
    store_double(out, value.lo); store_double(out + 2, value.hi);
}
inline void store_event(uint32_t* out, CameraEvent event) {
    out[0] = event.valid;
    store_double(out + 1, event.numerator_hi);
    store_double(out + 3, event.numerator_lo);
    store_double(out + 5, event.denominator);
}
inline void store_point(uint32_t* out, CameraCellPoint point) {
    for (uint32_t axis = 0; axis < 3; ++axis) store_interval(out + axis * 4, point.axis[axis]);
}

inline Input input(const CameraCellCase& test) {
    Input out{};
    out[0] = camera_cell_kind_trace;
    std::copy_n(test.ray, 8, out.begin() + 1);
    for (uint32_t axis = 0; axis < 3; ++axis) {
        out[9 + axis] = std::bit_cast<uint32_t>(test.lower[axis]);
        out[12 + axis] = std::bit_cast<uint32_t>(test.upper[axis]);
        out[17 + axis] = std::bit_cast<uint32_t>(test.nodes[axis]);
    }
    for (uint32_t corner = 3; corner < 8; ++corner)
        out[17 + corner] = std::bit_cast<uint32_t>(test.nodes[corner]);
    out[15] = test.pitch; out[16] = test.segment_index; out[25] = test.tau_power;
    return out;
}
inline Input input(const CameraCellMulCase& test) {
    Input out{};
    out[0] = camera_cell_kind_mul;
    out[1] = uint32_t(test.a_bits); out[2] = uint32_t(test.a_bits >> 32);
    out[3] = uint32_t(test.b_bits); out[4] = uint32_t(test.b_bits >> 32);
    return out;
}

inline CameraDdaState segment_state(const CameraCellCase& test) {
    CameraRayBits ray{}; CameraDdaGrid grid{};
    for (uint32_t axis = 0; axis < 3; ++axis) {
        ray.origin[axis] = test.ray[axis]; ray.direction[axis] = test.ray[3 + axis];
        grid.lower[axis] = test.lower[axis]; grid.upper[axis] = test.upper[axis];
    }
    ray.near_bits = test.ray[6]; ray.far_bits = test.ray[7]; grid.pitch = test.pitch;
    CameraDdaState state = camera_dda_begin(ray, grid);
    for (uint32_t step = 0; step < test.segment_index && state.status == camera_dda_active; ++step)
        state = camera_dda_advance(state);
    return state;
}

inline Packet cpu_packet(const CameraCellCase& test, uint32_t index) {
    Packet packet{};
    const CameraDdaState state = segment_state(test);
    const CameraCellSegment prepared = camera_cell_prepare(state);
    const uint32_t zero_faces = camera_cell_zero_faces(test.nodes);
    CellNode controls{};
    if (prepared.valid != 0)
        controls = camera_cell_controls(cell_polynomial(test.nodes), zero_faces, prepared.a, prepared.b);
    const uint32_t zero_controls = camera_cell_zero_control_mask(controls);
    const CameraCellHit hit = camera_cell_first_hit(test.nodes, state, test.tau_power);

    packet[0] = camera_cell_packet_magic; packet[1] = camera_cell_packet_version;
    packet[2] = camera_cell_kind_trace; packet[3] = camera_cell_packet_words;
    packet[4] = prepared.valid; packet[5] = prepared.status;
    packet[6] = prepared.reason; packet[7] = prepared.detail;
    packet[8] = zero_faces; packet[9] = zero_controls;
    packet[10] = hit.local.status; packet[11] = hit.local.reason;
    packet[12] = hit.local.visited; packet[13] = hit.local.depth;
    packet[14] = hit.detail; packet[15] = hit.cells;
    for (uint32_t axis = 0; axis < 3; ++axis) packet[16 + axis] = std::bit_cast<uint32_t>(hit.cell_lower[axis]);
    packet[19] = hit.enclosure_valid; packet[20] = hit.provenance.kind;
    packet[21] = test.tau_power; packet[22] = test.segment_index;
    store_double(packet.data() + 24, hit.local.lo); store_double(packet.data() + 26, hit.local.hi);
    store_event(packet.data() + camera_cell_off_event_entry, prepared.entry);
    store_event(packet.data() + camera_cell_off_event_exit, prepared.exit);
    store_interval(packet.data() + camera_cell_off_time_entry, prepared.entry_time);
    store_interval(packet.data() + camera_cell_off_time_exit, prepared.exit_time);
    store_point(packet.data() + camera_cell_off_point_a, prepared.a);
    store_point(packet.data() + camera_cell_off_point_b, prepared.b);
    for (uint32_t control = 0; control < 4; ++control)
        store_interval(packet.data() + camera_cell_off_controls + control * 4, controls.b[control]);
    store_interval(packet.data() + camera_cell_off_hit_time, hit.time);
    store_point(packet.data() + camera_cell_off_local_position, hit.local_position);
    store_point(packet.data() + camera_cell_off_position, hit.position);
    store_event(packet.data() + camera_cell_off_provenance_entry, hit.provenance.entry);
    store_event(packet.data() + camera_cell_off_provenance_exit, hit.provenance.exit);
    store_double(packet.data() + camera_cell_off_provenance_u, hit.provenance.u);
    (void)index; // Индекс привязывается JSON-оболочкой; padding остаётся нулём.
    return packet;
}

inline Packet cpu_packet(const CameraCellMulCase& test, uint32_t index) {
    Packet packet{};
    const double a = std::bit_cast<double>(test.a_bits), b = std::bit_cast<double>(test.b_bits);
    const CellInterval result = cell_bound_mul(a, b);
    const uint32_t valid = cell_valid_interval(result) ? 1u : 0u;
    packet[0] = camera_cell_packet_magic; packet[1] = camera_cell_packet_version;
    packet[2] = camera_cell_kind_mul; packet[3] = camera_cell_mul_used_words;
    packet[4] = valid; packet[5] = valid && result.lo == result.hi ? 1u : 0u;
    packet[6] = uint32_t(test.a_bits); packet[7] = uint32_t(test.a_bits >> 32);
    packet[8] = uint32_t(test.b_bits); packet[9] = uint32_t(test.b_bits >> 32);
    store_interval(packet.data() + 10, result);
    (void)index;
    return packet;
}

inline bool verify(const CameraCellCase& test, std::span<const uint32_t> packet, uint32_t index) {
    if (packet.size() != camera_cell_packet_words || packet[0] != camera_cell_packet_magic ||
        packet[1] != camera_cell_packet_version || packet[2] != camera_cell_kind_trace ||
        packet[3] != camera_cell_packet_words || packet[4] != 1 || packet[8] != test.zero_faces ||
        (packet[9] & test.certified_zero_controls) != test.certified_zero_controls ||
        packet[15] != 1 || packet[19] != 1 || packet[21] != test.tau_power ||
        packet[22] != test.segment_index) return false;
    if (packet[10] > 3 || packet[10] == 4) return false;
    if (test.must_resolve && packet[10] != test.expected_kind) return false;
    if (packet[10] <= 2 && packet[10] != test.expected_kind) return false;
    if (test.must_report_provenance && packet[20] != test.expected_provenance) return false;
    if (packet[20] != 0 && packet[20] != test.expected_provenance) return false;
    const CameraDdaState expected_state = segment_state(test);
    for (uint32_t axis = 0; axis < 3; ++axis)
        if (packet[16 + axis] != std::bit_cast<uint32_t>(expected_state.cell_lower[axis])) return false;
    for (uint32_t word : {23u, 28u, 29u, 30u, 31u}) if (packet[word] != 0) return false;
    for (uint32_t word = camera_cell_off_provenance_u + 2; word < camera_cell_packet_words; ++word)
        if (packet[word] != 0) return false;
    (void)index;
    return true;
}
inline bool verify(const CameraCellMulCase& test, std::span<const uint32_t> packet, uint32_t index) {
    if (packet.size() != camera_cell_packet_words || packet[0] != camera_cell_packet_magic ||
        packet[1] != camera_cell_packet_version || packet[2] != camera_cell_kind_mul ||
        packet[3] != camera_cell_mul_used_words || packet[4] != 1 ||
        packet[6] != uint32_t(test.a_bits) || packet[7] != uint32_t(test.a_bits >> 32) ||
        packet[8] != uint32_t(test.b_bits) || packet[9] != uint32_t(test.b_bits >> 32)) return false;
    const double lo = read_double(packet.data() + 10), hi = read_double(packet.data() + 12);
    if (!std::isfinite(lo) || !std::isfinite(hi) || lo > hi ||
        packet[5] != uint32_t(lo == hi) || (test.identity_exact && packet[5] == 0)) return false;
    for (uint32_t word = 14; word < camera_cell_packet_words; ++word) if (packet[word] != 0) return false;
    (void)index;
    return true;
}
} // namespace camera_cell_fixture
