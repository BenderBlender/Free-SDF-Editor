#include "../shaders/camera_quotient.hlsli"
ByteAddressBuffer inputData : register(t0);
RWStructuredBuffer<uint> outputData : register(u0);
cbuffer Cases : register(b0) { uint firstLane; uint caseCount; };

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    const uint index = firstLane + id.x;
    if (index >= caseCount) return;
    const uint base = index * 32;
    const uint kind = inputData.Load(base);
    CameraEvent event = camera_event_invalid();
    if (kind == 0) event = camera_event_face(asint(inputData.Load(base + 4)),
        inputData.Load(base + 8), inputData.Load(base + 12));
    else if (kind == 1) event = camera_event_parameter(inputData.Load(base + 8));
    const uint seeded = inputData.Load(base + 16);
    const double seed = asdouble(inputData.Load(base + 20), inputData.Load(base + 24));
    CameraEventInterval result;
    if (seeded != 0) result = camera_event_interval_seeded(event, seed);
    else result = camera_event_interval(event);
    outputData[index * 12] = result.valid;
    outputData[index * 12 + 1] = result.reason;
    outputData[index * 12 + 2] = result.steps;
    outputData[index * 12 + 3] = 0;
    uint lo, hi;
    asuint(result.lo, lo, hi);
    outputData[index * 12 + 4] = lo; outputData[index * 12 + 5] = hi;
    asuint(result.hi, lo, hi);
    outputData[index * 12 + 6] = lo; outputData[index * 12 + 7] = hi;
    outputData[index * 12 + 8] = index;
    outputData[index * 12 + 9] = 0xc011d17eu;
    outputData[index * 12 + 10] = 0;
    outputData[index * 12 + 11] = 0;
}
