#include "brick_atlas_layout.hlsli"
#include "brick_program.hlsli"

RWTexture3D<float> atlasOut : register(u0);
RWStructuredBuffer<uint> jobStatus : register(u1);
groupshared uint invalidValue;

[numthreads(8, 8, 8)]
void CSMain(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID, uint lane : SV_GroupIndex) {
    if (group.x >= jobCount) return;
    if (lane == 0) invalidValue = 0;
    GroupMemoryBarrierWithGroupSync();
    BrickJob job = load_brick_job(group.x);
    float3 position = float3(job.latticeBase + int3(local)) * spacing;
    float distance = eval_brick_program(atlasInput, editCount, job.programOffset, job.programCount,
                                        position, band, evaluationBand);
    // Коды SNORM не хранят NaN. Отдельный флаг не даст принять ошибку вычисления за ноль поля.
    if (!isfinite(distance)) {
        InterlockedOr(invalidValue, 1u);
        distance = band;
    }
    atlasOut[job.atlasBase + local] = distance / band;
    GroupMemoryBarrierWithGroupSync();
    if (lane == 0) jobStatus[sampleCount + group.x] = invalidValue;
}
