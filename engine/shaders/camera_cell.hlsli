#ifndef SDF_CAMERA_CELL_HLSLI
#define SDF_CAMERA_CELL_HLSLI

#include "camera_dda.hlsli"
#include "camera_quotient.hlsli"
#include "cell_intersection.hlsli"

#ifdef __cplusplus
#define CAMERA_CELL_OUT(Type) Type&
#else
#define CAMERA_CELL_OUT(Type) out Type
#endif

// Общий cell_bound_mul сохраняет tiny произведения и внутри cell_search;
// отдельный guard только в adapter не защитил бы subdivision от ложного нуля.
#ifdef __cplusplus
#ifdef _MSC_VER
#pragma float_control(precise, on, push)
#pragma fp_contract(off)
#endif
#endif

static const uint camera_cell_invalid_state = 100;
static const uint camera_cell_invalid_ray = 101;
static const uint camera_cell_invalid_grid = 102;
static const uint camera_cell_invalid_event = 103;
static const uint camera_cell_invalid_membership = 104;
static const uint camera_cell_invalid_mask = 105;
static const uint camera_cell_empty_coordinate = 106;
static const uint camera_cell_entry_quotient = 120;
static const uint camera_cell_exit_quotient = 121;
static const uint camera_cell_coordinate_arithmetic = 122;
static const uint camera_cell_mapping_arithmetic = 123;
static const uint camera_cell_invalid_search_result = 124;

static const uint camera_cell_provenance_none = 0;
static const uint camera_cell_provenance_entry = 1;
static const uint camera_cell_provenance_exit = 2;
static const uint camera_cell_provenance_dyadic = 3;

struct CameraCellPoint { CellInterval axis[3]; };
struct CameraCellProvenance {
    uint kind;
    CameraEvent entry;
    CameraEvent exit;
    double u;
};
struct CameraCellSegment {
    uint valid;
    uint status;
    uint reason;
    uint detail;
    int cell_lower[3];
    CameraEvent entry;
    CameraEvent exit;
    CellInterval entry_time;
    CellInterval exit_time;
    CameraCellPoint a;
    CameraCellPoint b;
};
struct CameraCellHit {
    CellHit local;
    uint detail;
    uint cells;
    int cell_lower[3];
    uint enclosure_valid;
    CellInterval time;
    CameraCellPoint local_position;
    CameraCellPoint position;
    CameraCellProvenance provenance;
};

inline CellInterval camera_cell_sub(CellInterval a, CellInterval b) {
    CellInterval negative;
    negative.lo = -b.hi;
    negative.hi = -b.lo;
    return cell_add(a, negative);
}

inline CameraCellPoint camera_cell_point(CellInterval x, CellInterval y, CellInterval z) {
    CameraCellPoint result;
    result.axis[0] = x; result.axis[1] = y; result.axis[2] = z;
    return result;
}

inline CameraCellSegment camera_cell_empty_segment() {
    CameraCellSegment result;
    result.valid = 0;
    result.status = 4;
    result.reason = camera_cell_invalid_state;
    result.detail = 0;
    result.entry = result.exit = camera_event_invalid();
    result.entry_time = result.exit_time = cell_point(0);
    for (uint axis = 0; axis < 3; ++axis) {
        result.cell_lower[axis] = 0;
        result.a.axis[axis] = result.b.axis[axis] = cell_point(0);
    }
    return result;
}

inline CameraCellHit camera_cell_empty_hit() {
    CameraCellHit result;
    result.local = cell_result(4, camera_cell_invalid_state, 0, 0, 0, 1);
    result.detail = result.cells = result.enclosure_valid = 0;
    result.time = cell_point(0);
    result.provenance.kind = camera_cell_provenance_none;
    result.provenance.entry = result.provenance.exit = camera_event_invalid();
    result.provenance.u = 0;
    for (uint axis = 0; axis < 3; ++axis) {
        result.cell_lower[axis] = 0;
        result.local_position.axis[axis] = result.position.axis[axis] = cell_point(0);
    }
    return result;
}

inline bool camera_cell_same_event(CameraEvent a, CameraEvent b) {
    return a.valid != 0 && b.valid != 0 && a.numerator_hi == b.numerator_hi &&
           a.numerator_lo == b.numerator_lo && a.denominator == b.denominator;
}

