ByteAddressBuffer cameraSceneInput : register(t0);
#ifdef SDF_CAMERA_SLAB_QUEUE
ByteAddressBuffer slab_queue : register(t3);
#endif
Texture3D<float> cameraAtlas : register(t1);
Texture2D<float4> cameraMatcap : register(t2);
SamplerState cameraLinearClamp : register(s0);
RWStructuredBuffer<uint> cameraFrameOutput : register(u0);
#if defined(SDF_CAMERA_FIRST_UNKNOWN) || defined(SDF_CAMERA_RESUME)
#define SDF_CAMERA_CONTINUATION 1
RWByteAddressBuffer cameraContinuation : register(u1);
cbuffer CameraSnapshot : register(b1) { uint cameraSnapshotGeneration; };
#endif

#include "camera_ray.hlsli"
ConstantBuffer<CameraRenderConstants> cameraFrame : register(b0);

uint camera_rgba(uint r, uint g, uint b) { return r | (g << 8) | (b << 16) | 0xff000000u; }

void camera_store_double(uint base, uint offset, double value) {
    uint lo, hi;
    asuint(value, lo, hi);
    cameraFrameOutput[base + offset] = lo;
    cameraFrameOutput[base + offset + 1] = hi;
}

void camera_store_interval(uint base, uint offset, CellInterval value) {
    camera_store_double(base, offset, value.lo);
    camera_store_double(base, offset + 2, value.hi);
}

void camera_store_event(uint base, uint offset, CameraEvent value) {
    camera_store_double(base, offset, value.numerator_hi);
    camera_store_double(base, offset + 2, value.numerator_lo);
    camera_store_double(base, offset + 4, value.denominator);
    cameraFrameOutput[base + offset + 6] = value.valid;
}

// Градиент считается от того же trilinear polynomial и всей коробки root.
// Малый ненулевой градиент не заменяем эвристическим порогом длины.
CellInterval camera_gradient_interval(int a, int b, int c, int d, CellInterval x, CellInterval y) {
    return cell_add(cell_add(cell_add(cell_point(double(a)), cell_mul(cell_point(double(b)), x)),
        cell_mul(cell_point(double(c)), y)), cell_mul(cell_point(double(d)), cell_mul(x, y)));
}

double camera_gradient_value(int a, int b, int c, int d, double x, double y) {
    precise double result = ((double(a) + double(b) * x) + double(c) * y) +
        double(d) * (x * y);
    return result;
}

double camera_view_dot(double3 value, double3 basis) {
    precise double result = (value.x * basis.x + value.y * basis.y) + value.z * basis.z;
    return result;
}

struct CameraDisplayResult {
    uint flags;
    uint reason;
    uint rgba;
    float depth;
    float3 normal;
    float3 representative;
};

