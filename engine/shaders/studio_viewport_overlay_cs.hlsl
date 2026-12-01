#include "brick_cache.hlsli"
#include "normals.hlsli"

Texture2D<float4> gSceneIn : register(t0);
ByteAddressBuffer gDiagIn : register(t1);
Texture2D<float4> gRefTex0 : register(t2);
Texture2D<float4> gRefTex1 : register(t3);
Texture2D<float4> gRefTex2 : register(t4);
SamplerState gLinearClamp : register(s0);

RWTexture2D<unorm float4> gCompositeOut : register(u0);

struct RefPlaneGPU {
    float4 centerAndHalfW; // xyz = world center (Y-up mm), w = half width mm
    float4 rightAndHalfH;  // xyz = right axis, w = half height mm
    float4 upAndFrontA;    // xyz = up axis, w = front opacity
    uint enabled;
    float backAlpha;
    uint pad0;
    uint pad1;
};

struct StudioOverlayCB {
    LodRenderConstants frame;

    uint overlayFlags; // bit0=grid, bit1=brushRing, bit2=gizmoGuides, bit3=wireframe, bit4=mirrorPlanes
    float gridMinorMm;
    float gridMajorMm;
    float gridRadiusMm;

    float mousePx;
    float mousePy;
    float brushRadiusMm;
    uint brushColorRGBA;

    float4 gizmoOriginAndScale; // xyz = world origin, w = guide length mm
    float4 gizmoAxisX;
    float4 gizmoAxisY;
    float4 gizmoAxisZ;

    RefPlaneGPU refPlanes[3];

    float4 mirrorOriginAndExtent; // xyz = mirror pivot world (Y-up mm), w = half extent mm
    float4 mirrorAxisX;           // xyz = mirror X normal, w > 0.5 if active
    float4 mirrorAxisY;           // xyz = mirror Y normal, w > 0.5 if active
    float4 mirrorAxisZ;           // xyz = mirror Z normal, w > 0.5 if active
};

ConstantBuffer<StudioOverlayCB> gCb : register(b0);

void make_ray(float px, float py, out float3 rayO, out float3 rayD) {
    const float3 camEye = float3(gCb.frame.eyeX, gCb.frame.eyeY, gCb.frame.eyeZ);
    const float3 camRight = float3(gCb.frame.rightX, gCb.frame.rightY, gCb.frame.rightZ);
    const float3 camUp = float3(gCb.frame.upX, gCb.frame.upY, gCb.frame.upZ);
    const float3 camForward = float3(gCb.frame.forwardX, gCb.frame.forwardY, gCb.frame.forwardZ);

    const float nx = 2.0f * (px + 0.5f) / float(gCb.frame.width) - 1.0f;
    const float ny = 1.0f - 2.0f * (py + 0.5f) / float(gCb.frame.height);

    rayO = camEye;
    rayD = camForward;
    if (gCb.frame.orthoMode != 0u) {
        rayO = mad(camRight, nx * gCb.frame.projScaleX, mad(camUp, ny * gCb.frame.projScaleY, camEye));
    } else {
        rayD = mad(camRight, nx * gCb.frame.projScaleX, mad(camUp, ny * gCb.frame.projScaleY, camForward));
    }
}

float3 blend_over(float3 dst, float3 src, float a) {
    return lerp(dst, src, saturate(a));
}

float4 sample_ref_tex(uint idx, float2 uv) {
    if (idx == 0u) return gRefTex0.SampleLevel(gLinearClamp, uv, 0);
    if (idx == 1u) return gRefTex1.SampleLevel(gLinearClamp, uv, 0);
    return gRefTex2.SampleLevel(gLinearClamp, uv, 0);
}

