#pragma once
#include "../shaders/camera_quotient.hlsli"
#include <array>
#include <bit>
#include <cstdint>

namespace camera_quotient_fixture {
struct CameraQuotientCase {
    const char* name;
    uint32_t descriptor[4];
    uint32_t seeded;
    uint64_t seed_bits;
    uint32_t expected_valid, expected_reason, expected_steps;
    uint64_t expected_lo_bits, expected_hi_bits;
};
#include "camera_quotient_cases.inc"

inline CameraEvent make(const uint32_t* words) {
    if (words[0] == 0) return camera_event_face(std::bit_cast<int32_t>(words[1]), words[2], words[3]);
    if (words[0] == 1) return camera_event_parameter(words[2]);
    return camera_event_invalid();
}

inline std::array<uint32_t, 12> cpu_packet(const CameraQuotientCase& test, uint32_t index) {
    const auto event = make(test.descriptor);
    const auto result = test.seeded
        ? camera_event_interval_seeded(event, std::bit_cast<double>(test.seed_bits))
        : camera_event_interval(event);
    std::array<uint32_t, 12> out{};
    out[0] = result.valid; out[1] = result.reason; out[2] = result.steps;
    const uint64_t lo = std::bit_cast<uint64_t>(result.lo), hi = std::bit_cast<uint64_t>(result.hi);
    out[4] = uint32_t(lo); out[5] = uint32_t(lo >> 32);
    out[6] = uint32_t(hi); out[7] = uint32_t(hi >> 32);
    out[8] = index; out[9] = 0xc011d17eu;
    return out;
}

inline bool verify(const CameraQuotientCase& test, const std::array<uint32_t, 12>& packet, uint32_t index) {
    if (packet[0] != test.expected_valid || packet[1] != test.expected_reason || packet[2] > 4 ||
        (test.expected_steps != UINT32_MAX && packet[2] != test.expected_steps) ||
        packet[3] != 0 || packet[8] != index || packet[9] != 0xc011d17eu ||
        packet[10] != 0 || packet[11] != 0) return false;
    const uint64_t lo = uint64_t(packet[4]) | (uint64_t(packet[5]) << 32);
    const uint64_t hi = uint64_t(packet[6]) | (uint64_t(packet[7]) << 32);
    // Oracle задаёт соседнюю минимальную огибающую exact rational и канонический +0.
    // Побитовое CPU/GPU равенство проверяется дополнительно всем пакетом.
    return lo == test.expected_lo_bits && hi == test.expected_hi_bits;
}
}
