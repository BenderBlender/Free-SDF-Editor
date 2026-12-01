#ifndef SDF_CAMERA_DDA_HLSLI
#define SDF_CAMERA_DDA_HLSLI

#include "camera_event.hlsli"

static const uint camera_dda_active = 0;
static const uint camera_dda_miss = 1;
static const uint camera_dda_grazing = 2;
static const uint camera_dda_done = 3;
static const uint camera_dda_invalid = 4;
static const uint camera_dda_unresolved = 5;

static const uint camera_dda_segment = 0;
static const uint camera_dda_outside = 1;
static const uint camera_dda_zero_slab = 2;
static const uint camera_dda_finished = 3;
static const uint camera_dda_invalid_ray = 10;
static const uint camera_dda_invalid_grid = 11;
static const uint camera_dda_event_arithmetic = 12;
static const uint camera_dda_ownership = 13;
static const uint camera_dda_nonprogress = 14;
static const uint camera_dda_segment_budget = 20;

struct CameraRayBits {
    uint origin[3];
    uint direction[3];
    uint near_bits;
    uint far_bits;
};

struct CameraDdaGrid {
    int lower[3];
    int upper[3];
    uint pitch;
};

struct CameraDdaState {
    CameraRayBits ray;
    CameraDdaGrid grid;
    double origin[3];
    double direction[3];
    uint counts[3];
    uint index[3];
    int cell_lower[3];
    CameraEvent entry;
    CameraEvent exit;
    CameraEvent domain_exit;
    uint entry_faces;
    uint exit_faces;
    uint status;
    uint reason;
    uint segments;
    uint segment_bound;
};

struct CameraDdaIndex { uint index; uint valid; };
struct CameraDdaMask { uint mask; uint valid; };

inline uint camera_dda_unsigned(int value) {
#ifdef __cplusplus
    return std::bit_cast<uint>(value);
#else
    return asuint(value);
#endif
}

inline int camera_dda_signed(uint value) {
#ifdef __cplusplus
    return std::bit_cast<std::int32_t>(value);
#else
    return asint(value);
#endif
}

inline int camera_dda_face(CameraDdaGrid grid, uint axis, uint face_index) {
    // После проверки grid: face_index*pitch <= extent <= UINT_MAX.
    // Unsigned сложение задаёт точные биты signed грани даже через ноль;
    // signed lower + index*pitch могло бы переполниться до сложения.
    const uint offset = face_index * grid.pitch;
    return camera_dda_signed(camera_dda_unsigned(grid.lower[axis]) + offset);
}

inline CameraDdaState camera_dda_empty() {
    CameraDdaState state;
    for (uint axis = 0; axis < 3; ++axis) {
        state.ray.origin[axis] = state.ray.direction[axis] = 0;
        state.grid.lower[axis] = state.grid.upper[axis] = 0;
        state.origin[axis] = state.direction[axis] = 0;
        state.counts[axis] = state.index[axis] = 0;
        state.cell_lower[axis] = 0;
    }
    state.ray.near_bits = state.ray.far_bits = 0;
    state.grid.pitch = 0;
    state.entry = state.exit = state.domain_exit = camera_event_invalid();
    state.entry_faces = state.exit_faces = 0;
    state.status = camera_dda_invalid;
    state.reason = camera_dda_invalid_ray;
    state.segments = state.segment_bound = 0;
    return state;
}

inline CameraDdaState camera_dda_stop(CameraDdaState state, uint status, uint reason) {
    state.status = status;
    state.reason = reason;
    state.entry_faces = state.exit_faces = 0;
    return state;
}

inline CameraEventOrder camera_dda_position_order(CameraDdaState state, uint axis,
                                                  CameraEvent time, int face) {
    CameraEventOrder result;
    result.valid = 1;
    result.order = 0;
    if (state.direction[axis] == 0) {
        // Raw binary32 и int32 точно представимы в double. Никакого
        // вычисления rounded P(t) для stationary координаты не требуется.
        const double origin = state.origin[axis];
        result.order = origin < double(face) ? -1 : origin > double(face) ? 1 : 0;
        return result;
    }
    const CameraEvent crossing = camera_event_face(face, state.ray.origin[axis],
                                                   state.ray.direction[axis]);
    result = camera_event_compare(time, crossing);
    // P(t)-face = D*(t-crossing): отрицательный D обращает сравнение.
    if (state.direction[axis] < 0) result.order = -result.order;
    return result;
}

