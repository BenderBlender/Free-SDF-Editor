#include "atlas_traversal_layout.hlsli"
#include "../shaders/brick_atlas_access.hlsli"
RWTexture3D<float> fixtureAtlas : register(u0);
RWStructuredBuffer<uint> fixtureOutput : register(u1);

[numthreads(8, 8, 8)]
void CSMain(uint3 group : SV_GroupID, uint3 lane : SV_GroupThreadID) {
    BrickJob job = load_brick_job(group.x);
    uint local = lane.x + 8 * (lane.y + 8 * lane.z);
    int code = asint(atlasInput.Load(job.programOffset + 4 * local));
    // Пропуск только для отрицательной проверки: SNORM SRV не отличает
    // оставшийся сырой -32768 от корректного кода -32767.
    if (512 * group.x + local != skipNode)
        fixtureAtlas[job.atlasBase + lane] = float(code) / 32767.0f;
    GroupMemoryBarrierWithGroupSync();
    if (local == 0) fixtureOutput[sampleCount + group.x] = group.x == badStatusJob ? 1 : 0;
}
