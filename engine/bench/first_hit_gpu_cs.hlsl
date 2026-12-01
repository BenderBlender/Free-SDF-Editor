#include "s2_first_hit.hlsli"

ByteAddressBuffer data : register(t0);
RWStructuredBuffer<uint> outputWords : register(u0);
cbuffer FirstHitParams : register(b0) {
    uint firstLane;
    uint xyXBits;
    uint xyYBits;
    uint entryBits;
    uint exitBits;
    uint editCount;
    uint programOffset;
    uint programCount;
};

[numthreads(64, 1, 1)]
void CSMain(uint3 dispatchId : SV_DispatchThreadID) {
    uint lane = firstLane + dispatchId.x;
    if (lane != firstLane) return;

    float2 xy = float2(asfloat(xyXBits), asfloat(xyYBits));
    S2Hit hit = s2_first_hit(data, editCount, programOffset, programCount, xy,
                             asfloat(entryBits), asfloat(exitBits));
    uint base = lane * 4;
    outputWords[base + 0] = hit.status;
    outputWords[base + 1] = asuint(hit.depth);
    outputWords[base + 2] = hit.reason;
    outputWords[base + 3] = asuint(hit.error);
}