inline bool camera_cell_factory_event(CameraDdaState state, CameraEvent event) {
    // До exact compare подтверждаем домен EFT самими factory representation.
    // Проверка finite сама по себе не разрешает произвольные double events.
    if (camera_cell_same_event(event, camera_event_parameter(state.ray.near_bits)) ||
        camera_cell_same_event(event, camera_event_parameter(state.ray.far_bits))) return true;
    for (uint axis = 0; axis < 3; ++axis) {
        if (state.direction[axis] == 0) continue;
        const CameraEvent lower = camera_event_face(state.cell_lower[axis],
            state.ray.origin[axis], state.ray.direction[axis]);
        const CameraEvent upper = camera_event_face(
            camera_dda_face(state.grid, axis, state.index[axis] + 1),
            state.ray.origin[axis], state.ray.direction[axis]);
        if (camera_cell_same_event(event, lower) || camera_cell_same_event(event, upper)) return true;
    }
    return false;
}

// Внутренний хвост: raw/grid/factory/progress/membership/masks уже доказаны.
// Арифметика и частичные результаты отказов одинаковы для обоих входов.
inline CameraCellSegment camera_cell_prepare_endpoints(CameraDdaState state) {
    CameraCellSegment result = camera_cell_empty_segment();
    result.reason = camera_cell_invalid_mask;
    const CameraEventInterval entry_time = camera_event_interval(state.entry);
    const CameraEventInterval exit_time = camera_event_interval(state.exit);
    result.status = 3;
    if (entry_time.valid == 0 || exit_time.valid == 0) {
        result.reason = entry_time.valid == 0 ? camera_cell_entry_quotient : camera_cell_exit_quotient;
        result.detail = entry_time.valid == 0 ? entry_time.reason : exit_time.reason;
        return result;
    }
    result.entry_time.lo = entry_time.lo; result.entry_time.hi = entry_time.hi;
    result.exit_time.lo = exit_time.lo; result.exit_time.hi = exit_time.hi;
    if (!cell_valid_interval(result.entry_time) || !cell_valid_interval(result.exit_time)) {
        result.reason = camera_cell_coordinate_arithmetic;
        return result;
    }
    for (uint endpoint = 0; endpoint < 2; ++endpoint) {
        CellInterval time = result.entry_time;
        if (endpoint != 0) time = result.exit_time;
        const uint faces = endpoint == 0 ? state.entry_faces : state.exit_faces;
        for (uint axis = 0; axis < 3; ++axis) {
            CellInterval coordinate;
            if ((faces & (1u << (2 * axis))) != 0) coordinate = cell_point(0);
            else if ((faces & (1u << (2 * axis + 1))) != 0) coordinate = cell_point(1);
            else {
                coordinate = cell_add(cell_add(cell_point(state.origin[axis]),
                    cell_mul(cell_point(state.direction[axis]), time)),
                    cell_point(-double(state.cell_lower[axis])));
                if (!cell_valid_interval(coordinate)) {
                    result.reason = camera_cell_coordinate_arithmetic;
                    return result;
                }
                coordinate.lo = coordinate.lo < 0 ? 0 : coordinate.lo;
                coordinate.hi = coordinate.hi > 1 ? 1 : coordinate.hi;
                if (coordinate.lo > coordinate.hi) {
                    result.status = 4;
                    result.reason = camera_cell_empty_coordinate;
                    return result;
                }
            }
            if (endpoint == 0) result.a.axis[axis] = coordinate;
            else result.b.axis[axis] = coordinate;
        }
    }
    for (uint axis = 0; axis < 3; ++axis) result.cell_lower[axis] = state.cell_lower[axis];
    result.entry = state.entry; result.exit = state.exit;
    result.valid = 1;
    result.status = result.reason = result.detail = 0;
    return result;
}

// Только неизменённая цепочка camera_dda_begin -> camera_dda_advance с pitch1.
// Active-флаг из внешнего packet не является доказательством этого контракта.
inline CameraCellSegment camera_cell_prepare_native(CameraDdaState state) {
    CameraCellSegment refused = camera_cell_empty_segment();
    if (state.status != camera_dda_active || state.reason != camera_dda_segment) return refused;
    if (state.grid.pitch != 1) {
        refused.reason = camera_cell_invalid_grid;
        return refused;
    }
    return camera_cell_prepare_endpoints(state);
}

