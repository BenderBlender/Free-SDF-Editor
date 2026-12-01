#include "../shaders/sdf_core.hlsli"

StructuredBuffer<float3> points : register(t0);
RWStructuredBuffer<float> distances : register(u0);
cbuffer Grid : register(b0) { uint firstPoint; uint pointCount; }

[numthreads(64, 1, 1)]
void CSMain(uint3 lane : SV_DispatchThreadID) {
    uint sampleIndex = firstPoint + lane.x;
    if (sampleIndex >= pointCount) return;
    float3 p = points[sampleIndex];
    float a = sdf_sphere(p, 50.0f);
    float b = sdf_sphere(sdf_translate(p, float3(30, 0, 0)), 40.0f);
    uint index = sampleIndex;
#define P(name) sdf_##name
#define OP(name) sdf_##name
#define G6_CASE(name, expr) distances[index] = (expr); index += pointCount;
#include "sdf_accuracy_cases.inc"
}