CameraDisplayResult camera_shade(CameraRenderIO io, CameraRayHit hit) {
    CameraDisplayResult result;
    result.flags = result.reason = 0;
    result.rgba = camera_rgba(255, 64, 0);
    result.depth = 0; result.normal = result.representative = float3(0, 0, 0);
    if (hit.status == camera_render_miss) { result.rgba = camera_rgba(24, 29, 33); return result; }
    if (hit.status == camera_render_unresolved) { result.rgba = camera_rgba(255, 0, 255); return result; }
    if (hit.status != camera_render_hit && hit.status != camera_render_coincident) return result;
    result.reason = camera_render_shade_arithmetic;
    result.rgba = camera_rgba(255, 0, 0);
    if (!hit.cell.enclosure_valid || !(hit.flags & camera_render_flag_nodes)) return result;

    double display[13];
    for (uint word = 0; word < 13; ++word) {
        uint bits;
        if (!camera_render_word(io, cameraFrame.display_offset + word * 4, cameraFrame.input_bytes, bits)) return result;
        const CameraRawNumber value = camera_event_decode(bits);
        if (!value.valid) return result;
        display[word] = value.value;
    }
    if (display[0] <= 0) return result;
    const double3 eye = double3(display[1], display[2], display[3]);
    const double3 right = double3(display[4], display[5], display[6]);
    const double3 up = double3(display[7], display[8], display[9]);
    const double3 forward = double3(display[10], display[11], display[12]);
    double3 local, lattice;
    for (uint axis = 0; axis < 3; ++axis) {
        const CellInterval box = hit.cell.local_position.axis[axis];
        precise double midpoint = box.lo + (box.hi - box.lo) * double(0.5);
        local[axis] = midpoint;
        lattice[axis] = double(hit.cell.cell_lower[axis]) + midpoint;
    }
    const double3 world = lattice * display[0];
    const double view_depth = camera_view_dot(world - eye, forward);
    const float depth_copy = float(view_depth);
    const float3 lattice_copy = float3(lattice);
    if (cell_finite(view_depth) && isfinite(depth_copy) && all(isfinite(lattice_copy))) {
        result.depth = depth_copy; result.representative = lattice_copy;
        result.flags |= camera_render_flag_representative;
    }

    const CellPolynomial polynomial = cell_polynomial(hit.nodes);
    const CellInterval x = hit.cell.local_position.axis[0];
    const CellInterval y = hit.cell.local_position.axis[1];
    const CellInterval z = hit.cell.local_position.axis[2];
    CellInterval gradient[3];
    gradient[0] = camera_gradient_interval(polynomial.k[1], polynomial.k[4], polynomial.k[5], polynomial.k[7], y, z);
    gradient[1] = camera_gradient_interval(polynomial.k[2], polynomial.k[4], polynomial.k[6], polynomial.k[7], x, z);
    gradient[2] = camera_gradient_interval(polynomial.k[3], polynomial.k[5], polynomial.k[6], polynomial.k[7], x, y);
    bool regular = false, singular = true;
    for (uint axis = 0; axis < 3; ++axis) {
        if (!cell_valid_interval(gradient[axis])) return result;
        regular = regular || gradient[axis].lo > 0 || gradient[axis].hi < 0;
        singular = singular && cell_exact_zero(gradient[axis]);
    }
    result.flags |= regular ? camera_render_flag_regular : singular ? camera_render_flag_singular : camera_render_flag_uncertain;
    // Ошибка depth сохраняет приоритет над диагностикой нормали; Hit и его
    // геометрические границы остаются неизменными при любом цвете диагностики.
    if (!(result.flags & camera_render_flag_representative)) return result;
    if (!regular) {
        result.reason = singular ? camera_render_normal_singular : camera_render_normal_uncertain;
        result.rgba = singular ? camera_rgba(0, 220, 255) : camera_rgba(255, 210, 0);
        return result;
    }
    double3 value;
    value.x = camera_gradient_value(polynomial.k[1], polynomial.k[4], polynomial.k[5], polynomial.k[7], local.y, local.z);
    value.y = camera_gradient_value(polynomial.k[2], polynomial.k[4], polynomial.k[6], polynomial.k[7], local.x, local.z);
    value.z = camera_gradient_value(polynomial.k[3], polynomial.k[5], polynomial.k[6], polynomial.k[7], local.x, local.y);
    value /= display[0];
    const double3 view = double3(camera_view_dot(value, right), camera_view_dot(value, up), camera_view_dot(value, forward));
    const double scale = max(abs(view.x), max(abs(view.y), abs(view.z)));
    if (!cell_finite(scale) || scale <= 0) return result;
    // Масштаб в double сохраняет tiny нормаль при последующем float cast.
    const float3 scaled = float3(view / scale);
    const float3 normal = normalize(scaled);
    if (!all(isfinite(normal))) return result;
    const float2 uv = float2(0.5f * normal.x + 0.5f, 0.5f - 0.5f * normal.y);
    const float3 color = cameraMatcap.SampleLevel(cameraLinearClamp, uv, 0).rgb;
    if (!all(isfinite(color))) return result;
    const uint3 bytes = uint3(floor(255.0f * saturate(color) + 0.5f));
    result.rgba = camera_rgba(bytes.x, bytes.y, bytes.z);
    result.normal = normal; result.flags |= camera_render_flag_shade; result.reason = 0;
    return result;
}