inline CameraDdaIndex camera_dda_initial_index(CameraDdaState state, uint axis) {
    CameraDdaIndex result;
    result.index = 0;
    result.valid = 0;
    const uint count = state.counts[axis];
    if (state.direction[axis] == 0 && state.origin[axis] == double(state.grid.upper[axis])) {
        result.index = count - 1;
        result.valid = 1;
        return result;
    }

    // Ищем первую cell с upper>P(entry); для D<0 допускаем upper==P(entry).
    // Именно это различает directional ownership без floor rounded точки.
    uint low = 0;
    uint high = count;
    for (uint iteration = 0; iteration < 32 && low < high; ++iteration) {
        const uint middle = low + (high - low) / 2;
        const int upper = camera_dda_face(state.grid, axis, middle + 1);
        const CameraEventOrder order = camera_dda_position_order(state, axis, state.entry, upper);
        if (order.valid == 0) return result;
        const bool after = order.order > 0 ||
                           (order.order == 0 && state.direction[axis] >= 0);
        if (after) low = middle + 1;
        else high = middle;
    }
    if (low != high || low >= count) return result;
    result.index = low;
    result.valid = 1;
    return result;
}

inline CameraDdaMask camera_dda_mask(CameraDdaState state, CameraEvent time) {
    CameraDdaMask result;
    result.mask = 0;
    result.valid = 0;
    for (uint axis = 0; axis < 3; ++axis) {
        const int lower = state.cell_lower[axis];
        const int upper = camera_dda_face(state.grid, axis, state.index[axis] + 1);
        const CameraEventOrder lo = camera_dda_position_order(state, axis, time, lower);
        const CameraEventOrder hi = camera_dda_position_order(state, axis, time, upper);
        if (lo.valid == 0 || hi.valid == 0 || lo.order < 0 || hi.order > 0) return result;
        if (lo.order == 0) result.mask |= 1u << (2 * axis);
        if (hi.order == 0) result.mask |= 1u << (2 * axis + 1);
    }
    result.valid = 1;
    return result;
}

inline CameraEvent camera_dda_outgoing_event(CameraDdaState state, uint axis) {
    const uint face_index = state.index[axis] + (state.direction[axis] > 0 ? 1u : 0u);
    return camera_event_face(camera_dda_face(state.grid, axis, face_index),
                             state.ray.origin[axis], state.ray.direction[axis]);
}

inline CameraDdaState camera_dda_segment_state(CameraDdaState state) {
    state.exit = state.domain_exit;
#ifdef SDF_CAMERA_NATIVE_FACE_MASKS
    uint outgoing_faces = 0;
    uint stationary_axes = 0;
#endif
    for (uint axis = 0; axis < 3; ++axis) {
        if (state.direction[axis] == 0) {
#ifdef SDF_CAMERA_NATIVE_FACE_MASKS
            stationary_axes |= 3u << (2 * axis);
#endif
            continue;
        }
        const CameraEvent next = camera_dda_outgoing_event(state, axis);
        const CameraEventOrder order = camera_event_compare(next, state.exit);
        if (order.valid == 0)
            return camera_dda_stop(state, camera_dda_invalid, camera_dda_event_arithmetic);
#ifdef SDF_CAMERA_NATIVE_FACE_MASKS
        // При новом минимуме прежние грани лежат позже. Равенство включает
        // все грани ребра/угла, в том числе когда far точно на границе.
        const uint face = 1u << (2 * axis + (state.direction[axis] > 0 ? 1u : 0u));
        if (order.order < 0) outgoing_faces = face;
        else if (order.order == 0) outgoing_faces |= face;
#endif
        if (order.order < 0) state.exit = next;
    }
    const CameraEventOrder progress = camera_event_compare(state.exit, state.entry);
    if (progress.valid == 0)
        return camera_dda_stop(state, camera_dda_invalid, camera_dda_event_arithmetic);
    if (progress.order <= 0)
        return camera_dda_stop(state, camera_dda_invalid, camera_dda_nonprogress);
#ifdef SDF_CAMERA_NATIVE_FACE_MASKS
    // После advance вход принадлежит общей грани предыдущего сегмента.
    // Первый сегмент может начинаться внутри ячейки или на внешнем ребре.
    if (state.segments == 1) {
        const CameraDdaMask first_entry = camera_dda_mask(state, state.entry);
        if (!first_entry.valid)
            return camera_dda_stop(state, camera_dda_invalid, camera_dda_ownership);
        state.entry_faces = first_entry.mask;
    }
    state.exit_faces = outgoing_faces | (state.entry_faces & stationary_axes);
#else
    const CameraDdaMask entry_mask = camera_dda_mask(state, state.entry);
    const CameraDdaMask exit_mask = camera_dda_mask(state, state.exit);
    if (entry_mask.valid == 0 || exit_mask.valid == 0)
        return camera_dda_stop(state, camera_dda_invalid, camera_dda_ownership);
    state.entry_faces = entry_mask.mask;
    state.exit_faces = exit_mask.mask;
#endif
    state.status = camera_dda_active;
    state.reason = camera_dda_segment;
    return state;
}

