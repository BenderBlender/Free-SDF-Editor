#include "../shaders/sdf_operations.hlsli"

struct Sample {
    uint operation;
    uint blend;
    float a;
    float b;
    float k;
    float band;
};

StructuredBuffer<Sample> samples : register(t0);
RWStructuredBuffer<float> distances : register(u0);
cbuffer Grid : register(b0) { uint firstSample; uint sampleCount; }

[numthreads(64, 1, 1)]
void CSMain(uint3 lane : SV_DispatchThreadID) {
    uint index = firstSample + lane.x;
    if (index >= sampleCount) return;
    Sample sample = samples[index];
    float distance = sdf_apply_operation(sample.operation, sample.blend, sample.a, sample.b, sample.k);
    distances[index] = sample.band > 0.0f ? clamp(distance, -sample.band, sample.band) : distance;
}
