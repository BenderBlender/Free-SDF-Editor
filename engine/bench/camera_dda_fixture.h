#pragma once
#include "camera_dda_trace.hlsli"
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <iterator>
#include <span>
#include <vector>

namespace camera_dda_fixture {
struct CameraDdaExpectedSegment {
    uint32_t index[3];
    int32_t cell_lower[3];
    uint32_t entry_faces, exit_faces;
    uint32_t entry_event[4], exit_event[4];
};
struct CameraDdaCase {
    const char* name;
    uint32_t ray[8];
    int32_t lower[3], upper[3];
    uint32_t pitch;
    uint32_t begin_status, begin_reason, terminal_status, terminal_reason;
    uint32_t segment_bound, segment_offset, segment_count;
};
#include "camera_dda_cases.inc"

inline constexpr uint32_t packet_words = camera_dda_header_words +
    camera_dda_trace_capacity * camera_dda_segment_words;
using Input = std::array<uint32_t, 16>;

inline Input input(const CameraDdaCase& test) {
    Input out{};
    std::copy_n(test.ray, 8, out.begin());
    for (uint32_t axis = 0; axis < 3; ++axis) {
        out[8 + axis] = std::bit_cast<uint32_t>(test.lower[axis]);
        out[11 + axis] = std::bit_cast<uint32_t>(test.upper[axis]);
    }
    out[14] = test.pitch;
    return out;
}

inline CameraDdaState begin(const CameraDdaCase& test) {
    CameraRayBits ray{};
    CameraDdaGrid grid{};
    for (uint32_t axis = 0; axis < 3; ++axis) {
        ray.origin[axis] = test.ray[axis]; ray.direction[axis] = test.ray[3 + axis];
        grid.lower[axis] = test.lower[axis]; grid.upper[axis] = test.upper[axis];
    }
    ray.near_bits = test.ray[6]; ray.far_bits = test.ray[7]; grid.pitch = test.pitch;
    return camera_dda_begin(ray, grid);
}

inline void store_double(uint32_t* target, double value) {
    const auto bits = std::bit_cast<uint64_t>(value);
    target[0] = uint32_t(bits); target[1] = uint32_t(bits >> 32);
}
inline double read_double(const uint32_t* words) {
    return std::bit_cast<double>(uint64_t(words[0]) | (uint64_t(words[1]) << 32));
}
inline void store_event(uint32_t* target, CameraEvent event) {
    store_double(target, event.numerator_hi);
    store_double(target + 2, event.numerator_lo);
    store_double(target + 4, event.denominator);
}
inline CameraEvent read_event(const uint32_t* words) {
    CameraEvent result{};
    result.numerator_hi = read_double(words);
    result.numerator_lo = read_double(words + 2);
    result.denominator = read_double(words + 4);
    result.valid = 1;
    return result;
}
inline CameraEvent witness(const uint32_t* descriptor) {
    if (descriptor[0] == 0) return camera_event_face(std::bit_cast<int32_t>(descriptor[1]),
                                                  descriptor[2], descriptor[3]);
    if (descriptor[0] == 1) return camera_event_parameter(descriptor[2]);
    return camera_event_invalid();
}

inline std::vector<uint32_t> cpu_packet(const CameraDdaCase& test, uint32_t index) {
    std::vector<uint32_t> packet(packet_words);
    auto state = begin(test);
    packet[0] = state.status; packet[1] = state.reason;
    uint32_t count = 0;
    while (state.status == camera_dda_active && count < camera_dda_trace_capacity) {
        uint32_t* p = packet.data() + camera_dda_header_words + count * camera_dda_segment_words;
        for (uint32_t axis = 0; axis < 3; ++axis) {
            p[axis] = state.index[axis]; p[3 + axis] = std::bit_cast<uint32_t>(state.cell_lower[axis]);
        }
        p[6] = state.entry_faces; p[7] = state.exit_faces;
        store_event(p + 8, state.entry); store_event(p + 14, state.exit);
        p[20] = state.segments; p[21] = state.status; p[22] = state.reason;
        p[23] = camera_dda_trace_magic;
        ++count;
        state = camera_dda_advance(state);
    }
    packet[2] = state.status; packet[3] = state.reason; packet[4] = count;
    packet[5] = state.segment_bound;
    // Переполнение output capacity — ошибка самого стенда, не геометрический Miss.
    packet[6] = state.status == camera_dda_active ? 1u : 0u;
    packet[7] = packet[6] ? 0u : uint32_t(camera_dda_terminal_unchanged(state, camera_dda_advance(state)));
    packet[8] = state.segments; packet[9] = state.entry_faces; packet[10] = state.exit_faces;
    packet[11] = index; packet[12] = camera_dda_trace_magic;
    return packet;
}

inline bool verify(const CameraDdaCase& test, std::span<const uint32_t> packet, uint32_t index) {
    if (packet.size() != packet_words || packet[0] != test.begin_status || packet[1] != test.begin_reason ||
        packet[2] != test.terminal_status || packet[3] != test.terminal_reason || packet[4] != test.segment_count ||
        packet[6] != 0 || packet[7] != 1 || packet[8] != test.segment_count ||
        packet[9] != 0 || packet[10] != 0 || packet[11] != index || packet[12] != camera_dda_trace_magic ||
        packet[13] != 0 || packet[14] != 0 || packet[15] != 0) return false;
    // InvalidRay/Grid имеют частично инициализированный bound. Для валидной
    // сетки проверяется также законный bound==UINT_MAX, не sentinel-сравнение.
    if (test.begin_status != camera_dda_invalid && packet[5] != test.segment_bound) return false;
    if (test.segment_count > camera_dda_trace_capacity ||
        uint64_t(test.segment_offset) + test.segment_count > std::size(camera_dda_expected_segments)) return false;
    for (uint32_t s = 0; s < test.segment_count; ++s) {
        const auto& expected = camera_dda_expected_segments[test.segment_offset + s];
        const uint32_t* p = packet.data() + camera_dda_header_words + s * camera_dda_segment_words;
        for (uint32_t axis = 0; axis < 3; ++axis)
            if (p[axis] != expected.index[axis] || std::bit_cast<int32_t>(p[3 + axis]) != expected.cell_lower[axis]) return false;
        if (p[6] != expected.entry_faces || p[7] != expected.exit_faces || p[20] != s + 1 ||
            p[21] != camera_dda_active || p[22] != camera_dda_segment || p[23] != camera_dda_trace_magic) return false;
        const auto a = camera_event_compare(read_event(p + 8), witness(expected.entry_event));
        const auto b = camera_event_compare(read_event(p + 14), witness(expected.exit_event));
        if (!a.valid || a.order != 0 || !b.valid || b.order != 0) return false;
    }
    for (uint32_t i = camera_dda_header_words + test.segment_count * camera_dda_segment_words; i < packet_words; ++i)
        if (packet[i] != 0) return false;
    return true;
}
}