float dist_to_segment_3d(float3 p, float3 a, float3 b, out float tSeg) {
    const float3 ab = b - a;
    const float denom = max(dot(ab, ab), 1e-8f);
    tSeg = saturate(dot(p - a, ab) / denom);
    return length(p - (a + ab * tSeg));
}

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID) {
    const uint px = dtid.x;
    const uint py = dtid.y;
    const uint w = gCb.frame.width;
    const uint h = gCb.frame.height;
    if (px >= w || py >= h) return;

    float3 col = gSceneIn[uint2(px, py)].rgb;

    const uint4 diag = gDiagIn.Load4((py * w + px) * 16u);
    const float sceneViewD = asfloat(diag.x);
    const float sceneHitT = asfloat(diag.y);
    const uint sceneStatus = (diag.z >> 28) & 0xfu;
    const bool hasSceneHit = (sceneStatus != 0u) && isfinite(sceneViewD) && (sceneViewD <= gCb.frame.farT);
    const float sceneDepth = hasSceneHit ? sceneViewD : 1e30f;

    float3 rayO, rayD;
    make_ray(float(px), float(py), rayO, rayD);
    const float3 camFwd = float3(gCb.frame.forwardX, gCb.frame.forwardY, gCb.frame.forwardZ);
    const float3 sceneHitWorld = hasSceneHit ? mad(sceneHitT, rayD, rayO) : float3(0, 0, 0);

    // 1. 3D Ground Grid at Y = 0 (Z-tested against diag_buf linear viewDepth)
    if ((gCb.overlayFlags & 1u) != 0u && abs(rayD.y) > 1e-5f) {
        const float tGrid = -rayO.y / rayD.y;
        if (tGrid >= gCb.frame.nearT && tGrid <= gCb.frame.farT) {
            const float3 gp = mad(tGrid, rayD, rayO);
            const float gridViewD = dot(gp - float3(gCb.frame.eyeX, gCb.frame.eyeY, gCb.frame.eyeZ), camFwd);
            const float r2d = length(gp.xz);
            if (gridViewD < sceneDepth + 0.02f && r2d < gCb.gridRadiusMm) {
                const float minor = max(gCb.gridMinorMm, 1.0f);
                const float major = max(gCb.gridMajorMm, minor);

                // Screen-space pixel footprint for crisp anti-aliased grid lines
                const float pxSize = max(0.05f, (gCb.frame.orthoMode != 0u ? 1.0f : gridViewD) *
                                         (2.0f * gCb.frame.projScaleY / float(max(h, 1u))));

                const float2 cMin = abs(frac(gp.xz / minor - 0.5f) - 0.5f) * minor;
                const float lineMin = 1.0f - saturate(min(cMin.x, cMin.y) / (pxSize * 1.15f));
                const float2 cMaj = abs(frac(gp.xz / major - 0.5f) - 0.5f) * major;
                const float lineMaj = 1.0f - saturate(min(cMaj.x, cMaj.y) / (pxSize * 1.45f));

                const float axisX = 1.0f - saturate(abs(gp.z) / (pxSize * 1.75f));
                const float axisZ = 1.0f - saturate(abs(gp.x) / (pxSize * 1.75f));
                const float distFade = 1.0f - smoothstep(0.55f * gCb.gridRadiusMm, gCb.gridRadiusMm, r2d);

                float3 gcol = float3(0.24f, 0.27f, 0.31f);
                float ga = lineMin * 0.22f;
                if (lineMaj > 0.0f) {
                    gcol = lerp(gcol, float3(0.40f, 0.44f, 0.50f), lineMaj);
                    ga = max(ga, lineMaj * 0.48f);
                }
                if (axisX > 0.0f) {
                    gcol = lerp(gcol, float3(0.86f, 0.30f, 0.30f), axisX);
                    ga = max(ga, axisX * 0.72f);
                }
                if (axisZ > 0.0f) {
                    gcol = lerp(gcol, float3(0.32f, 0.56f, 0.90f), axisZ);
                    ga = max(ga, axisZ * 0.72f);
                }
                col = blend_over(col, gcol, ga * distFade);
            }
        }
    }

    // 2. 3D Reference Planes (up to 3, analytic ray-quad intersection + X-Ray Ghost alpha behind mesh)
    [unroll]
    for (uint pi = 0u; pi < 3u; ++pi) {
        const RefPlaneGPU rp = gCb.refPlanes[pi];
        if (rp.enabled == 0u) continue;
        const float3 planeC = rp.centerAndHalfW.xyz;
        const float3 planeR = rp.rightAndHalfH.xyz;
        const float3 planeU = rp.upAndFrontA.xyz;
        const float3 planeN = cross(planeR, planeU);
        const float denom = dot(rayD, planeN);
        if (abs(denom) > 1e-6f) {
            const float tP = dot(planeC - rayO, planeN) / denom;
            if (tP >= gCb.frame.nearT && tP <= gCb.frame.farT) {
                const float3 hitP = mad(tP, rayD, rayO);
                const float3 rel = hitP - planeC;
                const float uCoord = dot(rel, planeR) / max(rp.centerAndHalfW.w, 1e-4f);
                const float vCoord = dot(rel, planeU) / max(rp.rightAndHalfH.w, 1e-4f);
                if (abs(uCoord) <= 1.0f && abs(vCoord) <= 1.0f) {
                    const float2 uv = float2(0.5f + 0.5f * uCoord, 0.5f - 0.5f * vCoord);
                    const float4 tex = sample_ref_tex(pi, uv);
                    const float pViewD = dot(hitP - float3(gCb.frame.eyeX, gCb.frame.eyeY, gCb.frame.eyeZ), camFwd);
                    const bool inFront = (pViewD <= sceneDepth + 0.05f);
                    const float visA = inFront ? rp.upAndFrontA.w : rp.backAlpha;
                    const float border = (max(abs(uCoord), abs(vCoord)) > 0.985f) ? 1.0f : 0.0f;
                    const float3 outR = lerp(tex.rgb, float3(0.45f, 0.78f, 1.0f), border * 0.6f);
                    col = blend_over(col, outR, max(tex.a * visA, border * (inFront ? 0.55f : 0.25f)));
                }
            }
        }
    }

    // 3. Soft-Dimmed 3D Gizmo Axis Depth Guides (occluded segments dim smoothly instead of vanishing)
    if ((gCb.overlayFlags & 4u) != 0u && gCb.gizmoOriginAndScale.w > 0.1f) {
        const float3 o = gCb.gizmoOriginAndScale.xyz;
        const float len = gCb.gizmoOriginAndScale.w;
        const float pxFoot = max(0.06f, (hasSceneHit ? sceneViewD : 80.0f) * (2.0f * gCb.frame.projScaleY / float(max(h, 1u))));
        const float thick = pxFoot * 1.25f;

        if (hasSceneHit) {
            const float3 axes[3] = {gCb.gizmoAxisX.xyz, gCb.gizmoAxisY.xyz, gCb.gizmoAxisZ.xyz};
            const float3 acols[3] = {
                float3(0.95f, 0.32f, 0.30f),
                float3(0.32f, 0.88f, 0.38f),
                float3(0.34f, 0.62f, 0.98f)
            };
            [unroll]
            for (uint ai = 0u; ai < 3u; ++ai) {
                float tSeg = 0.0f;
                const float d3 = dist_to_segment_3d(sceneHitWorld, o, o + axes[ai] * len, tSeg);
                if (d3 < thick) {
                    const float aa = 1.0f - smoothstep(0.35f * thick, thick, d3);
                    col = blend_over(col, acols[ai], aa * 0.42f);
                }
            }
        }
    }

    // 4. rm_wire: CAD Edge & Isoparametric Surface Wireframe Overlay (overlayFlags & 8u)
    if ((gCb.overlayFlags & 8u) != 0u && hasSceneHit) {
        const float3 n0 = unpack_oct16_normal(diag.w);
        const uint rx = min(px + 1u, w - 1u);
        const uint dy = min(py + 1u, h - 1u);
        const uint4 diagR = gDiagIn.Load4((py * w + rx) * 16u);
        const uint4 diagD = gDiagIn.Load4((dy * w + px) * 16u);
        const uint statusR = (diagR.z >> 28) & 0xfu;
        const uint statusD = (diagD.z >> 28) & 0xfu;

        float crease = 0.0f;
        if (statusR != 0u) {
            const float3 nR = unpack_oct16_normal(diagR.w);
            const float dR = asfloat(diagR.x);
            const float dn = length(n0 - nR);
            const float dz = abs(sceneViewD - dR) / max(sceneViewD, 1.0f);
            crease = max(crease, max(smoothstep(0.20f, 0.58f, dn), smoothstep(0.012f, 0.045f, dz)));
        } else {
            crease = 1.0f;
        }
        if (statusD != 0u) {
            const float3 nD = unpack_oct16_normal(diagD.w);
            const float dD = asfloat(diagD.x);
            const float dn = length(n0 - nD);
            const float dz = abs(sceneViewD - dD) / max(sceneViewD, 1.0f);
            crease = max(crease, max(smoothstep(0.20f, 0.58f, dn), smoothstep(0.012f, 0.045f, dz)));
        } else {
            crease = 1.0f;
        }

        const float pxFoot = max(0.04f, (gCb.frame.orthoMode != 0u ? 1.0f : sceneViewD) *
                                 (2.0f * gCb.frame.projScaleY / float(max(h, 1u))));
        const float wireStep = clamp(exp2(ceil(log2(max(pxFoot * 14.0f, 1.0f)))), 1.0f, 32.0f);
        const float3 fg = abs(frac(sceneHitWorld / wireStep - 0.5f) - 0.5f) * wireStep;
        const float lw = pxFoot * 1.35f;
        const float wx = (1.0f - smoothstep(0.30f * lw, lw, fg.x)) * (1.0f - smoothstep(0.90f, 0.995f, abs(n0.x)));
        const float wy = (1.0f - smoothstep(0.30f * lw, lw, fg.y)) * (1.0f - smoothstep(0.90f, 0.995f, abs(n0.y)));
        const float wz = (1.0f - smoothstep(0.30f * lw, lw, fg.z)) * (1.0f - smoothstep(0.90f, 0.995f, abs(n0.z)));
        const float gridWire = max(wx, max(wy, wz));

        const float3 wireCol = lerp(float3(0.24f, 0.78f, 0.95f), float3(0.86f, 0.96f, 1.0f), crease);
        const float wireA = max(crease * 0.72f, gridWire * 0.42f);
        col = blend_over(col, wireCol, wireA);
    }

    // 5. rm_mir: Active Mirror Symmetry Planes (X/Y/Z) with Z-depth dimming (overlayFlags & 16u)
    if ((gCb.overlayFlags & 16u) != 0u) {
        const float3 mirO = gCb.mirrorOriginAndExtent.xyz;
        const float ext = max(gCb.mirrorOriginAndExtent.w, 8.0f);
        const float4 mAxes[3] = {gCb.mirrorAxisX, gCb.mirrorAxisY, gCb.mirrorAxisZ};
        const float3 mCols[3] = {
            float3(0.95f, 0.34f, 0.32f),
            float3(0.30f, 0.88f, 0.46f),
            float3(0.34f, 0.62f, 0.98f)
        };
        [unroll]
        for (uint mi = 0u; mi < 3u; ++mi) {
            if (mAxes[mi].w < 0.5f) continue;
            const float3 mN = mAxes[mi].xyz;
            const float denom = dot(rayD, mN);
            if (abs(denom) <= 1e-5f) continue;
            const float tM = dot(mirO - rayO, mN) / denom;
            if (tM < gCb.frame.nearT || tM > gCb.frame.farT) continue;
            const float3 hitM = mad(tM, rayD, rayO);
            const float3 mU = mAxes[(mi + 1u) % 3u].xyz;
            const float3 mV = mAxes[(mi + 2u) % 3u].xyz;
            const float uC = dot(hitM - mirO, mU);
            const float vC = dot(hitM - mirO, mV);
            if (abs(uC) <= ext && abs(vC) <= ext) {
                const float mViewD = dot(hitM - float3(gCb.frame.eyeX, gCb.frame.eyeY, gCb.frame.eyeZ), camFwd);
                const bool inFront = (mViewD <= sceneDepth + 0.05f);
                const float pxFoot = max(0.05f, (gCb.frame.orthoMode != 0u ? 1.0f : mViewD) *
                                         (2.0f * gCb.frame.projScaleY / float(max(h, 1u))));
                const float edgeDist = ext - max(abs(uC), abs(vC));
                const float border = 1.0f - smoothstep(pxFoot * 0.5f, pxFoot * 1.8f, edgeDist);
                const float subStep = max(5.0f, ext * 0.25f);
                const float su = abs(frac(uC / subStep - 0.5f) - 0.5f) * subStep;
                const float sv = abs(frac(vC / subStep - 0.5f) - 0.5f) * subStep;
                const float subGrid = 1.0f - smoothstep(pxFoot * 0.4f, pxFoot * 1.4f, min(su, sv));
                const float baseA = inFront ? 0.14f : 0.04f;
                const float edgeA = border * (inFront ? 0.78f : 0.24f);
                const float gridA = subGrid * (inFront ? 0.24f : 0.08f);
                col = blend_over(col, mCols[mi], max(baseA, max(edgeA, gridA)));
            }
        }
    }

    // 6. GPU 3D Brush Hover Ring + Empty-Void Guard Reticle (0 CPU raymarch on hover: reads diag_buf directly!)
    if ((gCb.overlayFlags & 2u) != 0u && gCb.brushRadiusMm > 0.05f) {
        const int bpx = clamp(int(round(gCb.mousePx)), 0, int(w) - 1);
        const int bpy = clamp(int(round(gCb.mousePy)), 0, int(h) - 1);
        const uint4 bDiag = gDiagIn.Load4((uint(bpy) * w + uint(bpx)) * 16u);
        const float bViewD = asfloat(bDiag.x);
        const float bHitT = asfloat(bDiag.y);
        const uint bStatus = (bDiag.z >> 28) & 0xfu;
        const bool brushOnSurface = (bStatus != 0u) && isfinite(bViewD) && (bViewD <= gCb.frame.farT) && isfinite(bHitT);
        const bool isSubPen = (gCb.overlayFlags & 32u) != 0u;
        const bool isPaintPen = (gCb.overlayFlags & 64u) != 0u;
        const bool allowAir = (gCb.overlayFlags & 128u) != 0u;

        float3 bcol = float3(
            float((gCb.brushColorRGBA >> 0) & 0xffu) / 255.0f,
            float((gCb.brushColorRGBA >> 8) & 0xffu) / 255.0f,
            float((gCb.brushColorRGBA >> 16) & 0xffu) / 255.0f);
        if (isSubPen) {
            bcol = float3(0.96f, 0.36f, 0.32f);
        } else if (!isPaintPen) {
            bcol = lerp(bcol, float3(0.28f, 0.90f, 0.65f), 0.35f);
        }

        if (brushOnSurface && hasSceneHit) {
            float3 brO, brD;
            make_ray(float(bpx), float(bpy), brO, brD);
            const float3 brushCenter = mad(bHitT, brD, brO);
            const float3 brushN = unpack_oct16_normal(bDiag.w);

            const float3 delta = sceneHitWorld - brushCenter;
            const float planeDist = abs(dot(delta, brushN));
            const float3 radial = delta - brushN * dot(delta, brushN);
            const float r3 = length(radial);
            const float radMm = gCb.brushRadiusMm;
            const float pxFoot = max(0.04f, bViewD * (2.0f * gCb.frame.projScaleY / float(max(h, 1u))));
            const float lineW = max(pxFoot * 1.45f, radMm * 0.045f);

            if (planeDist <= max(radMm * 0.65f, 1.5f)) {
                const float outerRing = 1.0f - smoothstep(0.35f * lineW, lineW, abs(r3 - radMm));
                const float innerRing = 1.0f - smoothstep(0.35f * lineW, lineW * 0.85f, abs(r3 - 0.5f * radMm));
                const float centerDot = 1.0f - smoothstep(0.5f * lineW, lineW * 1.25f, r3);
                const float ringA = max(outerRing * 0.95f, max(innerRing * 0.45f, centerDot * 0.90f));
                col = blend_over(col, bcol, ringA);
            }
        } else if (!brushOnSurface) {
            // Cursor over void: show clear surface-miss warning reticle unless Allow Air is enabled
            const float2 dd = float2(float(px) - gCb.mousePx, float(py) - gCb.mousePy);
            const float dPx = length(dd);
            if (dPx <= 26.0f) {
                const float rPx = clamp(gCb.brushRadiusMm * 4.2f, 11.0f, 22.0f);
                const float ang = atan2(dd.y, dd.x);
                const float dashMask = (sin(ang * 10.0f) > 0.0f) ? 1.0f : 0.0f;
                const float ring = (1.0f - smoothstep(0.7f, 1.8f, abs(dPx - rPx))) * dashMask;
                const float crossX = (dPx < 5.5f)
                    ? (1.0f - smoothstep(0.6f, 1.5f, min(abs(dd.x - dd.y), abs(dd.x + dd.y))))
                    : 0.0f;
                const float3 warnCol = allowAir ? float3(0.95f, 0.72f, 0.25f) : float3(0.92f, 0.34f, 0.32f);
                const float missA = allowAir ? (ring * 0.78f) : max(ring * 0.72f, crossX * 0.80f);
                col = blend_over(col, warnCol, missA);
            }
        }
    }

    gCompositeOut[uint2(px, py)] = float4(saturate(col), 1.0f);
}
