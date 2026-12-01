#include "brick_cache.hlsli"

Texture2D<float4> gHdrIn : register(t0);      // Accumulated HDR or OIDN denoised RGB32F
Texture2D<float4> gAlbedoAux : register(t1);
Texture2D<float4> gNormalAux : register(t2);

RWTexture2D<unorm float4> gFrameOut : register(u0);

ConstantBuffer<LodRenderConstants> gFrame : register(b0);
ConstantBuffer<RenderEnvGPU> gEnv : register(b1);

float3 aces_tonemap(float3 x) {
    const float a = 2.51f;
    const float b = 0.03f;
    const float c = 2.43f;
    const float d = 0.59f;
    const float e = 0.14f;
    return saturate((x * (a * x + b)) / (x * (c * x + d) + e));
}

float3 reinhard_tonemap(float3 x) {
    return saturate(x / (x + float3(0.85f, 0.85f, 0.85f)) * 1.35f);
}

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID) {
    const uint px = dtid.x;
    const uint py = dtid.y;
    if (px >= gFrame.width || py >= gFrame.height) return;

    const float3 c0 = gHdrIn.Load(int3(px, py, 0)).rgb;
    const float3 a0 = gAlbedoAux.Load(int3(px, py, 0)).rgb;
    const float3 n0 = gNormalAux.Load(int3(px, py, 0)).rgb;

    const bool hasOidn = (gEnv.flags & 8u) != 0u;
    const float denStr = hasOidn ? 0.0f : saturate(gEnv.denoiseStrength);

    float3 hdr = c0;
    if (denStr > 0.01f && gEnv.sampleIndex < 64u) {
        // Real-time edge-preserving 5x5 Cross-Bilateral Filter
        const float sppFade = saturate(1.0f - float(gEnv.sampleIndex) / 48.0f);
        const float effStr = denStr * lerp(0.25f, 1.0f, sppFade);
        float3 sum = c0;
        float wSum = 1.0f;
        const int wMax = int(gFrame.width) - 1;
        const int hMax = int(gFrame.height) - 1;
        const int radius = (gEnv.sampleIndex < 8u) ? 2 : 1;

        [loop]
        for (int dy = -radius; dy <= radius; ++dy) {
            [loop]
            for (int dx = -radius; dx <= radius; ++dx) {
                if (dx == 0 && dy == 0) continue;
                const int2 q = int2(clamp(int(px) + dx, 0, wMax), clamp(int(py) + dy, 0, hMax));
                const float3 ci = gHdrIn.Load(int3(q, 0)).rgb;
                const float3 ai = gAlbedoAux.Load(int3(q, 0)).rgb;
                const float3 ni = gNormalAux.Load(int3(q, 0)).rgb;

                const float wNorm = pow(saturate(dot(n0, ni)), 18.0f);
                const float wAlb = exp(-dot(ai - a0, ai - a0) * 18.0f);
                const float lumDiff = dot(ci - c0, float3(0.299f, 0.587f, 0.114f));
                const float wLum = exp(-(lumDiff * lumDiff) * lerp(2.2f, 0.35f, effStr));
                const float wSpat = exp(-0.18f * float(dx * dx + dy * dy));
                const float w = wNorm * wAlb * wLum * wSpat * effStr;
                sum += ci * w;
                wSum += w;
            }
        }
        hdr = sum / max(wSum, 1e-4f);
    }

    // Subtle HDR glow gather on bright emissive / solar highlights
    if (gEnv.bloomIntensity > 0.005f) {
        float3 bloom = float3(0, 0, 0);
        const int wMax = int(gFrame.width) - 1;
        const int hMax = int(gFrame.height) - 1;
        [unroll]
        for (int dy = -2; dy <= 2; dy += 2) {
            [unroll]
            for (int dx = -2; dx <= 2; dx += 2) {
                const int2 q = int2(clamp(int(px) + dx * 2, 0, wMax), clamp(int(py) + dy * 2, 0, hMax));
                const float3 s = gHdrIn.Load(int3(q, 0)).rgb;
                const float l = max(s.r, max(s.g, s.b));
                if (l > 1.15f) bloom += s * ((l - 1.15f) / max(l, 1e-3f));
            }
        }
        hdr += (bloom / 9.0f) * gEnv.bloomIntensity;
    }

    hdr *= max(gEnv.exposureScale, 0.01f);

    // Vignette
    if (gEnv.vignette > 1e-3f) {
        const float2 uv = float2((float(px) + 0.5f) / float(gFrame.width), (float(py) + 0.5f) / float(gFrame.height)) * 2.0f - 1.0f;
        const float r2 = dot(uv, uv);
        hdr *= saturate(1.0f - r2 * 0.25f * gEnv.vignette);
    }

    float3 mapped = ((gEnv.flags & 1u) != 0u) ? aces_tonemap(hdr) : reinhard_tonemap(hdr);
    mapped = pow(max(mapped, 0.0f), gEnv.invGamma);
    gFrameOut[uint2(px, py)] = float4(saturate(mapped), 1.0f);
}