inline CameraCellSegment camera_cell_prepare(CameraDdaState state) {
    CameraCellSegment result = camera_cell_empty_segment();
    if (state.status != camera_dda_active) return result;
    const CameraRawNumber near_value = camera_event_decode(state.ray.near_bits);
    const CameraRawNumber far_value = camera_event_decode(state.ray.far_bits);
    result.reason = camera_cell_invalid_ray;
    if (near_value.valid == 0 || far_value.valid == 0 || near_value.value < 0 ||
        near_value.value > far_value.value) return result;
    bool moving = false;
    for (uint axis = 0; axis < 3; ++axis) {
        const CameraRawNumber origin = camera_event_decode(state.ray.origin[axis]);
        const CameraRawNumber direction = camera_event_decode(state.ray.direction[axis]);
        if (origin.valid == 0 || direction.valid == 0 ||
            state.origin[axis] != origin.value || state.direction[axis] != direction.value) return result;
        moving = moving || direction.value != 0;
    }
    if (!moving) return result;

    result.reason = camera_cell_invalid_grid;
    if (state.grid.pitch != 1) return result;
    uint bound = 1;
    for (uint axis = 0; axis < 3; ++axis) {
        if (state.grid.lower[axis] >= state.grid.upper[axis]) return result;
        const uint extent = camera_dda_unsigned(state.grid.upper[axis]) -
                            camera_dda_unsigned(state.grid.lower[axis]);
        if (state.counts[axis] != extent || state.index[axis] >= extent) return result;
        if (extent - 1 > 0xffffffffu - bound) return result;
        bound += extent - 1;
        if (state.cell_lower[axis] != camera_dda_face(state.grid, axis, state.index[axis])) return result;
    }
    if (state.segment_bound != bound || state.segments == 0 || state.segments > bound) return result;

    result.reason = camera_cell_invalid_event;
    if (!camera_cell_factory_event(state, state.entry) ||
        !camera_cell_factory_event(state, state.exit)) return result;
    const CameraEventOrder progress = camera_event_compare(state.entry, state.exit);
    const CameraEventOrder near_order = camera_event_compare(
        camera_event_parameter(state.ray.near_bits), state.entry);
    const CameraEventOrder far_order = camera_event_compare(
        state.exit, camera_event_parameter(state.ray.far_bits));
    if (progress.valid == 0 || progress.order >= 0 || near_order.valid == 0 ||
        near_order.order > 0 || far_order.valid == 0 || far_order.order > 0) return result;

    // Membership проверяется до любого пересечения с [0,1]. Все шесть faces,
    // включая stationary, должны совпасть с masks исходного DDA.
    const CameraDdaMask entry_mask = camera_dda_mask(state, state.entry);
    const CameraDdaMask exit_mask = camera_dda_mask(state, state.exit);
    result.reason = camera_cell_invalid_membership;
    if (entry_mask.valid == 0 || exit_mask.valid == 0) return result;
    result.reason = camera_cell_invalid_mask;
    if (state.entry_faces != entry_mask.mask || state.exit_faces != exit_mask.mask) return result;

    return camera_cell_prepare_endpoints(state);
}
inline uint camera_cell_zero_faces(const int nodes[8]) {
    uint result = 0;
    for (uint axis = 0; axis < 3; ++axis) {
        for (uint side = 0; side < 2; ++side) {
            bool zero = true;
            for (uint corner = 0; corner < 8; ++corner)
                if (((corner >> axis) & 1u) == side) zero = zero && nodes[corner] == 0;
            if (zero) result |= 1u << (2 * axis + side);
        }
    }
    return result;
}

