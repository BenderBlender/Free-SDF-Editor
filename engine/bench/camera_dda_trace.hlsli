#ifndef SDF_CAMERA_DDA_TRACE_HLSLI
#define SDF_CAMERA_DDA_TRACE_HLSLI

#include "../shaders/camera_dda.hlsli"

static const uint camera_dda_header_words = 16;
static const uint camera_dda_segment_words = 24;
static const uint camera_dda_trace_magic = 0xcaddaf01u;

inline bool camera_dda_same_double(double a, double b) {
#ifdef __cplusplus
    return std::bit_cast<std::uint64_t>(a) == std::bit_cast<std::uint64_t>(b);
#else
    uint al, ah, bl, bh;
    asuint(a, al, ah); asuint(b, bl, bh);
    return al == bl && ah == bh;
#endif
}

inline bool camera_dda_same_event(CameraEvent a, CameraEvent b) {
    return a.valid == b.valid && camera_dda_same_double(a.numerator_hi, b.numerator_hi) &&
        camera_dda_same_double(a.numerator_lo, b.numerator_lo) &&
        camera_dda_same_double(a.denominator, b.denominator);
}

// Проверяем все поля terminal state: advance не должен портить даже raw input
// или знак нуля. Сравнение байтов C++ struct включило бы незначащий padding.
inline bool camera_dda_terminal_unchanged(CameraDdaState a, CameraDdaState b) {
    bool same = a.ray.near_bits == b.ray.near_bits && a.ray.far_bits == b.ray.far_bits &&
        a.grid.pitch == b.grid.pitch && a.entry_faces == b.entry_faces && a.exit_faces == b.exit_faces &&
        a.status == b.status && a.reason == b.reason && a.segments == b.segments &&
        a.segment_bound == b.segment_bound && camera_dda_same_event(a.entry, b.entry) &&
        camera_dda_same_event(a.exit, b.exit) && camera_dda_same_event(a.domain_exit, b.domain_exit);
    for (uint axis = 0; axis < 3; ++axis) {
        same = same && a.ray.origin[axis] == b.ray.origin[axis] &&
            a.ray.direction[axis] == b.ray.direction[axis] &&
            a.grid.lower[axis] == b.grid.lower[axis] && a.grid.upper[axis] == b.grid.upper[axis] &&
            a.counts[axis] == b.counts[axis] && a.index[axis] == b.index[axis] &&
            a.cell_lower[axis] == b.cell_lower[axis] &&
            camera_dda_same_double(a.origin[axis], b.origin[axis]) &&
            camera_dda_same_double(a.direction[axis], b.direction[axis]);
    }
    return same;
}
#endif
