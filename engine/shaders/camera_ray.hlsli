#ifndef SDF_CAMERA_RAY_HLSLI
#define SDF_CAMERA_RAY_HLSLI
#include "camera_render_layout.hlsli"
#include "camera_cell.hlsli"
#ifdef __cplusplus
#include <cstddef>
#include <cstring>
#include <span>
#define CAMERA_RENDER_OUT(Type) Type&
struct CameraRenderIO {
    std::span<const std::byte> input;
    std::span<const std::int16_t> raw;
    uint atlas_extent[3];
};
#else
#define CAMERA_RENDER_OUT(Type) out Type
// Caller объявляет cameraSceneInput и cameraAtlas до include этого header.
struct CameraRenderIO { uint input_bytes; uint raw_count; uint atlas_extent[3]; };
#endif

struct CameraRenderScene {
    uint valid;
    uint reason;
    uint scene_bytes;
    uint job_count;
    uint lookup_count;
    uint jobs_offset;
    uint lookup_offset;
    uint summaries_offset;
    int first[3];
    uint grid[3];
    int lower[3];
    int upper[3];
    uint extent[3];
};
struct CameraRenderJob {
    uint index;
    int lattice[3];
    uint atlas[3];
    uint sign;
};
struct CameraRayHit {
    uint status;
    uint stage;
    uint reason;
    uint detail;
    uint flags;
    uint job;
    uint bricks;
    uint cells;
    uint visited;
    uint depth;
    CameraCellHit cell;
    CameraEvent current_entry;
    CameraEvent current_exit;
    int nodes[8];
};

inline bool camera_render_lengths(CameraRenderIO io, CAMERA_RENDER_OUT(uint) input_length,
                                   CAMERA_RENDER_OUT(uint) raw_count) {
    input_length = raw_count = 0;
#ifdef __cplusplus
    if (io.input.size() > 0xffffffffu || io.raw.size() > 0xffffffffu) return false;
    input_length = uint(io.input.size()); raw_count = uint(io.raw.size());
#else
    input_length = io.input_bytes; raw_count = io.raw_count;
#endif
    return true;
}

inline bool camera_render_range(uint address, uint bytes, uint limit) {
    return (address & 3u) == 0 && address <= limit && bytes <= limit - address;
}

inline bool camera_render_word(CameraRenderIO io, uint address, uint limit,
                               CAMERA_RENDER_OUT(uint) value) {
    value = 0;
    uint length, raw_count;
    if (!camera_render_lengths(io, length, raw_count) || limit > length ||
        !camera_render_range(address, 4, limit)) return false;
#ifdef __cplusplus
    static_assert(std::endian::native == std::endian::little);
    std::memcpy(&value, io.input.data() + address, 4);
#else
    value = cameraSceneInput.Load(address);
#endif
    return true;
}

inline bool camera_render_table(uint offset, uint count, uint stride, uint limit) {
    return offset >= camera_render_scene_bytes && (offset & 3u) == 0 && offset <= limit &&
           count <= (limit - offset) / stride;
}

inline bool camera_render_disjoint(uint first, uint bytes, uint second, uint other_bytes) {
    // Размеры диапазонов уже проверены до сложения; empty table ни с чем не пересекается.
    return bytes == 0 || other_bytes == 0 || first + bytes <= second || second + other_bytes <= first;
}

inline CameraRenderScene camera_render_empty_scene() {
    CameraRenderScene result;
    result.valid = 0; result.reason = camera_render_lookup_metadata;
    result.scene_bytes = result.job_count = result.lookup_count = 0;
    result.jobs_offset = result.lookup_offset = result.summaries_offset = 0;
    for (uint axis = 0; axis < 3; ++axis) {
        result.first[axis] = result.lower[axis] = result.upper[axis] = 0;
        result.grid[axis] = result.extent[axis] = 0;
    }
    return result;
}