inline CellInterval camera_cell_field(CellPolynomial polynomial, uint zero_faces, CameraCellPoint p) {
    for (uint axis = 0; axis < 3; ++axis) {
        const CellInterval coordinate = p.axis[axis];
        if ((zero_faces & (1u << (2 * axis))) != 0 && cell_exact_zero(coordinate)) return cell_point(0);
        if ((zero_faces & (1u << (2 * axis + 1))) != 0 && coordinate.lo == 1 && coordinate.hi == 1)
            return cell_point(0);
    }
    const CellInterval x = p.axis[0], y = p.axis[1], z = p.axis[2];
    const CellInterval x_part = cell_mul(x, cell_point(double(polynomial.k[1])));
    const CellInterval y_part = cell_mul(y, cell_add(cell_point(double(polynomial.k[2])),
        cell_mul(x, cell_point(double(polynomial.k[4])))));
    const CellInterval zy = cell_add(cell_point(double(polynomial.k[6])),
        cell_mul(x, cell_point(double(polynomial.k[7]))));
    const CellInterval z_inside = cell_add(cell_point(double(polynomial.k[3])),
        cell_add(cell_mul(x, cell_point(double(polynomial.k[5]))), cell_mul(y, zy)));
    return cell_add(cell_add(cell_point(double(polynomial.k[0])), x_part),
                    cell_add(y_part, cell_mul(z, z_inside)));
}

inline CellNode camera_cell_controls(CellPolynomial polynomial, uint zero_faces,
                                     CameraCellPoint a, CameraCellPoint b) {
    // Старший и младший предел каждой оси берутся из одного конца сегмента.
    CellInterval fields[8];
#ifndef __cplusplus
    [loop]
#endif
    for (uint corner = 0; corner < 8; ++corner) {
        const bool use_bx = (corner & 1u) != 0;
        const bool use_by = (corner & 2u) != 0;
        const bool use_bz = (corner & 4u) != 0;
        const CellInterval x = {use_bx ? b.axis[0].lo : a.axis[0].lo,
                                use_bx ? b.axis[0].hi : a.axis[0].hi};
        const CellInterval y = {use_by ? b.axis[1].lo : a.axis[1].lo,
                                use_by ? b.axis[1].hi : a.axis[1].hi};
        const CellInterval z = {use_bz ? b.axis[2].lo : a.axis[2].lo,
                                use_bz ? b.axis[2].hi : a.axis[2].hi};
        fields[corner] = camera_cell_field(polynomial, zero_faces, camera_cell_point(x, y, z));
    }
    CellNode result;
    result.lo = 0; result.hi = 1; result.depth = 0;
    result.b[0] = cell_mul(cell_point(double(3)), fields[0]);
    result.b[3] = cell_mul(cell_point(double(3)), fields[7]);
    result.b[1] = cell_add(cell_add(fields[1], fields[2]), fields[4]);
    result.b[2] = cell_add(cell_add(fields[3], fields[5]), fields[6]);
    return result;
}

inline CellInterval camera_cell_map(CellInterval entry, CellInterval exit, CellInterval u) {
    if (u.lo == 0 && u.hi == 0) return entry;
    if (u.lo == 1 && u.hi == 1) return exit;
    CellInterval delta = camera_cell_sub(exit, entry);
    // Этот helper вызывается лишь для exact Entry<Exit. Перекрывающиеся
    // quotients не означают нулевой сегмент и не разрешают убрать его края.
    if (delta.lo < 0) delta.lo = 0;
    return cell_add(entry, cell_mul(delta, u));
}

struct CameraCellInputValidation { uint reason; uint strict_sign; };

inline CameraCellInputValidation camera_cell_validate_input(const int nodes[8], uint tau_power) {
    CameraCellInputValidation result;
    result.reason = result.strict_sign = 0;
    bool all_positive = true, all_negative = true;
    for (uint corner = 0; corner < 8; ++corner) {
        if (nodes[corner] < -32767 || nodes[corner] > 32767) {
            result.reason = 10;
            return result;
        }
        all_positive = all_positive && nodes[corner] > 0;
        all_negative = all_negative && nodes[corner] < 0;
    }
    if (tau_power < 12 || tau_power > 24) {
        result.reason = 12;
        return result;
    }
    result.strict_sign = all_positive || all_negative ? 1u : 0u;
    return result;
}

// Внутренний seam принимает только результат checked/native prepare. Повторная
// EFT-подготовка ради trace раздувает shader/PSO, не добавляя доказательства.
// Масштабированный lerp двух целых. Каждый из трёх уровней увеличивает
// предел в восемь раз: 32767 * 512 < 2^24 точно представимо в binary32.
inline float camera_cell_lerp8(float a, float b, uint q) {
    return float(8u - q) * a + float(q) * b;
}

