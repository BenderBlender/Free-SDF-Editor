#include "brick_cache.hlsli"
#include "normals.hlsli"

ByteAddressBuffer gDiagIn : register(t0);
RWTexture2D<unorm float4> gFrameOut : register(u0);

struct LodSsaoConstants {
    LodRenderConstants frame;
    float aoRadiusMm;
    float aoStrength;
    uint pad0;
    uint pad1;
};

ConstantBuffer<LodSsaoConstants> gSsao : register(b0);

float3 reconstruct_ray_pos(uint px, uint py, float hitT) {
    const float3 camEye = float3(gSsao.frame.eyeX, gSsao.frame.eyeY, gSsao.frame.eyeZ);
    const float3 camRight = float3(gSsao.frame.rightX, gSsao.frame.rightY, gSsao.frame.rightZ);
    const float3 camUp = float3(gSsao.frame.upX, gSsao.frame.upY, gSsao.frame.upZ);
    const float3 camForward = float3(gSsao.frame.forwardX, gSsao.frame.forwardY, gSsao.frame.forwardZ);

    const float nx = 2.0f * (float(px) + 0.5f) / float(gSsao.frame.width) - 1.0f;
    const float ny = 1.0f - 2.0f * (float(py) + 0.5f) / float(gSsao.frame.height);

    float3 rayO = camEye;
    float3 rayD = camForward;
    if (gSsao.frame.orthoMode != 0u) {
        rayO = mad(camRight, nx * gSsao.frame.projScaleX, mad(camUp, ny * gSsao.frame.projScaleY, camEye));
    } else {
        rayD = mad(camRight, nx * gSsao.frame.projScaleX, mad(camUp, ny * gSsao.frame.projScaleY, camForward));
    }
    return mad(hitT, rayD, rayO);
}

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID) {
    const uint px = dtid.x;
    const uint py = dtid.y;
    const uint w = gSsao.frame.width;
    const uint h = gSsao.frame.height;
    if (px >= w || py >= h) return;

    const uint4 diag = gDiagIn.Load4((py * w + px) * 16u);
    const float viewDepth = asfloat(diag.x);
    const float hitT = asfloat(diag.y);
    const uint hitStatus = (diag.z >> 28) & 0xfu;
    if (hitStatus == 0u || !isfinite(viewDepth) || viewDepth > gSsao.frame.farT || !isfinite(hitT)) {
        return;
    }

    const float3 worldP = reconstruct_ray_pos(px, py, hitT);
    const float3 worldN = unpack_oct16_normal(diag.w);

    const float radiusMm = max(gSsao.aoRadiusMm, 0.5f);
    const float pxPerMm = (gSsao.frame.orthoMode != 0u)
        ? (0.5f * float(h) / max(gSsao.frame.projScaleY, 1e-4f))
        : (0.5f * float(h) / max(viewDepth * gSsao.frame.projScaleY, 1e-4f));
    const float maxPixRad = clamp(radiusMm * pxPerMm, 3.0f, 22.0f);

    // Interleaved gradient noise angle rotation to suppress regular ring artifacts at 8 taps
    const float noise = frac(52.9829189f * frac(dot(float2(px, py), float2(0.06711056f, 0.00583715f))));
    const float baseAngle = noise * 6.2831853f;
    const float bias = max(0.03f, 0.008f * radiusMm);
    const float invR2 = 1.0f / (radiusMm * radiusMm);

    float occ = 0.0f;
    [unroll]
    for (uint i = 0u; i < 8u; ++i) {
        const float fracI = (float(i) + 0.5f) / 8.0f;
        const float angle = baseAngle + float(i) * 2.39996323f; // Golden angle
        const float rPx = lerp(2.0f, maxPixRad, sqrt(fracI));
        const int sx = clamp(int(px) + int(round(cos(angle) * rPx)), 0, int(w) - 1);
        const int sy = clamp(int(py) + int(round(sin(angle) * rPx)), 0, int(h) - 1);

        const uint4 sDiag = gDiagIn.Load4((uint(sy) * w + uint(sx)) * 16u);
        const float sDepth = asfloat(sDiag.x);
        const float sHitT = asfloat(sDiag.y);
        const uint sStatus = (sDiag.z >> 28) & 0xfu;
        if (sStatus == 0u || !isfinite(sDepth) || sDepth > gSsao.frame.farT || !isfinite(sHitT)) continue;

        const float3 sWorldP = reconstruct_ray_pos(uint(sx), uint(sy), sHitT);
        const float3 diff = sWorldP - worldP;
        const float dist2 = dot(diff, diff);
        if (dist2 <= 1e-8f || dist2 >= radiusMm * radiusMm) continue;

        const float dist = sqrt(dist2);
        const float nd = dot(worldN, diff / dist) - 0.14f;
        if (nd > 0.0f && dist > bias) {
            const float rangeFade = saturate(1.0f - dist2 * invR2);
            occ += saturate(nd * 1.4f) * rangeFade;
        }
    }

    const float ao = clamp(1.0f - (occ * (1.35f / 8.0f)) * clamp(gSsao.aoStrength, 0.0f, 1.5f), 0.40f, 1.0f);
    float4 c = gFrameOut[uint2(px, py)];
    c.rgb *= ao;
    gFrameOut[uint2(px, py)] = c;
}