inline CameraDdaState camera_dda_begin(CameraRayBits ray, CameraDdaGrid grid) {
    CameraDdaState state = camera_dda_empty();
    state.ray = ray;
    state.grid = grid;
    const CameraRawNumber near_value = camera_event_decode(ray.near_bits);
    const CameraRawNumber far_value = camera_event_decode(ray.far_bits);
    if (near_value.valid == 0 || far_value.valid == 0 || near_value.value < 0 ||
        near_value.value > far_value.value)
        return camera_dda_stop(state, camera_dda_invalid, camera_dda_invalid_ray);
    bool moving = false;
    for (uint axis = 0; axis < 3; ++axis) {
        const CameraRawNumber origin = camera_event_decode(ray.origin[axis]);
        const CameraRawNumber direction = camera_event_decode(ray.direction[axis]);
        if (origin.valid == 0 || direction.valid == 0)
            return camera_dda_stop(state, camera_dda_invalid, camera_dda_invalid_ray);
        state.origin[axis] = origin.value;
        state.direction[axis] = direction.value;
        moving = moving || direction.value != 0;
    }
    if (!moving) return camera_dda_stop(state, camera_dda_invalid, camera_dda_invalid_ray);
    if (grid.pitch != 1 && grid.pitch != 7)
        return camera_dda_stop(state, camera_dda_invalid, camera_dda_invalid_grid);

    // 1+sum(count-1) не теряет два допустимых значения у UINT_MAX,
    // в отличие от сначала переполняющегося sum(count), затем -2.
    state.segment_bound = 1;
    for (uint axis = 0; axis < 3; ++axis) {
        if (grid.lower[axis] >= grid.upper[axis])
            return camera_dda_stop(state, camera_dda_invalid, camera_dda_invalid_grid);
        const uint extent = camera_dda_unsigned(grid.upper[axis]) - camera_dda_unsigned(grid.lower[axis]);
        if (extent % grid.pitch != 0)
            return camera_dda_stop(state, camera_dda_invalid, camera_dda_invalid_grid);
        state.counts[axis] = extent / grid.pitch;
        const uint extra = state.counts[axis] - 1;
        if (extra > 0xffffffffu - state.segment_bound)
            return camera_dda_stop(state, camera_dda_invalid, camera_dda_invalid_grid);
        state.segment_bound += extra;
    }

    state.entry = camera_event_parameter(ray.near_bits);
    state.domain_exit = camera_event_parameter(ray.far_bits);
    for (uint axis = 0; axis < 3; ++axis) {
        if (state.direction[axis] == 0) {
            if (state.origin[axis] < double(grid.lower[axis]) ||
                state.origin[axis] > double(grid.upper[axis]))
                return camera_dda_stop(state, camera_dda_miss, camera_dda_outside);
            continue;
        }
        const bool positive = state.direction[axis] > 0;
        const CameraEvent axis_entry = camera_event_face(positive ? grid.lower[axis] : grid.upper[axis],
                                                         ray.origin[axis], ray.direction[axis]);
        const CameraEvent axis_exit = camera_event_face(positive ? grid.upper[axis] : grid.lower[axis],
                                                        ray.origin[axis], ray.direction[axis]);
        const CameraEventOrder entry_order = camera_event_compare(axis_entry, state.entry);
        const CameraEventOrder exit_order = camera_event_compare(axis_exit, state.domain_exit);
        if (entry_order.valid == 0 || exit_order.valid == 0)
            return camera_dda_stop(state, camera_dda_invalid, camera_dda_event_arithmetic);
        if (entry_order.order > 0) state.entry = axis_entry;
        if (exit_order.order < 0) state.domain_exit = axis_exit;
    }
    state.exit = state.domain_exit;
    const CameraEventOrder slab = camera_event_compare(state.entry, state.domain_exit);
    if (slab.valid == 0)
        return camera_dda_stop(state, camera_dda_invalid, camera_dda_event_arithmetic);
    if (slab.order > 0) return camera_dda_stop(state, camera_dda_miss, camera_dda_outside);
    if (slab.order == 0) return camera_dda_stop(state, camera_dda_grazing, camera_dda_zero_slab);

    for (uint axis = 0; axis < 3; ++axis) {
        const CameraDdaIndex index = camera_dda_initial_index(state, axis);
        if (index.valid == 0)
            return camera_dda_stop(state, camera_dda_invalid, camera_dda_ownership);
        state.index[axis] = index.index;
        state.cell_lower[axis] = camera_dda_face(grid, axis, index.index);
    }
    state.segments = 1;
    return camera_dda_segment_state(state);
}

