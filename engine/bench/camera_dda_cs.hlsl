#include "camera_dda_trace.hlsli"
ByteAddressBuffer inputData : register(t0);
RWStructuredBuffer<uint> outputData : register(u0);
cbuffer Cases : register(b0) { uint firstLane; uint caseCount; uint traceCapacity; };

void storeDouble(uint offset, double value) {
    uint lo, hi;
    asuint(value, lo, hi);
    outputData[offset] = lo; outputData[offset + 1] = hi;
}
void storeEvent(uint offset, CameraEvent event) {
    storeDouble(offset, event.numerator_hi);
    storeDouble(offset + 2, event.numerator_lo);
    storeDouble(offset + 4, event.denominator);
}

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    const uint index = firstLane + id.x;
    if (index >= caseCount) return;
    const uint inputBase = index * 64;
    const uint words = camera_dda_header_words + traceCapacity * camera_dda_segment_words;
    const uint base = index * words;
    CameraRayBits ray;
    CameraDdaGrid grid;
    for (uint axis = 0; axis < 3; ++axis) {
        ray.origin[axis] = inputData.Load(inputBase + axis * 4);
        ray.direction[axis] = inputData.Load(inputBase + (3 + axis) * 4);
        grid.lower[axis] = asint(inputData.Load(inputBase + (8 + axis) * 4));
        grid.upper[axis] = asint(inputData.Load(inputBase + (11 + axis) * 4));
    }
    ray.near_bits = inputData.Load(inputBase + 24);
    ray.far_bits = inputData.Load(inputBase + 28);
    grid.pitch = inputData.Load(inputBase + 56);
    CameraDdaState state = camera_dda_begin(ray, grid);
    outputData[base] = state.status; outputData[base + 1] = state.reason;
    uint count = 0;
    while (state.status == camera_dda_active && count < traceCapacity) {
        const uint p = base + camera_dda_header_words + count * camera_dda_segment_words;
        for (uint axis = 0; axis < 3; ++axis) {
            outputData[p + axis] = state.index[axis];
            outputData[p + 3 + axis] = asuint(state.cell_lower[axis]);
        }
        outputData[p + 6] = state.entry_faces; outputData[p + 7] = state.exit_faces;
        storeEvent(p + 8, state.entry); storeEvent(p + 14, state.exit);
        outputData[p + 20] = state.segments;
        outputData[p + 21] = state.status; outputData[p + 22] = state.reason;
        outputData[p + 23] = camera_dda_trace_magic;
        ++count;
        state = camera_dda_advance(state);
    }
    outputData[base + 2] = state.status; outputData[base + 3] = state.reason;
    outputData[base + 4] = count; outputData[base + 5] = state.segment_bound;
    const uint overflow = state.status == camera_dda_active ? 1u : 0u;
    outputData[base + 6] = overflow;
    outputData[base + 7] = overflow != 0 ? 0u :
        (camera_dda_terminal_unchanged(state, camera_dda_advance(state)) ? 1u : 0u);
    outputData[base + 8] = state.segments;
    outputData[base + 9] = state.entry_faces; outputData[base + 10] = state.exit_faces;
    outputData[base + 11] = index; outputData[base + 12] = camera_dda_trace_magic;
    outputData[base + 13] = 0; outputData[base + 14] = 0; outputData[base + 15] = 0;
    // Неиспользованный хвост заполняем сами: readback не должен скрывать
    // неполную запись случайными нулями нового GPU-буфера.
    for (uint word = camera_dda_header_words + count * camera_dda_segment_words; word < words; ++word)
        outputData[base + word] = 0;
}