// Предусловие: prepare подтвердил интервалы обоих концов в закрытом [0,1].
inline bool camera_cell_box_no_root(const int nodes[8], CameraCellPoint a, CameraCellPoint b) {
    uint q[6];
    for (uint axis = 0; axis < 3; ++axis) {
        const double low = a.axis[axis].lo < b.axis[axis].lo ? a.axis[axis].lo : b.axis[axis].lo;
        const double high = a.axis[axis].hi > b.axis[axis].hi ? a.axis[axis].hi : b.axis[axis].hi;
        const double scaled_high = high * 8.0;
        q[axis] = uint(low * 8.0);
        const uint truncated = uint(scaled_high);
        q[axis + 3] = truncated + (double(truncated) < scaled_high ? 1u : 0u);
    }
    bool positive = true, negative = true;
    for (uint xi = 0; xi < 2; ++xi) {
        const uint x = q[3 * xi];
        float yz[4];
        for (uint j = 0; j < 4; ++j) yz[j] = camera_cell_lerp8(float(nodes[2*j]), float(nodes[2*j+1]), x);
        for (uint yi = 0; yi < 2; ++yi) {
            const uint y = q[1 + 3 * yi];
            const float bottom = camera_cell_lerp8(yz[0], yz[1], y);
            const float top = camera_cell_lerp8(yz[2], yz[3], y);
            for (uint zi = 0; zi < 2; ++zi) {
                const float corner = camera_cell_lerp8(bottom, top, q[2 + 3 * zi]);
                positive = positive && corner > 0;
                negative = negative && corner < 0;
                if (!positive && !negative) return false;
            }
        }
    }
    return true;
}

inline CameraCellHit camera_cell_evaluate(const int nodes[8], CameraCellSegment segment,
                                                    uint tau_power, bool emit_controls, bool use_box_filter, CAMERA_CELL_OUT(CellNode) controls) {
    CameraCellHit result = camera_cell_empty_hit();
    controls.lo = 0; controls.hi = 1; controls.depth = 0;
    for (uint i = 0; i < 4; ++i) controls.b[i] = cell_point(0);
    const CameraCellInputValidation input = camera_cell_validate_input(nodes, tau_power);
    if (input.reason != 0) {
        result.local = cell_result(4, input.reason, 0, 0, 0, 1);
        return result;
    }
    if (segment.valid == 0) {
        result.local = cell_result(segment.status, segment.reason, 0, 0, 0, 1);
        result.detail = segment.detail;
        return result;
    }
    for (uint axis = 0; axis < 3; ++axis) result.cell_lower[axis] = segment.cell_lower[axis];
    result.cells = 1;
    // Trace и search получают одни controls. После nodes/membership проверки
    // они ограничены прежним finite доменом даже при строгом узловом знаке.
    bool certified_miss = input.strict_sign != 0;
#ifdef SDF_CAMERA_FIRST_UNKNOWN
    // Producer отправляет проверенную mixed cell consumer'у до входа сюда.
    // Нарушение этого предусловия не должно превращаться в ложный Miss.
    if (!certified_miss) {
        result.local = cell_result(4, camera_cell_invalid_search_result, 0, 0, 0, 1);
        return result;
    }
    certified_miss = true;
#endif
    if (use_box_filter && !certified_miss) certified_miss = camera_cell_box_no_root(nodes, segment.a, segment.b);
    if (emit_controls || !certified_miss) {
        controls = camera_cell_controls(cell_polynomial(nodes), camera_cell_zero_faces(nodes), segment.a, segment.b);
    }
    // Прежний узловой сертификат допустим лишь после membership: convex
    // weights сохраняют строгий знак во всём закрытом кубе, включая грани.
    if (certified_miss) result.local = cell_result(0, 0, 1, 0, 0, 1);
    else result.local = cell_search(controls, tau_power);
    if (result.local.status == 4) return result;
    if (result.local.status > 4 || !cell_finite(result.local.lo) || !cell_finite(result.local.hi) ||
        result.local.lo < 0 || result.local.lo > result.local.hi || result.local.hi > 1) {
        result.local = cell_result(4, camera_cell_invalid_search_result,
            result.local.visited, result.local.depth, 0, 1);
        return result;
    }
    CellInterval u;
    u.lo = result.local.lo; u.hi = result.local.hi;
    if (result.local.status == 2) u = cell_point(0);
    result.time = camera_cell_map(segment.entry_time, segment.exit_time, u);
    bool finite = cell_valid_interval(result.time);
    for (uint axis = 0; axis < 3; ++axis) {
        CellInterval coordinate;
        if (u.lo == 0 && u.hi == 0) coordinate = segment.a.axis[axis];
        else if (u.lo == 1 && u.hi == 1) coordinate = segment.b.axis[axis];
        else coordinate = cell_add(segment.a.axis[axis],
            cell_mul(camera_cell_sub(segment.b.axis[axis], segment.a.axis[axis]), u));
        // Весь true segment внутри выпуклого unit cube по двум membership
        // proofs. Сужаем enclosure, а не снапаем вычисленную hit-точку.
        const bool coordinate_finite = cell_valid_interval(coordinate);
        coordinate.lo = coordinate.lo < 0 ? 0 : coordinate.lo;
        coordinate.hi = coordinate.hi > 1 ? 1 : coordinate.hi;
        result.local_position.axis[axis] = coordinate;
        result.position.axis[axis] = cell_add(coordinate, cell_point(double(segment.cell_lower[axis])));
        finite = finite && coordinate_finite && cell_valid_interval(coordinate) &&
                 cell_valid_interval(result.position.axis[axis]);
    }
    if (!finite) {
        result.local.status = 3;
        result.local.reason = camera_cell_mapping_arithmetic;
        result.time = cell_point(0);
        for (uint axis = 0; axis < 3; ++axis)
            result.local_position.axis[axis] = result.position.axis[axis] = cell_point(0);
        return result;
    }
    result.enclosure_valid = 1;
    if (result.local.status == 2 || (result.local.status == 1 && result.local.reason == 2)) {
        // Внутренний dyadic u не заменяется raw32 parameter_event: например,
        // Entry=0, Exit=1/3, u=1/2 обозначает t=1/6, а не rounded float.
        result.provenance.entry = segment.entry;
        result.provenance.exit = segment.exit;
        result.provenance.u = result.local.status == 2 ? 0 : result.local.lo;
        result.provenance.kind = result.provenance.u == 0 ? camera_cell_provenance_entry :
                                 result.provenance.u == 1 ? camera_cell_provenance_exit :
                                                         camera_cell_provenance_dyadic;
    }
    return result;
}