inline CameraDdaState camera_dda_advance(CameraDdaState state) {
    if (state.status != camera_dda_active) return state;
    // Закрытый текущий сегмент уже отдан caller: его правый endpoint можно
    // принять как Hit, не вызывая advance и не читая следующую cell.
    const CameraEventOrder end = camera_event_compare(state.exit, state.domain_exit);
    if (end.valid == 0)
        return camera_dda_stop(state, camera_dda_invalid, camera_dda_event_arithmetic);
    if (end.order > 0)
        return camera_dda_stop(state, camera_dda_invalid, camera_dda_nonprogress);
    if (end.order == 0) return camera_dda_stop(state, camera_dda_done, camera_dda_finished);
    if (state.segments >= state.segment_bound)
        return camera_dda_stop(state, camera_dda_unresolved, camera_dda_segment_budget);

    bool advanced = false;
#ifdef SDF_CAMERA_NATIVE_FACE_MASKS
    state.entry_faces = state.exit_faces;
#endif
    for (uint axis = 0; axis < 3; ++axis) {
        if (state.direction[axis] == 0) continue;
#ifdef SDF_CAMERA_NATIVE_FACE_MASKS
        // Только native begin/advance формируют это состояние. Меняется
        // ориентация пересечённой грани; неподвижные оси сохраняют свои биты.
        const uint face_shift = 2 * axis;
        const uint outgoing = (state.direction[axis] > 0 ? 2u : 1u) << face_shift;
        if ((state.exit_faces & outgoing) == 0) continue;
        state.entry_faces ^= 3u << face_shift;
#else
        const CameraEvent next = camera_dda_outgoing_event(state, axis);
        const CameraEventOrder order = camera_event_compare(next, state.exit);
        if (order.valid == 0)
            return camera_dda_stop(state, camera_dda_invalid, camera_dda_event_arithmetic);
        if (order.order < 0)
            return camera_dda_stop(state, camera_dda_invalid, camera_dda_nonprogress);
        if (order.order != 0) continue;
#endif
        if (state.direction[axis] > 0) {
            if (state.index[axis] >= state.counts[axis] - 1)
                return camera_dda_stop(state, camera_dda_invalid, camera_dda_ownership);
            state.index[axis] += 1;
        } else {
            if (state.index[axis] == 0)
                return camera_dda_stop(state, camera_dda_invalid, camera_dda_ownership);
            state.index[axis] -= 1;
        }
        state.cell_lower[axis] = camera_dda_face(state.grid, axis, state.index[axis]);
        advanced = true;
    }
    if (!advanced)
        return camera_dda_stop(state, camera_dda_invalid, camera_dda_nonprogress);
    state.entry = state.exit;
    state.segments += 1;
    return camera_dda_segment_state(state);
}

#endif
