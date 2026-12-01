#ifndef SDF_ATLAS_DDA_HLSLI
#define SDF_ATLAS_DDA_HLSLI

#include "cell_intersection.hlsli"

// Целочисленный reference traversal сохраняет ранние границы луча: направление
// нельзя нормировать, а точку после грани нельзя толкать на epsilon.
static const uint DDA_MISS = 0u;
static const uint DDA_HIT = 1u;
static const uint DDA_COINCIDENT = 2u;
static const uint DDA_UNRESOLVED = 3u;
static const uint DDA_INVALID = 4u;
static const uint DDA_ACTIVE = 5u;

static const uint DDA_REASON_NONE = 0u;
static const uint DDA_REASON_CROSSING = 1u;
static const uint DDA_REASON_EXACT_BOUNDARY = 2u;
static const uint DDA_REASON_COINCIDENT_CELL = 3u;
static const uint DDA_REASON_OUTSIDE_DOMAIN = 10u;
static const uint DDA_REASON_COMPLETED_DOMAIN = 11u;
static const uint DDA_REASON_GRAZING_DOMAIN = 20u;
static const uint DDA_REASON_MISSING_BRICK = 21u;
static const uint DDA_REASON_BAKE_INVALID = 22u;
static const uint DDA_REASON_CELL_UNRESOLVED = 23u;
static const uint DDA_REASON_TRAVERSAL_BUDGET = 24u;
static const uint DDA_REASON_INVALID_RAY = 30u;
static const uint DDA_REASON_INVALID_METADATA = 31u;
static const uint DDA_REASON_CELL_INVALID = 32u;
static const uint DDA_MAX_SEGMENTS = 64u;

struct DdaRay {
    int origin[3];
    int direction[3];
    uint tau_power;
    uint field_index;
};

struct DdaState {
    int cell[3];
    int t0;
    int t1;
    int exit;
    uint status;
    uint reason;
    // Это число выданных сегментов, а не число Load/solver calls: metadata
    // следующего сегмента может остановить caller до чтения его восьми узлов.
    uint segments;
    uint limit;
};

struct DdaEndpoints {
    uint a_bits[3];
    uint b_bits[3];
    uint valid;
};

#ifdef __cplusplus
static_assert(sizeof(DdaRay) == 32);
#endif

inline bool dda_valid_ray(DdaRay ray) {
    if (ray.tau_power < 12u || ray.tau_power > 24u) return false;
    bool moving = false;
    for (uint axis = 0; axis < 3u; ++axis) {
        if (ray.origin[axis] < -4096 || ray.origin[axis] > 4096 ||
            ray.direction[axis] < -1 || ray.direction[axis] > 1) return false;
        moving = moving || ray.direction[axis] != 0;
    }
    // field_index проверяет владелец metadata; геометрический iterator
    // не должен смешивать отсутствие descriptor с некорректным лучом.
    return moving;
}

inline DdaState dda_empty(uint limit) {
    DdaState state;
    for (uint axis = 0; axis < 3u; ++axis) state.cell[axis] = 0;
    state.t0 = state.t1 = state.exit = 0;
    state.status = DDA_INVALID;
    state.reason = DDA_REASON_INVALID_RAY;
    state.segments = 0u;
    state.limit = limit;
    return state;
}

inline DdaState dda_invalid_state(DdaState state) {
    state.status = DDA_INVALID;
    state.reason = DDA_REASON_INVALID_METADATA;
    state.t0 = state.t1 = 0;
    return state;
}

// Вызывается только после проверки ray. Каждая грань считается от исходного
// origin: целочисленные события не накапливают ошибку предыдущего шага.
inline int dda_axis_event(DdaRay ray, DdaState state, uint axis) {
    if (ray.direction[axis] > 0)
        return 256 * (state.cell[axis] + 1) - ray.origin[axis];
    if (ray.direction[axis] < 0)
        return ray.origin[axis] - 256 * state.cell[axis];
    return 8193;
}