inline CameraRenderScene camera_render_scene(CameraRenderIO io, uint scene_bytes) {
    CameraRenderScene result = camera_render_empty_scene();
    uint length, raw_count;
    if (!camera_render_lengths(io, length, raw_count) || length > camera_render_input_cap ||
        scene_bytes < camera_render_scene_bytes || !camera_render_range(0, scene_bytes, length)) return result;
    uint header[32];
    for (uint word = 0; word < 32; ++word)
        if (!camera_render_word(io, word * 4, scene_bytes, header[word])) return result;
    if (header[0] != camera_render_scene_magic || header[1] != camera_render_scene_version ||
        header[2] != scene_bytes) return result;
    for (uint word = 23; word < 32; ++word) if (header[word] != 0) return result;
    result.scene_bytes = scene_bytes; result.job_count = header[3]; result.lookup_count = header[4];
    result.jobs_offset = header[5]; result.lookup_offset = header[6]; result.summaries_offset = header[7];
    if (!camera_render_table(header[5], header[3], 32, scene_bytes) ||
        !camera_render_table(header[6], header[4], 4, scene_bytes) ||
        !camera_render_table(header[7], header[3], 12, scene_bytes)) return result;
    if (!camera_render_disjoint(header[5], header[3] * 32, header[6], header[4] * 4) ||
        !camera_render_disjoint(header[5], header[3] * 32, header[7], header[3] * 12) ||
        !camera_render_disjoint(header[6], header[4] * 4, header[7], header[3] * 12)) return result;
    const bool empty = result.job_count == 0;
    uint lookup_product = 1, texels = 1;
    bool zero_extent = true;
    for (uint axis = 0; axis < 3; ++axis) {
        result.first[axis] = camera_dda_signed(header[8 + axis]);
        result.grid[axis] = header[11 + axis];
        result.lower[axis] = camera_dda_signed(header[14 + axis]);
        result.upper[axis] = camera_dda_signed(header[17 + axis]);
        result.extent[axis] = header[20 + axis];
        zero_extent = zero_extent && result.extent[axis] == 0;
        if (empty) {
            if (result.first[axis] != 0 || result.grid[axis] != 0 ||
                result.lower[axis] != 0 || result.upper[axis] != 0) return result;
        } else {
            const uint count = result.grid[axis];
            if (count == 0 || count > 0xffffffffu / lookup_product) return result;
            lookup_product *= count;
            // Все int32/uint32 operands и произведение7 представимы в double
            // точно. Не выполняем signed multiplication/overflow до проверки.
            if (double(result.lower[axis]) != double(result.first[axis]) * double(7) ||
                double(result.upper[axis]) != (double(result.first[axis]) + double(count)) * double(7) ||
                result.lower[axis] >= result.upper[axis]) return result;
        }
    }
    if (empty ? result.lookup_count != 0 :
        result.lookup_count != lookup_product || result.job_count > result.lookup_count) return result;
    if (empty && zero_extent) {
        if (raw_count != 0) return result;
        for (uint axis = 0; axis < 3; ++axis) if (io.atlas_extent[axis] != 0) return result;
    } else {
        for (uint axis = 0; axis < 3; ++axis) {
            const uint extent = result.extent[axis];
            if (extent < 8 || (extent & 7u) != 0 ||
                extent > (camera_render_atlas_cap / 2) / texels) return result;
            if (extent != io.atlas_extent[axis]) {
                result.reason = camera_render_snapshot_binding;
                return result;
            }
            texels *= extent;
        }
        result.reason = camera_render_snapshot_binding;
        if (raw_count != texels || result.job_count > texels / 512) return result;
#ifndef __cplusplus
        uint width, height, depth;
        cameraAtlas.GetDimensions(width, height, depth);
        if (width != result.extent[0] || height != result.extent[1] || depth != result.extent[2]) return result;
#endif
    }
    result.valid = 1; result.reason = 0;
    return result;
}

inline bool camera_render_frame_valid(CameraRenderIO io, CameraRenderConstants frame, uint ray_index) {
    uint length, raw_count;
    const uint max_pixels = (camera_render_output_cap / 4) / camera_output_stride;
    const uint max_side = max_pixels < 65535u ? max_pixels : 65535u;
    // Каждая сторона не больше 65535, произведение помещается в uint.
    // Динамическое деление UINT_MAX на высоту ломало PSO даже при 64×36.
    if (!camera_render_lengths(io, length, raw_count) || length != frame.input_bytes ||
        length > camera_render_input_cap || frame.width == 0 || frame.height == 0 ||
        frame.width > max_side || frame.height > max_side || frame.ray_count != frame.width * frame.height ||
        ray_index >= frame.ray_count || frame.first_ray >= frame.ray_count ||
        frame.ray_count > max_pixels ||
        frame.output_words != frame.ray_count * camera_output_stride ||
        !camera_render_output_origin_valid(frame.output_ray_origin, frame.ray_count,
            camera_output_stride == camera_viewport_words)) return false;
    if (frame.scene_bytes < camera_render_scene_bytes || frame.scene_bytes > length ||
        frame.ray_offset < frame.scene_bytes || frame.display_offset < frame.scene_bytes ||
        (frame.ray_offset & 3u) != 0 || frame.ray_offset > length ||
        frame.ray_count > (length - frame.ray_offset) / camera_render_ray_bytes ||
        !camera_render_range(frame.display_offset, camera_render_display_words * 4, length)) return false;
    return camera_render_disjoint(frame.ray_offset, frame.ray_count * camera_render_ray_bytes,
                                  frame.display_offset, camera_render_display_words * 4);
}