// Запись трассы включает реальные коэффициенты даже у пустой ячейки.
inline CameraCellHit camera_cell_first_hit_prepared(const int nodes[8], CameraCellSegment segment,
                                                    uint tau_power, CAMERA_CELL_OUT(CellNode) controls) {
    return camera_cell_evaluate(nodes, segment, tau_power, true, false, controls);
}

// Строгий знак всех восьми узлов исключает корень на всём закрытом сегменте.
// Кадр использует тот же результат и проверки границ; коэффициенты ему не нужны.
inline CameraCellHit camera_cell_render_hit(const int nodes[8], CameraCellSegment segment, uint tau_power) {
    CellNode controls;
    return camera_cell_evaluate(nodes, segment, tau_power, false, false, controls);
}

inline CameraCellHit camera_cell_preview_hit(const int nodes[8], CameraCellSegment segment, uint tau_power) {
    CellNode controls;
    return camera_cell_evaluate(nodes, segment, tau_power, false, true, controls);
}

inline CameraCellHit camera_cell_first_hit(const int nodes[8], CameraDdaState state, uint tau_power) {
    // Публичный API обязан сначала сохранить причины10/12, даже если state
    // неверен. Дешёвая проверка узлов повторяется, тяжёлая prepare — только раз.
    const CameraCellInputValidation input = camera_cell_validate_input(nodes, tau_power);
    if (input.reason != 0) {
        CameraCellHit result = camera_cell_empty_hit();
        result.local = cell_result(4, input.reason, 0, 0, 0, 1);
        return result;
    }
    const CameraCellSegment segment = camera_cell_prepare(state);
    CellNode controls;
    return camera_cell_first_hit_prepared(nodes, segment, tau_power, controls);
}

#undef CAMERA_CELL_OUT
#ifdef __cplusplus
#ifdef _MSC_VER
#pragma float_control(pop)
#endif
#endif
#endif
