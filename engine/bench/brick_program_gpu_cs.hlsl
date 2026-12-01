#include "../shaders/brick_program.hlsli"

ByteAddressBuffer inputData : register(t0);
RWStructuredBuffer<float> outputField : register(u0);
cbuffer Grid : register(b0) {
    uint firstPoint, editCount, fullOffset, fullCount;
    uint selectedOffset, selectedCount, pointsOffset, pointCount;
    uint bandBits, evaluationBandBits;
}

[numthreads(64, 1, 1)]
void CSMain(uint3 lane : SV_DispatchThreadID) {
    uint i = firstPoint + lane.x;
    if (i >= pointCount) return;
    float3 position = asfloat(inputData.Load3(pointsOffset + 12 * i));
    float band = asfloat(bandBits);
    float evaluationBand = asfloat(evaluationBandBits);
    outputField[i] = eval_brick_program(inputData, editCount, fullOffset, fullCount, position, band, evaluationBand);
    outputField[pointCount + i] = eval_brick_program(inputData, editCount, selectedOffset, selectedCount,
                                                   position, band, evaluationBand);
}
