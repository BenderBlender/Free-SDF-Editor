#include "../shaders/brick_atlas_layout.hlsli"

Texture3D<float> atlas : register(t1);
SamplerState linearClamp : register(s0);
RWStructuredBuffer<float> sampledValues : register(u1);

[numthreads(64, 1, 1)]
void CSMain(uint3 lane : SV_DispatchThreadID) {
    if (lane.x >= sampleCount) return;
    uint4 probe = atlasInput.Load4(sampleOffset + 16 * lane.x);
    BrickJob job = load_brick_job(probe.w);
    sampledValues[lane.x] = sample_sdf_brick(atlas, linearClamp, job.atlasBase, asfloat(probe.xyz), band);
}
