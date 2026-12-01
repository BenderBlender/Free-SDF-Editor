#include "../shaders/sdf_dispatch.hlsli"

struct Sample {
    float3 position;
    uint type;
    float params[8];
};

StructuredBuffer<Sample> samples : register(t0);
RWStructuredBuffer<float> distances : register(u0);
cbuffer Grid : register(b0) { uint firstSample; uint sampleCount; }

[numthreads(64, 1, 1)]
void CSMain(uint3 lane : SV_DispatchThreadID) {
    uint index = firstSample + lane.x;
    if (index >= sampleCount) return;
    Sample sample = samples[index];
    distances[index] = sdf_eval_primitive(sample.type, sample.position, sample.params);
}