inline DdaState dda_prepare_segment(DdaRay ray, DdaState state) {
    if (state.t0 < 0 || state.t0 >= state.exit || state.exit > 8192)
        return dda_invalid_state(state);
    int end = state.exit;
    for (uint axis = 0; axis < 3u; ++axis) {
        if (state.cell[axis] < 0 || state.cell[axis] >= 14)
            return dda_invalid_state(state);
        int event_time = dda_axis_event(ray, state, axis);
        if (event_time <= state.t0) return dda_invalid_state(state);
        end = event_time < end ? event_time : end;
    }
    if (end <= state.t0 || end - state.t0 > 256) return dda_invalid_state(state);
    state.t1 = end;
    state.status = DDA_ACTIVE;
    state.reason = DDA_REASON_NONE;
    return state;
}

inline DdaState dda_begin_limited(DdaRay ray, uint limit) {
    DdaState state = dda_empty(limit);
    if (!dda_valid_ray(ray) || limit > DDA_MAX_SEGMENTS) return state;
    int entry = 0, exit_time = 8192;
    for (uint axis = 0; axis < 3u; ++axis) {
        int origin = ray.origin[axis], direction = ray.direction[axis];
        if (direction == 0) {
            if (origin < 0 || origin > 3584) {
                state.status = DDA_MISS;
                state.reason = DDA_REASON_OUTSIDE_DOMAIN;
                return state;
            }
        } else {
            int lower = direction > 0 ? -origin : origin - 3584;
            int upper = direction > 0 ? 3584 - origin : origin;
            entry = lower > entry ? lower : entry;
            exit_time = upper < exit_time ? upper : exit_time;
        }
    }
    if (entry > exit_time) {
        state.status = DDA_MISS;
        state.reason = DDA_REASON_OUTSIDE_DOMAIN;
        return state;
    }
    state.t0 = state.t1 = entry;
    state.exit = exit_time;
    if (entry == exit_time) {
        // Нулевой slab может содержать корень, но solver запрещает a=b.
        state.status = DDA_UNRESOLVED;
        state.reason = DDA_REASON_GRAZING_DOMAIN;
        return state;
    }
    for (uint axis = 0; axis < 3u; ++axis) {
        int coordinate = ray.origin[axis] + ray.direction[axis] * entry;
        int index = coordinate / 256;
        if (ray.direction[axis] < 0 && coordinate % 256 == 0) --index;
        if (ray.direction[axis] == 0 && index == 14) index = 13;
        state.cell[axis] = index;
    }
    state = dda_prepare_segment(ray, state);
    if (state.status != DDA_ACTIVE) return state;
    if (limit == 0u) {
        state.status = DDA_UNRESOLVED;
        state.reason = DDA_REASON_TRAVERSAL_BUDGET;
    } else {
        state.segments = 1u;
    }
    return state;
}

inline DdaState dda_begin(DdaRay ray) { return dda_begin_limited(ray, DDA_MAX_SEGMENTS); }

inline DdaState dda_next(DdaRay ray, DdaState state) {
    if (state.status != DDA_ACTIVE) return state;
    if (!dda_valid_ray(ray)) {
        state.status = DDA_INVALID;
        state.reason = DDA_REASON_INVALID_RAY;
        state.t0 = state.t1 = 0;
        return state;
    }
    if (state.t0 < 0 || state.t0 >= state.t1 || state.t1 > state.exit || state.exit > 8192 ||
        state.segments == 0u || state.segments > state.limit || state.limit > DDA_MAX_SEGMENTS)
        return dda_invalid_state(state);
    for (uint axis = 0; axis < 3u; ++axis)
        if (state.cell[axis] < 0 || state.cell[axis] >= 14) return dda_invalid_state(state);
    if (state.t1 == state.exit) {
        state.status = DDA_MISS;
        state.reason = DDA_REASON_COMPLETED_DOMAIN;
        state.t0 = state.t1 = 0;
        return state;
    }
    bool advanced = false;
    for (uint axis = 0; axis < 3u; ++axis) {
        if (ray.direction[axis] != 0 && dda_axis_event(ray, state, axis) == state.t1) {
            state.cell[axis] += ray.direction[axis];
            advanced = true;
        }
    }
    if (!advanced) return dda_invalid_state(state);
    state.t0 = state.t1;
    state = dda_prepare_segment(ray, state);
    if (state.status != DDA_ACTIVE) return state;
    if (state.segments >= state.limit) {
        // Сохраняем именно следующий неизвестный сегмент, а не прячем
        // исчерпание лимита под Miss после уже проверенного префикса.
        state.status = DDA_UNRESOLVED;
        state.reason = DDA_REASON_TRAVERSAL_BUDGET;
    } else {
        ++state.segments;
    }
    return state;
}

