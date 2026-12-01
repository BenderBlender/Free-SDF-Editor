#include "../shaders/camera_event.hlsli"
ByteAddressBuffer inputData : register(t0);
RWStructuredBuffer<uint> outputData : register(u0);
cbuffer Cases : register(b0) { uint firstLane; uint caseCount; };

CameraEvent read_event(uint base) {
    const uint kind = inputData.Load(base);
    if (kind == 0) return camera_event_face(asint(inputData.Load(base + 4)), inputData.Load(base + 8), inputData.Load(base + 12));
    if (kind == 1) return camera_event_parameter(inputData.Load(base + 8));
    return camera_event_invalid();
}

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    const uint index = firstLane + id.x;
    if (index >= caseCount) return;
    const uint base = index * 32;
    const CameraEvent a = read_event(base), b = read_event(base + 16);
    const CameraEventOrder comparison = camera_event_compare(a, b);
    outputData[index * 16] = comparison.valid;
    outputData[index * 16 + 1] = asuint(comparison.order);
    outputData[index * 16 + 2] = a.valid;
    outputData[index * 16 + 3] = b.valid;
    uint mask = 0;
    [unroll] for (uint i = 0; i < 4; ++i) {
        const uint offset = base + (i / 2) * 16 + 8 + (i % 2) * 4;
        const CameraRawNumber decoded = camera_event_decode(inputData.Load(offset));
        uint low, high;
        asuint(decoded.value, low, high);
        outputData[index * 16 + 6 + 2 * i] = low;
        outputData[index * 16 + 7 + 2 * i] = high;
        mask |= decoded.valid << i;
    }
    outputData[index * 16 + 4] = mask;
    outputData[index * 16 + 5] = 0;
    outputData[index * 16 + 14] = index;
    outputData[index * 16 + 15] = 0xc011faceu;
}
