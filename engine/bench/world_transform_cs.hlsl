#include "../shaders/sdf_transform.hlsli"

struct Sample {
    SdfTransform transform;
    float3 world;
    uint type;
    float params[8];
};

StructuredBuffer<Sample> samples : register(t0);
RWStructuredBuffer<float> outputs : register(u0);
cbuffer Grid : register(b0) { uint firstSample; uint sampleCount; }

[numthreads(64, 1, 1)]
void CSMain(uint3 lane : SV_DispatchThreadID) {
    uint index = firstSample + lane.x;
    if (index >= sampleCount) return;
    Sample sample = samples[index];
    float3 local = sdf_apply_transform(sample.world, sample.transform);
    uint slot = 4 * index;
    outputs[slot] = local.x;
    outputs[slot + 1] = local.y;
    outputs[slot + 2] = local.z;
    outputs[slot + 3] = sdf_eval_primitive_world(sample.type, sample.world, sample.transform, sample.params);
}