inline bool camera_render_read_ray(CameraRenderIO io, CameraRenderConstants frame, uint ray_index,
                                   CAMERA_RENDER_OUT(CameraRayBits) ray) {
    ray.near_bits = ray.far_bits = 0;
    for (uint axis = 0; axis < 3; ++axis) ray.origin[axis] = ray.direction[axis] = 0;
    if (!camera_render_frame_valid(io, frame, ray_index)) return false;
    const uint address = frame.ray_offset + ray_index * camera_render_ray_bytes;
    for (uint axis = 0; axis < 3; ++axis) {
        if (!camera_render_word(io, address + axis * 4, frame.input_bytes, ray.origin[axis]) ||
            !camera_render_word(io, address + 12 + axis * 4, frame.input_bytes, ray.direction[axis])) return false;
    }
    return camera_render_word(io, address + 24, frame.input_bytes, ray.near_bits) &&
           camera_render_word(io, address + 28, frame.input_bytes, ray.far_bits);
}

inline bool camera_render_ray_valid(CameraRayBits ray) {
    const CameraRawNumber near_value = camera_event_decode(ray.near_bits);
    const CameraRawNumber far_value = camera_event_decode(ray.far_bits);
    if (near_value.valid == 0 || far_value.valid == 0 || near_value.value < 0 ||
        near_value.value > far_value.value) return false;
    bool moving = false;
    for (uint axis = 0; axis < 3; ++axis) {
        const CameraRawNumber origin = camera_event_decode(ray.origin[axis]);
        const CameraRawNumber direction = camera_event_decode(ray.direction[axis]);
        if (origin.valid == 0 || direction.valid == 0) return false;
        moving = moving || direction.value != 0;
    }
    return moving;
}

inline uint camera_render_job(CameraRenderIO io, CameraRenderScene scene, CameraDdaState brick,
                              CAMERA_RENDER_OUT(CameraRenderJob) job) {
    job.index = camera_render_missing_job; job.sign = 0;
    for (uint axis = 0; axis < 3; ++axis) { job.lattice[axis] = 0; job.atlas[axis] = 0; }
    for (uint axis = 0; axis < 3; ++axis)
        if (brick.index[axis] >= scene.grid[axis]) return camera_render_lookup_metadata;
    const uint logical = (brick.index[2] * scene.grid[1] + brick.index[1]) * scene.grid[0] + brick.index[0];
    uint index;
    if (logical >= scene.lookup_count || !camera_render_word(io, scene.lookup_offset + logical * 4,
        scene.scene_bytes, index)) return camera_render_lookup_metadata;
    if (index == camera_render_missing_job) return camera_render_lookup_missing;
    if (index >= scene.job_count) return camera_render_lookup_metadata;
    const uint address = scene.jobs_offset + index * camera_render_job_bytes;
    if (!camera_render_range(address, camera_render_job_bytes, scene.scene_bytes)) return camera_render_lookup_metadata;
    for (uint axis = 0; axis < 3; ++axis) {
        uint lattice, atlas;
        if (!camera_render_word(io, address + axis * 4, scene.scene_bytes, lattice) ||
            !camera_render_word(io, address + 16 + axis * 4, scene.scene_bytes, atlas)) return camera_render_lookup_metadata;
        job.lattice[axis] = camera_dda_signed(lattice); job.atlas[axis] = atlas;
        if (job.lattice[axis] != brick.cell_lower[axis] || (atlas & 7u) != 0 ||
            scene.extent[axis] < 8 || atlas > scene.extent[axis] - 8) return camera_render_lookup_metadata;
    }
    const uint summary = scene.summaries_offset + index * camera_render_summary_bytes;
    uint minimum_bits, maximum_bits, sign;
    if (!camera_render_range(summary, camera_render_summary_bytes, scene.scene_bytes) ||
        !camera_render_word(io, summary, scene.scene_bytes, minimum_bits) ||
        !camera_render_word(io, summary + 4, scene.scene_bytes, maximum_bits) ||
        !camera_render_word(io, summary + 8, scene.scene_bytes, sign)) return camera_render_lookup_metadata;
    const int minimum = camera_dda_signed(minimum_bits), maximum = camera_dda_signed(maximum_bits);
    if (minimum < -32767 || maximum > 32767 || minimum > maximum ||
        sign != (minimum > 0 ? 1u : maximum < 0 ? 2u : 0u)) return camera_render_lookup_metadata;
    job.index = index; job.sign = sign;
    return 0;
}