#ifdef SDF_CAMERA_WIDE_TRACE
[numthreads(camera_wide_trace_threads, 1, 1)]
#else
[numthreads(camera_trace_threads, 1, 1)]
#endif
void CSMain(uint3 dispatch_id : SV_DispatchThreadID) {
    // Размеры b0 привязаны host к реальным allocations; metadata внутри input
    // остаётся проверяемым. Пропущенный packet сохранит Written=0 и сорвёт run.
    if (cameraFrame.first_ray >= cameraFrame.ray_count ||
        dispatch_id.x >= cameraFrame.ray_count - cameraFrame.first_ray ||
        cameraFrame.ray_count > (camera_render_output_cap / 4) / camera_output_stride ||
        cameraFrame.output_words != cameraFrame.ray_count * camera_output_stride ||
        !camera_render_output_origin_valid(cameraFrame.output_ray_origin, cameraFrame.ray_count,
            camera_output_stride == camera_viewport_words)) return;
    const uint slot = cameraFrame.first_ray + dispatch_id.x;
#ifdef SDF_CAMERA_SLAB_QUEUE
    // Хвост dispatch ограничен числом выживших, адреса внутри плитки — исходными ID.
    if (slot >= slab_queue.Load(0)) return;
    const uint ray = slab_queue.Load((slot + 2) * 4);
    if (ray >= cameraFrame.ray_count) return;
#else
    const uint ray = slot;
#endif
#ifdef SDF_CAMERA_CONTINUATION
    const uint cursor_slot = ray * camera_continuation_words * 4;
#ifdef SDF_CAMERA_FIRST_UNKNOWN
    cameraContinuation.Store(cursor_slot, 0);
#else
    if (cameraContinuation.Load(cursor_slot) != 1) return;
    if (cameraContinuation.Load(cursor_slot + 4) != camera_render_viewport_marker(cameraFrame.output_ray_origin, ray) ||
        cameraContinuation.Load(cursor_slot + 28) != cameraSnapshotGeneration) return;
#endif
#endif
    CameraRenderIO io;
    io.input_bytes = cameraFrame.input_bytes;
    cameraAtlas.GetDimensions(io.atlas_extent[0], io.atlas_extent[1], io.atlas_extent[2]);
    io.raw_count = io.atlas_extent[0] * io.atlas_extent[1] * io.atlas_extent[2];
    CameraRayHit hit = camera_render_trace(io, cameraFrame, ray);
#ifdef SDF_CAMERA_CONTINUATION
    if (hit.status == camera_continuation_deferred || hit.status == camera_continuation_bad_slot) return;
    cameraContinuation.Store4(cursor_slot + 112, uint4(hit.bricks, hit.cells, hit.visited, hit.depth));
#endif
    const CameraDisplayResult display = camera_shade(io, hit);
    hit.flags |= display.flags;
    if (display.reason != 0) {
        hit.detail = hit.reason; hit.reason = display.reason; hit.stage = camera_render_stage_shade;
    }
    const uint base = ray * camera_output_stride;
#ifdef SDF_CAMERA_VIEWPORT
    cameraFrameOutput[base] = display.rgba;
    cameraFrameOutput[base + 1] = asuint(display.depth);
    cameraFrameOutput[base + 2] = (hit.status << 16) | hit.flags | camera_render_flag_written;
    cameraFrameOutput[base + 3] = camera_render_viewport_marker(cameraFrame.output_ray_origin, ray);
#else
    for (uint word = 0; word < camera_frame_words; ++word) cameraFrameOutput[base + word] = 0;
    cameraFrameOutput[base + camera_frame_off_magic] = camera_frame_magic;
    cameraFrameOutput[base + camera_frame_off_version] = camera_frame_version;
    cameraFrameOutput[base + camera_frame_off_status] = hit.status;
    cameraFrameOutput[base + camera_frame_off_stage] = hit.stage;
    cameraFrameOutput[base + camera_frame_off_reason] = hit.reason;
    cameraFrameOutput[base + camera_frame_off_detail] = hit.detail;
    cameraFrameOutput[base + camera_frame_off_ray] = ray;
    cameraFrameOutput[base + camera_frame_off_job] = hit.job;
    cameraFrameOutput[base + camera_frame_off_bricks] = hit.bricks;
    cameraFrameOutput[base + camera_frame_off_cells] = hit.cells;
    cameraFrameOutput[base + camera_frame_off_visited] = hit.visited;
    cameraFrameOutput[base + camera_frame_off_depth] = hit.depth;
    cameraFrameOutput[base + camera_frame_off_enclosure_valid] = hit.cell.enclosure_valid;
    camera_store_double(base, camera_frame_off_u, hit.cell.local.lo);
    camera_store_double(base, camera_frame_off_u + 2, hit.cell.local.hi);
    camera_store_interval(base, camera_frame_off_time, hit.cell.time);
    for (uint axis = 0; axis < 3; ++axis) {
        cameraFrameOutput[base + camera_frame_off_cell_lower + axis] = asuint(hit.cell.cell_lower[axis]);
        camera_store_interval(base, camera_frame_off_local_position + axis * 4, hit.cell.local_position.axis[axis]);
        camera_store_interval(base, camera_frame_off_position + axis * 4, hit.cell.position.axis[axis]);
        cameraFrameOutput[base + camera_frame_off_normal + axis] = asuint(display.normal[axis]);
        cameraFrameOutput[base + camera_frame_off_representative + axis] = asuint(display.representative[axis]);
    }
    camera_store_event(base, camera_frame_off_entry, hit.current_entry);
    camera_store_event(base, camera_frame_off_exit, hit.current_exit);
    cameraFrameOutput[base + camera_frame_off_provenance] = hit.cell.provenance.kind;
    camera_store_double(base, camera_frame_off_provenance_u, hit.cell.provenance.u);
    cameraFrameOutput[base + camera_frame_off_rgba] = display.rgba;
    cameraFrameOutput[base + camera_frame_off_view_depth] = asuint(display.depth);
    for (uint corner = 0; corner < 8; ++corner) cameraFrameOutput[base + camera_frame_off_nodes + corner] = asuint(hit.nodes[corner]);
    // Единственный Written store следует за всеми payload stores.
    cameraFrameOutput[base + camera_frame_off_flags] = hit.flags | camera_render_flag_written;
#endif
}