inline uint dda_float_bits(float value) {
#ifdef __cplusplus
    return std::bit_cast<uint>(value);
#else
    return asuint(value);
#endif
}

inline DdaEndpoints dda_endpoints(DdaRay ray, DdaState state) {
    DdaEndpoints result;
    result.valid = 0u;
    for (uint axis = 0; axis < 3u; ++axis) result.a_bits[axis] = result.b_bits[axis] = 0u;
    if (state.status != DDA_ACTIVE || !dda_valid_ray(ray) ||
        state.t0 < 0 || state.t0 >= state.t1 || state.t1 > 8192) return result;
    bool different = false;
    for (uint axis = 0; axis < 3u; ++axis) {
        if (state.cell[axis] < 0 || state.cell[axis] >= 14) return result;
        int lower = 256 * state.cell[axis];
        int a = ray.origin[axis] + ray.direction[axis] * state.t0 - lower;
        int b = ray.origin[axis] + ray.direction[axis] * state.t1 - lower;
        if (a < 0 || a > 256 || b < 0 || b > 256) return result;
        // Целые 0..256 и множитель 2^-8 представимы точно в binary32.
        result.a_bits[axis] = dda_float_bits(float(a) * 0.00390625f);
        result.b_bits[axis] = dda_float_bits(float(b) * 0.00390625f);
        different = different || a != b;
    }
    result.valid = different ? 1u : 0u;
    return result;
}

inline uint dda_cell_id(DdaState state) {
    return uint(state.cell[0] + 14 * (state.cell[1] + 14 * state.cell[2]));
}

// Caller вызывает этот helper только для CellHit.status != Miss и текущего
// active сегмента. Локальный Miss требует dda_next, а не завершения всего луча.
inline CellHit dda_global_hit(DdaState state, CellHit local) {
    CellHit result = local;
    uint child_reason = (local.reason & 0xffffu) << 16;
    if (state.status != DDA_ACTIVE || state.t0 < 0 || state.t0 >= state.t1 || state.t1 > 8192) {
        result.status = DDA_INVALID;
        result.reason = DDA_REASON_INVALID_METADATA;
        result.lo = result.hi = 0;
        return result;
    }
    result.lo = double(state.t0);
    result.hi = double(state.t1);
    if (local.status < DDA_HIT || local.status > DDA_INVALID || local.reason > 0xffffu ||
        !cell_finite(local.lo) || !cell_finite(local.hi) || local.lo < 0 ||
        local.hi > 1 || local.lo > local.hi ||
        (local.status == DDA_HIT && local.reason != 1u && local.reason != 2u)) {
        result.status = DDA_INVALID;
        result.reason = child_reason | DDA_REASON_CELL_INVALID;
        return result;
    }
    if (local.status == DDA_COINCIDENT) {
        result.reason = child_reason | DDA_REASON_COINCIDENT_CELL;
        result.hi = result.lo;
        return result;
    }
    CellInterval interval;
    interval.lo = local.lo;
    interval.hi = local.hi;
    interval = cell_add(cell_point(double(state.t0)),
                        cell_mul(cell_point(double(state.t1 - state.t0)), interval));
    result.lo = interval.lo;
    result.hi = interval.hi;
    uint reason = local.status == DDA_HIT ? local.reason :
                  (local.status == DDA_UNRESOLVED ? DDA_REASON_CELL_UNRESOLVED : DDA_REASON_CELL_INVALID);
    result.reason = child_reason | reason;
    return result;
}

#endif
