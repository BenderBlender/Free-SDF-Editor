// Слот принадлежит одному лучу в двух последовательных dispatch одной плитки.
// Оба dispatch удерживают те же SRV сцены и атласа. Публикацию разделяет UAV barrier.
static const uint camera_continuation_deferred = 0xfffffffeu;
static const uint camera_continuation_bad_slot = 0xfffffffdu;

inline uint2 camera_cursor_double_words(double value) {
    uint lo, hi;
    asuint(value, lo, hi);
    return uint2(lo, hi);
}

inline void camera_cursor_store(uint address, CameraDdaState state) {
    cameraContinuation.Store4(address, uint4(state.index[0], state.index[1], state.index[2], state.segments));
    cameraContinuation.Store2(address + 16, camera_cursor_double_words(state.entry.numerator_hi));
    cameraContinuation.Store2(address + 24, camera_cursor_double_words(state.entry.numerator_lo));
    cameraContinuation.Store2(address + 32, camera_cursor_double_words(state.entry.denominator));
}

inline double camera_cursor_double(uint address) {
    const uint2 bits = cameraContinuation.Load2(address);
    return asdouble(bits.x, bits.y);
}

inline CameraDdaState camera_cursor_restore(uint address, CameraDdaState state) {
    const uint4 saved = cameraContinuation.Load4(address);
    if (state.status != camera_dda_active || saved.w == 0 || saved.w > state.segment_bound)
        return camera_dda_stop(state, camera_dda_invalid, camera_dda_ownership);
    for (uint axis = 0; axis < 3; ++axis) {
        if (saved[axis] >= state.counts[axis])
            return camera_dda_stop(state, camera_dda_invalid, camera_dda_ownership);
        state.index[axis] = saved[axis];
        state.cell_lower[axis] = camera_dda_face(state.grid, axis, saved[axis]);
    }
    // Entry записан native DDA в этой же неизменяемой сцене. Остальные события,
    // маски и геометрия выводятся заново для исходного луча, текущей сетки и index.
    state.segments = saved.w;
    state.entry.numerator_hi = camera_cursor_double(address + 16);
    state.entry.numerator_lo = camera_cursor_double(address + 24);
    state.entry.denominator = camera_cursor_double(address + 32);
    state.entry.valid = 1;
    return camera_dda_segment_state(state);
}

inline CameraRayHit camera_render_defer(CameraRayHit result, uint slot, uint marker,
                                        CameraDdaState brick, CameraDdaState child) {
    cameraContinuation.Store3(slot + 4, uint3(marker, result.job, result.bricks));
    cameraContinuation.Store4(slot + 16, uint4(result.cells, result.visited, result.depth, cameraSnapshotGeneration));
    camera_cursor_store(slot + 32, brick);
    camera_cursor_store(slot + 72, child);
    cameraContinuation.Store(slot, 1);
    result.status = camera_continuation_deferred;
    return result;
}

inline CameraRayHit camera_render_reject_cursor(CameraRayHit result) {
    result.status = camera_continuation_bad_slot;
    return result;
}
