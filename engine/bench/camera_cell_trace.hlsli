#ifndef SDF_CAMERA_CELL_TRACE_HLSLI
#define SDF_CAMERA_CELL_TRACE_HLSLI

#include "../shaders/camera_cell.hlsli"

#ifdef __cplusplus
#include <bit>
#include <cstdint>
#endif

static const uint camera_cell_input_words = 32;
static const uint camera_cell_packet_words = 138;
static const uint camera_cell_packet_magic = 0x43434c31u; // CCL1
static const uint camera_cell_packet_version = 1u;
static const uint camera_cell_kind_trace = 0u;
static const uint camera_cell_kind_mul = 1u;
static const uint camera_cell_mul_used_words = 14u;

// Фиксированный wire format: CPU и GPU записывают сырые IEEE-754 биты,
// иначе JSON decimal roundtrip скроет расхождение соседних границ.
static const uint camera_cell_off_prepare = 4u;
static const uint camera_cell_off_zero_faces = 8u;
static const uint camera_cell_off_zero_controls = 9u;
static const uint camera_cell_off_hit = 10u;
static const uint camera_cell_off_event_entry = 32u;
static const uint camera_cell_off_event_exit = 39u;
static const uint camera_cell_off_time_entry = 46u;
static const uint camera_cell_off_time_exit = 50u;
static const uint camera_cell_off_point_a = 54u;
static const uint camera_cell_off_point_b = 66u;
static const uint camera_cell_off_controls = 78u;
static const uint camera_cell_off_hit_time = 94u;
static const uint camera_cell_off_local_position = 98u;
static const uint camera_cell_off_position = 110u;
static const uint camera_cell_off_provenance_entry = 122u;
static const uint camera_cell_off_provenance_exit = 129u;
static const uint camera_cell_off_provenance_u = 136u;

// Любой singleton-ноль Bernstein control должен быть доказан арифметикой
// интервалов; округлённая оценка около нуля права на такой бит не даёт.
inline uint camera_cell_zero_control_mask(CellNode controls) {
    uint mask = 0;
    for (uint i = 0; i < 4; ++i)
        if (controls.b[i].lo == 0 && controls.b[i].hi == 0) mask |= 1u << i;
    return mask;
}

inline bool camera_cell_trace_same_double(double a, double b) {
#ifdef __cplusplus
    return std::bit_cast<std::uint64_t>(a) == std::bit_cast<std::uint64_t>(b);
#else
    uint al, ah, bl, bh;
    asuint(a, al, ah); asuint(b, bl, bh);
    return al == bl && ah == bh;
#endif
}

#endif
