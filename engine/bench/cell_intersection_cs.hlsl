#include "../shaders/cell_intersection.hlsli"
ByteAddressBuffer inputData : register(t0);
RWStructuredBuffer<uint> outputData : register(u0);
cbuffer Cases : register(b0) { uint firstLane; uint caseCount; };

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    uint index = firstLane + id.x;
    if (index >= caseCount) return;
    uint base = index * 64;
    int nodes[8]; uint a[3], b[3];
    [unroll] for (uint i = 0; i < 8; ++i) nodes[i] = asint(inputData.Load(base + 4 * i));
    [unroll] for (uint i = 0; i < 3; ++i) {
        a[i] = inputData.Load(base + 32 + 4 * i);
        b[i] = inputData.Load(base + 44 + 4 * i);
    }
    CellHit hit = cell_first_hit(nodes, a, b, inputData.Load(base + 56));
    uint lowLo, highLo, lowHi, highHi;
    asuint(hit.lo, lowLo, highLo);
    asuint(hit.hi, lowHi, highHi);
    outputData[index * 8] = hit.status;
    outputData[index * 8 + 1] = hit.reason;
    outputData[index * 8 + 2] = lowLo;
    outputData[index * 8 + 3] = highLo;
    outputData[index * 8 + 4] = lowHi;
    outputData[index * 8 + 5] = highHi;
    outputData[index * 8 + 6] = hit.visited;
    outputData[index * 8 + 7] = hit.depth;
}
