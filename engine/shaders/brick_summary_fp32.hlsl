#include "render_fp32_common.hlsli"

ByteAddressBuffer gJobsBuf : register(t0);
Texture3D<float> gAtlasTex : register(t1);
RWByteAddressBuffer gSummariesOut : register(u0);
ConstantBuffer<BrickSummaryConstants> gSummary : register(b0);

groupshared int sMin[512];
groupshared int sMax[512];

[numthreads(8, 8, 8)]
void CSMain(uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID, uint gi : SV_GroupIndex) {
    const uint job = gid.x;
    if (job >= gSummary.jobCount) return;

    const uint3 atlasBase = gJobsBuf.Load3(gSummary.jobsByteOffset + job * 32u + 16u);
    const float v = gAtlasTex.Load(int4(int3(atlasBase + gtid), 0));
    const int code = isfinite(v) ? int(round(clamp(v, -1.0f, 1.0f) * 32767.0f)) : -32768;

    sMin[gi] = code;
    sMax[gi] = code;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 256u; stride >= 1u; stride >>= 1u) {
        if (gi < stride) {
            sMin[gi] = min(sMin[gi], sMin[gi + stride]);
            sMax[gi] = max(sMax[gi], sMax[gi + stride]);
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (gi == 0u) {
        const int mn = sMin[0];
        const int mx = sMax[0];
        const uint sign = (mn > 0) ? render_fp32_sign_positive
                        : ((mx < 0) ? render_fp32_sign_negative : render_fp32_sign_may_contain);
        gSummariesOut.Store3(gSummary.summariesByteOffset + job * 12u,
                             uint3(asuint(mn), asuint(mx), sign));
    }
}
