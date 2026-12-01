#ifndef SDF_CAMERA_SLAB_CLIP_HLSLI
#define SDF_CAMERA_SLAB_CLIP_HLSLI

#include "camera_event.hlsli"

struct SlabRawRay {
    uint origin[3];
    uint direction[3];
    uint near_bits, far_bits;
};

inline bool slab_exact_miss(SlabRawRay ray, const int lower[3], const int upper[3]) {
    const CameraRawNumber near_value = camera_event_decode(ray.near_bits);
    const CameraRawNumber far_value = camera_event_decode(ray.far_bits);
    if (near_value.valid == 0 || far_value.valid == 0 || near_value.value < 0 ||
        near_value.value > far_value.value) return false;

    double origin[3], direction[3];
    bool moves = false;
    // Проверить весь луч до раннего отсечения по одной оси.
    for (uint axis = 0; axis < 3; ++axis) {
        const CameraRawNumber o = camera_event_decode(ray.origin[axis]);
        const CameraRawNumber d = camera_event_decode(ray.direction[axis]);
        if (o.valid == 0 || d.valid == 0 || lower[axis] >= upper[axis]) return false;
        origin[axis] = o.value;
        direction[axis] = d.value;
        moves = moves || d.value != 0;
    }
    if (!moves) return false;

    CameraEvent entry = camera_event_parameter(ray.near_bits);
    CameraEvent exit = camera_event_parameter(ray.far_bits);
#ifndef __cplusplus
    [loop]
#endif
    for (uint axis = 0; axis < 3; ++axis) {
        if (direction[axis] == 0) {
            if (origin[axis] < double(lower[axis]) || origin[axis] > double(upper[axis])) return true;
            continue;
        }
        const bool positive = direction[axis] > 0;
        const CameraEvent axis_entry = camera_event_face(positive ? lower[axis] : upper[axis],
                                                          ray.origin[axis], ray.direction[axis]);
        const CameraEvent axis_exit = camera_event_face(positive ? upper[axis] : lower[axis],
                                                         ray.origin[axis], ray.direction[axis]);
        const CameraEventOrder entry_order = camera_event_compare(axis_entry, entry);
        const CameraEventOrder exit_order = camera_event_compare(axis_exit, exit);
        if (entry_order.valid == 0 || exit_order.valid == 0) return false;
        if (entry_order.order > 0) entry = axis_entry;
        if (exit_order.order < 0) exit = axis_exit;
    }
    const CameraEventOrder interval = camera_event_compare(entry, exit);
    // Точечное касание сохраняет право штатного решателя на собственный статус.
    return interval.valid != 0 && interval.order > 0;
}

#endif
