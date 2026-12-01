#pragma once
#include "../shaders/camera_event.hlsli"
#include <array>
#include <bit>
#include <cstdint>

namespace camera_event_fixture {
struct CameraEventCase {
    const char* name;
    uint32_t a[4], b[4];
    uint32_t expected_valid;
    int32_t expected_order;
    uint32_t decode_valid_mask;
    uint64_t decoded_bits[4];
};
#include "camera_event_cases.inc"

inline CameraEvent make(const uint32_t* words) {
    if (words[0] == 0) return camera_event_face(std::bit_cast<int32_t>(words[1]), words[2], words[3]);
    if (words[0] == 1) return camera_event_parameter(words[2]);
    return camera_event_invalid();
}

inline std::array<uint32_t, 16> cpu_packet(const CameraEventCase& test, uint32_t index) {
    std::array<uint32_t, 16> out{};
    const auto a = make(test.a), b = make(test.b);
    const auto order = camera_event_compare(a, b);
    out[0] = order.valid;
    out[1] = std::bit_cast<uint32_t>(order.order);
    out[2] = a.valid; out[3] = b.valid;
    const uint32_t bits[]{test.a[2], test.a[3], test.b[2], test.b[3]};
    for (uint32_t i = 0; i < 4; ++i) {
        const auto decoded = camera_event_decode(bits[i]);
        out[4] |= decoded.valid << i;
        const uint64_t raw = std::bit_cast<uint64_t>(decoded.value);
        out[6 + 2 * i] = uint32_t(raw);
        out[7 + 2 * i] = uint32_t(raw >> 32);
    }
    out[14] = index;
    out[15] = 0xc011faceu;
    return out;
}

inline bool verify(const CameraEventCase& test, std::array<uint32_t, 16> out, uint32_t index) {
    if (out[0] != test.expected_valid || std::bit_cast<int32_t>(out[1]) != test.expected_order ||
        out[4] != test.decode_valid_mask || out[5] != 0 || out[14] != index || out[15] != 0xc011faceu) return false;
    for (uint32_t i = 0; i < 4; ++i) {
        const uint64_t raw = uint64_t(out[6 + 2 * i]) | (uint64_t(out[7 + 2 * i]) << 32);
        if (raw != test.decoded_bits[i]) return false;
    }
    for (uint32_t i = 0; i < 2; ++i) {
        const auto* descriptor = i == 0 ? test.a : test.b;
        const uint32_t mask = test.decode_valid_mask >> (2 * i);
        const bool valid = descriptor[0] == 0 ? (mask & 3) == 3 && (descriptor[3] & 0x7fffffffu) != 0 :
                           descriptor[0] == 1 ? (mask & 1) != 0 : false;
        if (out[2 + i] != uint32_t(valid)) return false;
    }
    return true;
}
}