inline bool camera_render_node(CameraRenderIO io, CameraRenderScene scene, CameraRenderJob job,
                               const uint local[3], CAMERA_RENDER_OUT(int) value) {
    value = 0;
    uint physical[3];
    for (uint axis = 0; axis < 3; ++axis) {
        if (local[axis] >= 8 || scene.extent[axis] < 8 || job.atlas[axis] > scene.extent[axis] - 8) return false;
        physical[axis] = job.atlas[axis] + local[axis];
    }
    const uint offset = (physical[2] * scene.extent[1] + physical[1]) * scene.extent[0] + physical[0];
    uint length, raw_count;
    if (!camera_render_lengths(io, length, raw_count) || offset >= raw_count) return false;
#ifdef __cplusplus
    value = int(io.raw[offset]);
#else
    const float sample_value = cameraAtlas.Load(int4(physical[0], physical[1], physical[2], 0));
    if (!(sample_value >= -1.0f && sample_value <= 1.0f)) return false;
    value = int(round(sample_value * 32767.0f));
#endif
    return value >= -32767 && value <= 32767;
}

inline CameraRayHit camera_render_clear_cell(CameraRayHit result) {
    result.flags = 0; result.job = camera_render_missing_job;
    result.cell = camera_cell_empty_hit(); result.cell.local.lo = result.cell.local.hi = 0;
    result.current_entry = result.current_exit = camera_event_invalid();
    for (uint corner = 0; corner < 8; ++corner) result.nodes[corner] = 0;
    return result;
}

inline CameraRayHit camera_render_empty_hit() {
    CameraRayHit result;
    result.status = camera_render_invalid; result.stage = camera_render_stage_lookup;
    result.reason = camera_render_lookup_metadata; result.detail = 0;
    result.bricks = result.cells = result.visited = result.depth = 0;
    result.flags = 0; result.job = camera_render_missing_job;
    result.cell = camera_cell_empty_hit(); result.cell.local.lo = result.cell.local.hi = 0;
    result.current_entry = result.current_exit = camera_event_invalid();
    for (uint corner = 0; corner < 8; ++corner) result.nodes[corner] = 0;
    return result;
}

inline CameraRayHit camera_render_stop(CameraRayHit result, uint status, uint stage, uint reason, uint detail) {
    result.status = status; result.stage = stage; result.reason = reason; result.detail = detail;
    return result;
}

inline CameraRayHit camera_render_region(CameraRayHit result, CameraEvent entry, CameraEvent exit) {
    const CameraEventInterval first = camera_event_interval(entry), last = camera_event_interval(exit);
    if (first.valid != 0 && last.valid != 0 && first.lo <= last.hi) {
        result.cell.time.lo = first.lo; result.cell.time.hi = last.hi;
        result.flags |= camera_render_flag_time;
    }
    // Optional region не заменяет исходную причину Missing/Invalid.
    return result;
}

inline CameraRayHit camera_render_dda_stop(CameraRayHit result, CameraDdaState state) {
    result = camera_render_clear_cell(result);
    uint status = camera_render_invalid;
    if (state.status == camera_dda_miss || state.status == camera_dda_done) status = camera_render_miss;
    else if (state.status == camera_dda_grazing || state.status == camera_dda_unresolved) status = camera_render_unresolved;
    result = camera_render_stop(result, status, camera_render_stage_dda, state.reason, 0);
    if (state.status == camera_dda_grazing)
        result = camera_render_region(result, state.entry, state.exit);
    // advance отказывает после уже обработанного closed segment. Unknown
    // остаток начинается на exit, а не внутри прежней доказанно пустой cell.
    if (state.status == camera_dda_unresolved)
        result = camera_render_region(result, state.exit, state.domain_exit);
    return result;
}

