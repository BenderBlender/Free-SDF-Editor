#include "camera_cell_trace.hlsli"

ByteAddressBuffer inputData : register(t0);
RWStructuredBuffer<uint> outputData : register(u0);
cbuffer Cases : register(b0) { uint firstLane; uint caseCount; uint outputStride; };

void storeDouble(uint offset, double value) {
    uint lo, hi; asuint(value, lo, hi);
    outputData[offset] = lo; outputData[offset + 1] = hi;
}
void storeInterval(uint offset, CellInterval value) {
    storeDouble(offset, value.lo); storeDouble(offset + 2, value.hi);
}
void storeEvent(uint offset, CameraEvent value) {
    outputData[offset] = value.valid;
    storeDouble(offset + 1, value.numerator_hi);
    storeDouble(offset + 3, value.numerator_lo);
    storeDouble(offset + 5, value.denominator);
}
void storePoint(uint offset, CameraCellPoint value) {
    for (uint axis = 0; axis < 3; ++axis) storeInterval(offset + axis * 4, value.axis[axis]);
}

void writeMul(uint inputBase, uint outputBase) {
    const uint aLo = inputData.Load(inputBase + 4);
    const uint aHi = inputData.Load(inputBase + 8);
    const uint bLo = inputData.Load(inputBase + 12);
    const uint bHi = inputData.Load(inputBase + 16);
    const double a = asdouble(aLo, aHi), b = asdouble(bLo, bHi);
    const CellInterval result = cell_bound_mul(a, b);
    const uint valid = cell_valid_interval(result) ? 1u : 0u;
    outputData[outputBase] = camera_cell_packet_magic;
    outputData[outputBase + 1] = camera_cell_packet_version;
    outputData[outputBase + 2] = camera_cell_kind_mul;
    outputData[outputBase + 3] = camera_cell_mul_used_words;
    outputData[outputBase + 4] = valid;
    outputData[outputBase + 5] = valid != 0 && result.lo == result.hi ? 1u : 0u;
    outputData[outputBase + 6] = aLo; outputData[outputBase + 7] = aHi;
    outputData[outputBase + 8] = bLo; outputData[outputBase + 9] = bHi;
    storeInterval(outputBase + 10, result);
}

void writeTrace(uint inputBase, uint outputBase) {
    CameraRayBits ray; CameraDdaGrid grid;
    for (uint axis = 0; axis < 3; ++axis) {
        ray.origin[axis] = inputData.Load(inputBase + (1 + axis) * 4);
        ray.direction[axis] = inputData.Load(inputBase + (4 + axis) * 4);
        grid.lower[axis] = asint(inputData.Load(inputBase + (9 + axis) * 4));
        grid.upper[axis] = asint(inputData.Load(inputBase + (12 + axis) * 4));
    }
    ray.near_bits = inputData.Load(inputBase + 28);
    ray.far_bits = inputData.Load(inputBase + 32);
    grid.pitch = inputData.Load(inputBase + 60);
    const uint segmentIndex = inputData.Load(inputBase + 64);
    const uint tauPower = inputData.Load(inputBase + 100);
    int nodes[8];
    for (uint corner = 0; corner < 8; ++corner)
        nodes[corner] = asint(inputData.Load(inputBase + (17 + corner) * 4));

    CameraDdaState state = camera_dda_begin(ray, grid);
    for (uint step = 0; step < segmentIndex && state.status == camera_dda_active; ++step)
        state = camera_dda_advance(state);
    const CameraCellSegment prepared = camera_cell_prepare(state);
    const uint zeroFaces = camera_cell_zero_faces(nodes);
    CellNode controls;
    // Один prepared segment и одни controls питают trace и первый root:
    // повторная exact подготовка внутри wrapper здесь не нужна.
    const CameraCellHit hit = camera_cell_first_hit_prepared(nodes, prepared, tauPower, controls);
    const uint zeroControls = camera_cell_zero_control_mask(controls);

    outputData[outputBase] = camera_cell_packet_magic;
    outputData[outputBase + 1] = camera_cell_packet_version;
    outputData[outputBase + 2] = camera_cell_kind_trace;
    outputData[outputBase + 3] = camera_cell_packet_words;
    outputData[outputBase + 4] = prepared.valid;
    outputData[outputBase + 5] = prepared.status;
    outputData[outputBase + 6] = prepared.reason;
    outputData[outputBase + 7] = prepared.detail;
    outputData[outputBase + 8] = zeroFaces; outputData[outputBase + 9] = zeroControls;
    outputData[outputBase + 10] = hit.local.status;
    outputData[outputBase + 11] = hit.local.reason;
    outputData[outputBase + 12] = hit.local.visited;
    outputData[outputBase + 13] = hit.local.depth;
    outputData[outputBase + 14] = hit.detail; outputData[outputBase + 15] = hit.cells;
    for (uint axis = 0; axis < 3; ++axis) outputData[outputBase + 16 + axis] = asuint(hit.cell_lower[axis]);
    outputData[outputBase + 19] = hit.enclosure_valid;
    outputData[outputBase + 20] = hit.provenance.kind;
    outputData[outputBase + 21] = tauPower; outputData[outputBase + 22] = segmentIndex;
    storeDouble(outputBase + 24, hit.local.lo); storeDouble(outputBase + 26, hit.local.hi);
    storeEvent(outputBase + camera_cell_off_event_entry, prepared.entry);
    storeEvent(outputBase + camera_cell_off_event_exit, prepared.exit);
    storeInterval(outputBase + camera_cell_off_time_entry, prepared.entry_time);
    storeInterval(outputBase + camera_cell_off_time_exit, prepared.exit_time);
    storePoint(outputBase + camera_cell_off_point_a, prepared.a);
    storePoint(outputBase + camera_cell_off_point_b, prepared.b);
    for (uint control = 0; control < 4; ++control)
        storeInterval(outputBase + camera_cell_off_controls + control * 4, controls.b[control]);
    storeInterval(outputBase + camera_cell_off_hit_time, hit.time);
    storePoint(outputBase + camera_cell_off_local_position, hit.local_position);
    storePoint(outputBase + camera_cell_off_position, hit.position);
    storeEvent(outputBase + camera_cell_off_provenance_entry, hit.provenance.entry);
    storeEvent(outputBase + camera_cell_off_provenance_exit, hit.provenance.exit);
    storeDouble(outputBase + camera_cell_off_provenance_u, hit.provenance.u);
}

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    const uint index = firstLane + id.x;
    if (index >= caseCount) return;
    const uint inputBase = index * camera_cell_input_words * 4;
    const uint outputBase = index * outputStride;
    // Один shader/dispatch обслуживает оба набора в одном guarded batch; kind
    // в raw input не даёт смешать double vectors с cell-параметрами.
    for (uint word = 0; word < outputStride; ++word) outputData[outputBase + word] = 0;
    const uint kind = inputData.Load(inputBase);
    if (kind == camera_cell_kind_trace) writeTrace(inputBase, outputBase);
    else if (kind == camera_cell_kind_mul) writeMul(inputBase, outputBase);
    else {
        outputData[outputBase] = camera_cell_packet_magic;
        outputData[outputBase + 1] = camera_cell_packet_version;
        outputData[outputBase + 2] = 0xffffffffu;
        outputData[outputBase + 3] = camera_cell_packet_words;
    }
}