#ifdef SDF_CAMERA_CONTINUATION
#include "camera_continuation.hlsli"
#endif
inline CameraRayHit camera_render_trace_ray(CameraRenderIO io, CameraRenderScene scene,
                                          CameraRayBits ray, uint tau_power
#ifdef SDF_CAMERA_CONTINUATION
                                          , uint cursor_slot, uint pixel_marker
#endif
                                          ) {
    CameraRayHit result = camera_render_empty_hit();
    if (!camera_render_ray_valid(ray))
        return camera_render_stop(result, camera_render_invalid, camera_render_stage_dda, camera_dda_invalid_ray, 0);
    if (tau_power < 12 || tau_power > 24)
        return camera_render_stop(result, camera_render_invalid, camera_render_stage_cell, 12, 0);
    if (scene.valid == 0)
        return camera_render_stop(result, camera_render_invalid, camera_render_stage_lookup, scene.reason, 0);
    // Empty scene не освобождает raw ray от проверки и не создаёт фиктивный DDA grid.
    if (scene.job_count == 0)
        return camera_render_stop(result, camera_render_miss, camera_render_stage_dda, camera_dda_outside, 0);
    CameraDdaGrid grid;
    grid.pitch = 7;
    for (uint axis = 0; axis < 3; ++axis) { grid.lower[axis] = scene.lower[axis]; grid.upper[axis] = scene.upper[axis]; }
    CameraDdaState brick = camera_dda_begin(ray, grid);
#ifdef SDF_CAMERA_RESUME
    bool restoring = true;
    brick = camera_cursor_restore(cursor_slot + 32, brick);
    if (brick.status != camera_dda_active) return camera_render_reject_cursor(result);
    result.bricks = cameraContinuation.Load(cursor_slot + 12);
    const uint3 counters = cameraContinuation.Load3(cursor_slot + 16);
    result.cells = counters.x; result.visited = counters.y; result.depth = counters.z;
#endif
    while (brick.status == camera_dda_active) {
        result = camera_render_clear_cell(result);
#ifdef SDF_CAMERA_RESUME
        // Приостановленный кирпич учтён первым проходом, его первая unknown cell — ещё нет.
        if (!restoring)
#endif
        {
            if (result.bricks == 0xffffffffu)
                return camera_render_stop(result, camera_render_unresolved, camera_render_stage_dda, camera_render_counter_overflow, 0);
            ++result.bricks;
        }
        CameraRenderJob job;
        const uint lookup_reason = camera_render_job(io, scene, brick, job);
#ifdef SDF_CAMERA_RESUME
        if (restoring && (lookup_reason != 0 || job.sign != 0 || job.index != cameraContinuation.Load(cursor_slot + 8)))
            return camera_render_reject_cursor(result);
#endif
        if (lookup_reason != 0) {
            result = camera_render_region(result, brick.entry, brick.exit);
            return camera_render_stop(result, lookup_reason == camera_render_lookup_missing ? camera_render_unresolved :
                camera_render_invalid, camera_render_stage_lookup, lookup_reason, 0);
        }
        if (job.sign == 0) {
            CameraDdaGrid child_grid;
            child_grid.pitch = 1;
            for (uint axis = 0; axis < 3; ++axis) {
#ifdef SDF_CAMERA_CONTINUATION
                child_grid.lower[axis] = job.lattice[axis];
#else
                child_grid.lower[axis] = brick.cell_lower[axis];
#endif
                child_grid.upper[axis] = camera_dda_face(brick.grid, axis, brick.index[axis] + 1);
            }
            CameraDdaState child = camera_dda_begin(ray, child_grid);
            if (child.status != camera_dda_active) {
                if (child.status == camera_dda_invalid || child.status == camera_dda_unresolved)
                    return camera_render_dda_stop(result, child);
                return camera_render_stop(result, camera_render_invalid, camera_render_stage_dda, camera_render_child_entry, 0);
            }
            const CameraEventOrder entry_order = camera_event_compare(child.entry, brick.entry);
            if (entry_order.valid == 0 || entry_order.order != 0)
                return camera_render_stop(result, camera_render_invalid, camera_render_stage_dda, camera_render_child_entry, 0);
#ifdef SDF_CAMERA_RESUME
            if (restoring) {
                child = camera_cursor_restore(cursor_slot + 72, child);
                if (child.status != camera_dda_active) return camera_render_reject_cursor(result);
            }
#endif
            CameraEvent last_exit = child.entry;
            while (child.status == camera_dda_active) {
                result = camera_render_clear_cell(result);
                result.job = job.index; result.flags = camera_render_flag_cell;
                result.current_entry = child.entry; result.current_exit = child.exit;
                uint local_lower[3];
                for (uint axis = 0; axis < 3; ++axis) {
                    result.cell.cell_lower[axis] = child.cell_lower[axis];
                    local_lower[axis] = camera_dda_unsigned(child.cell_lower[axis]) - camera_dda_unsigned(job.lattice[axis]);
                    if (local_lower[axis] > 6)
                        return camera_render_stop(result, camera_render_invalid, camera_render_stage_lookup, camera_render_lookup_metadata, 0);
                }
                bool nodes_valid = true;
                for (uint corner = 0; corner < 8; ++corner) {
                    uint local[3];
                    for (uint axis = 0; axis < 3; ++axis) local[axis] = local_lower[axis] + ((corner >> axis) & 1u);
                    int node;
                    if (!camera_render_node(io, scene, job, local, node)) { nodes_valid = false; break; }
                    result.nodes[corner] = node;
                }
                if (!nodes_valid) {
                    for (uint corner = 0; corner < 8; ++corner) result.nodes[corner] = 0;
                    result = camera_render_region(result, child.entry, child.exit);
                    return camera_render_stop(result, camera_render_invalid, camera_render_stage_lookup, camera_render_raw_code, 0);
                }
                result.flags |= camera_render_flag_nodes;
                // child не изменён после native begin/advance: closed membership
                // и masks уже доказаны DDA, повторная EFT-проверка раздувала PSO.
                const CameraCellSegment segment = camera_cell_prepare_native(child);
#ifdef SDF_CAMERA_FIRST_UNKNOWN
                const CameraCellInputValidation input = camera_cell_validate_input(result.nodes, tau_power);
                if (segment.valid != 0 && input.reason == 0 && input.strict_sign == 0)
                    return camera_render_defer(result, cursor_slot, pixel_marker, brick, child);
                result.cell = camera_cell_render_hit(result.nodes, segment, tau_power);
#elif defined(SDF_CAMERA_PREVIEW)
                result.cell = camera_cell_preview_hit(result.nodes, segment, tau_power);
#else
                result.cell = camera_cell_render_hit(result.nodes, segment, tau_power);
#endif
#ifdef SDF_CAMERA_RESUME
                if (restoring) {
                    cameraContinuation.Store(cursor_slot, result.cell.local.status == camera_render_miss ? 2u : 3u);
                    restoring = false;
                }
#endif
                // Witness cell остаётся известной даже при отказе prepare adapter.
                for (uint axis = 0; axis < 3; ++axis) result.cell.cell_lower[axis] = child.cell_lower[axis];
                if (result.cell.enclosure_valid != 0) result.flags |= camera_render_flag_time;
                if (result.cell.cells > 0xffffffffu - result.cells || result.cell.local.visited > 0xffffffffu - result.visited)
                    return camera_render_stop(result, camera_render_unresolved, camera_render_stage_dda, camera_render_counter_overflow, 0);
                result.cells += result.cell.cells; result.visited += result.cell.local.visited;
                result.depth = result.cell.local.depth > result.depth ? result.cell.local.depth : result.depth;
                if (result.cell.local.status != camera_render_miss)
                    return camera_render_stop(result, result.cell.local.status, camera_render_stage_cell,
                                              result.cell.local.reason, result.cell.detail);
                last_exit = child.exit;
                child = camera_dda_advance(child);
            }
            if (child.status != camera_dda_done) return camera_render_dda_stop(result, child);
            const CameraEventOrder exit_order = camera_event_compare(last_exit, brick.exit);
            if (exit_order.valid == 0 || exit_order.order != 0)
                return camera_render_stop(camera_render_clear_cell(result), camera_render_invalid,
                                           camera_render_stage_dda, camera_render_child_exit, 0);
        }
        brick = camera_dda_advance(brick);
    }
    return camera_render_dda_stop(result, brick);
}

inline CameraRayHit camera_render_trace(CameraRenderIO io, CameraRenderConstants frame, uint ray_index) {
    CameraRayHit result = camera_render_empty_hit();
    CameraRayBits ray;
    if (!camera_render_read_ray(io, frame, ray_index, ray)) return result;
    const CameraRenderScene scene = camera_render_scene(io, frame.scene_bytes);
    return camera_render_trace_ray(io, scene, ray, frame.tau_power
#ifdef SDF_CAMERA_CONTINUATION
        , ray_index * camera_continuation_words * 4, camera_render_viewport_marker(frame.output_ray_origin, ray_index)
#endif
    );
}

#undef CAMERA_RENDER_OUT
#endif
