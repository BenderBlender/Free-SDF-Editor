#include "render_fp32_common.hlsli"
#include "soderlund_cell.hlsli"

ByteAddressBuffer gScene : register(t0);
Texture3D<float> gAtlas : register(t1);
Texture2D<float4> gMatcap : register(t2);
ByteAddressBuffer gSummaries : register(t3);
SamplerState gLinearClamp : register(s0);

RWTexture2D<unorm float4> gFrameOut : register(u0);
#ifdef SDF_FP32_DIAG
RWByteAddressBuffer gDiagOut : register(u1);
#endif
ConstantBuffer<RenderFp32Constants> gFrame : register(b0);

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID) {
    const uint px = dtid.x;
    const uint py = dtid.y;
    if (px >= gFrame.width || py >= gFrame.height) return;

    const float3 camEye = float3(gFrame.eyeX, gFrame.eyeY, gFrame.eyeZ);
    const float3 camRight = float3(gFrame.rightX, gFrame.rightY, gFrame.rightZ);
    const float3 camUp = float3(gFrame.upX, gFrame.upY, gFrame.upZ);
    const float3 camForward = float3(gFrame.forwardX, gFrame.forwardY, gFrame.forwardZ);

    const float nx = 2.0f * (float(px) + 0.5f) / float(gFrame.width) - 1.0f;
    const float ny = 1.0f - 2.0f * (float(py) + 0.5f) / float(gFrame.height);

    float3 rayO = camEye;
    float3 rayD = camForward;
    if (gFrame.orthoMode != 0u) {
        rayO = mad(camRight, nx * gFrame.projScaleX, mad(camUp, ny * gFrame.projScaleY, camEye));
    } else {
        rayD = mad(camRight, nx * gFrame.projScaleX, mad(camUp, ny * gFrame.projScaleY, camForward));
    }

    uint hitStatus = render_fp32_status_miss;
    float hitT = asfloat(0x7f800000u);
    float viewDepth = asfloat(0x7f800000u);
    float3 worldNormal = float3(0.0f, 0.0f, 1.0f);
    uint brickSteps = 0u;
    uint cellSteps = 0u;

    if (gFrame.jobCount > 0u) {
        const float invSpacing = 1.0f / gFrame.spacing;
        const float3 rayO_lat = rayO * invSpacing;
        const float3 rayD_lat = rayD * invSpacing;
        const int3 firstBrick = int3(gFrame.firstBrickX, gFrame.firstBrickY, gFrame.firstBrickZ);
        const uint3 gridExtent = uint3(gFrame.gridExtentX, gFrame.gridExtentY, gFrame.gridExtentZ);
        const float3 domLo = float3(firstBrick * 7);
        const float3 domHi = float3((firstBrick + int3(gridExtent)) * 7);

        float tMin[3] = {-1e30f, -1e30f, -1e30f};
        float tMax[3] = { 1e30f,  1e30f,  1e30f};
        bool outsideSlab = false;
        [unroll]
        for (uint a = 0u; a < 3u; ++a) {
            const float dComp = rayD_lat[a];
            if (dComp == 0.0f) {
                if (rayO_lat[a] < domLo[a] || rayO_lat[a] > domHi[a]) {
                    outsideSlab = true;
                }
            } else {
                const float inv = 1.0f / dComp;
                const float t0 = (domLo[a] - rayO_lat[a]) * inv;
                const float t1 = (domHi[a] - rayO_lat[a]) * inv;
                tMin[a] = min(t0, t1);
                tMax[a] = max(t0, t1);
            }
        }

        if (!outsideSlab) {
            uint entryAxis = 0u;
            float tBoxIn = tMin[0];
            if (tMin[1] > tBoxIn) { tBoxIn = tMin[1]; entryAxis = 1u; }
            if (tMin[2] > tBoxIn) { tBoxIn = tMin[2]; entryAxis = 2u; }
            const float tEnter = max(gFrame.nearT, tBoxIn);
            const float tExit = min(gFrame.farT, min(tMax[0], min(tMax[1], tMax[2])));

            if (tEnter <= tExit) {
                const int3 step = int3(
                    rayD_lat.x > 0.0f ? 1 : (rayD_lat.x < 0.0f ? -1 : 0),
                    rayD_lat.y > 0.0f ? 1 : (rayD_lat.y < 0.0f ? -1 : 0),
                    rayD_lat.z > 0.0f ? 1 : (rayD_lat.z < 0.0f ? -1 : 0));
                const float3 invD = float3(
                    step.x != 0 ? (1.0f / rayD_lat.x) : 0.0f,
                    step.y != 0 ? (1.0f / rayD_lat.y) : 0.0f,
                    step.z != 0 ? (1.0f / rayD_lat.z) : 0.0f);

                const float3 pDom = mad(tEnter, rayD_lat, rayO_lat - domLo);
                int3 brickIdx = clamp(int3(floor(pDom * (1.0f / 7.0f))), int3(0, 0, 0), int3(gridExtent) - 1);

                float3 tMaxBrick;
                [unroll]
                for (uint a = 0u; a < 3u; ++a) {
                    if (step[a] != 0) {
                        const float boundary = float((firstBrick[a] + brickIdx[a] + (step[a] > 0 ? 1 : 0)) * 7);
                        tMaxBrick[a] = (boundary - rayO_lat[a]) * invD[a];
                    } else {
                        tMaxBrick[a] = 1e30f;
                    }
                }

                float tBrickIn = tEnter;
                bool fromVoid = (tEnter > gFrame.nearT);
                bool inAir = fromVoid;
                const bool allowVoidSolid = (gFrame.flags & render_fp32_flag_solid_void) != 0u;
                const uint maxBrickSteps = gridExtent.x + gridExtent.y + gridExtent.z + 4u;

                [loop]
                for (uint bstep = 0u; bstep < maxBrickSteps; ++bstep) {
                    ++brickSteps;
                    uint nextBrickAxis = 0u;
                    float tNextBrick = tMaxBrick.x;
                    if (tMaxBrick.y < tNextBrick) { tNextBrick = tMaxBrick.y; nextBrickAxis = 1u; }
                    if (tMaxBrick.z < tNextBrick) { tNextBrick = tMaxBrick.z; nextBrickAxis = 2u; }
                    const float tBrickOut = min(tExit, max(tBrickIn, tNextBrick));

                    const uint flatBrick = (uint(brickIdx.z) * gridExtent.y + uint(brickIdx.y)) * gridExtent.x + uint(brickIdx.x);
                    const uint job = gScene.Load(gFrame.lookupOffset + flatBrick * 4u);

                    if (job == render_fp32_missing_job) {
                        fromVoid = true;
                        inAir = true;
                    } else {
                        const uint sign = gSummaries.Load(gFrame.summariesOffset + job * 12u + 8u);
                        if (sign == render_fp32_sign_positive) {
                            fromVoid = false;
                            inAir = true;
                        } else if (sign == render_fp32_sign_negative) {
                            if (fromVoid && allowVoidSolid) {
                                hitStatus = render_fp32_status_solid_face;
                                hitT = tBrickIn;
                                worldNormal = box_axis_normal(entryAxis, step[entryAxis]);
                                break;
                            }
                            fromVoid = false;
                        } else {
                            const uint3 atlasBase = gScene.Load3(gFrame.jobsOffset + job * 32u + 16u);
                            const int3 brickLat = (firstBrick + brickIdx) * 7;
                            const float3 brickOriginRel = rayO_lat - float3(brickLat);
                            const float3 pBrick = clamp(mad(tBrickIn, rayD_lat, brickOriginRel), 0.0f, 7.0f);
                            int3 cellIdx = clamp(int3(floor(pBrick)), int3(0, 0, 0), int3(6, 6, 6));

                            float3 tMaxCell;
                            [unroll]
                            for (uint a = 0u; a < 3u; ++a) {
                                if (step[a] > 0)      tMaxCell[a] = (float(cellIdx[a] + 1) - brickOriginRel[a]) * invD[a];
                                else if (step[a] < 0) tMaxCell[a] = (float(cellIdx[a])     - brickOriginRel[a]) * invD[a];
                                else                  tMaxCell[a] = 1e30f;
                            }

                            float tCellIn = tBrickIn;
                            [loop]
                            for (uint cstep = 0u; cstep < 24u; ++cstep) {
                                ++cellSteps;
                                uint nextCellAxis = 0u;
                                float tNextCell = tMaxCell.x;
                                if (tMaxCell.y < tNextCell) { tNextCell = tMaxCell.y; nextCellAxis = 1u; }
                                if (tMaxCell.z < tNextCell) { tNextCell = tMaxCell.z; nextCellAxis = 2u; }
                                const float tCellOut = min(tBrickOut, max(tCellIn, tNextCell));

                                const int3 q = int3(atlasBase) + cellIdx;
                                float c[8];
                                c[0] = gAtlas.Load(int4(q + int3(0, 0, 0), 0));
                                c[1] = gAtlas.Load(int4(q + int3(1, 0, 0), 0));
                                c[2] = gAtlas.Load(int4(q + int3(0, 1, 0), 0));
                                c[3] = gAtlas.Load(int4(q + int3(1, 1, 0), 0));
                                c[4] = gAtlas.Load(int4(q + int3(0, 0, 1), 0));
                                c[5] = gAtlas.Load(int4(q + int3(1, 0, 1), 0));
                                c[6] = gAtlas.Load(int4(q + int3(0, 1, 1), 0));
                                c[7] = gAtlas.Load(int4(q + int3(1, 1, 1), 0));

                                const float cMin = min(min(min(c[0], c[1]), min(c[2], c[3])),
                                                       min(min(c[4], c[5]), min(c[6], c[7])));
                                const float cMax = max(max(max(c[0], c[1]), max(c[2], c[3])),
                                                       max(max(c[4], c[5]), max(c[6], c[7])));

                                if (cMin > 0.0f) {
                                    inAir = true;
                                    fromVoid = false;
                                } else if (cMax < 0.0f) {
                                    if (fromVoid && allowVoidSolid) {
                                        hitStatus = render_fp32_status_solid_face;
                                        hitT = tCellIn;
                                        worldNormal = box_axis_normal(entryAxis, step[entryAxis]);
                                        break;
                                    }
                                    fromVoid = false;
                                } else {
                                    const float3 cellOriginRel = brickOriginRel - float3(cellIdx);
                                    const float3 aLocal = clamp(mad(tCellIn, rayD_lat, cellOriginRel), 0.0f, 1.0f);
                                    const float3 bLocal = clamp(mad(tCellOut, rayD_lat, cellOriginRel), 0.0f, 1.0f);
                                    const CellResult hit = intersect_cell_fp32(c, aLocal, bLocal, fromVoid, inAir, allowVoidSolid, false);
                                    if (hit.hit) {
                                        hitStatus = hit.solidFace ? render_fp32_status_solid_face : render_fp32_status_hit;
                                        hitT = lerp(tCellIn, tCellOut, hit.u);
                                        if (hit.solidFace) {
                                            worldNormal = box_axis_normal(entryAxis, step[entryAxis]);
                                        } else {
                                            Poly3 pNorm;
                                            pNorm.k0 = c[0];
                                            pNorm.k1 = c[1] - c[0];
                                            pNorm.k2 = c[2] - c[0];
                                            pNorm.k3 = c[4] - c[0];
                                            pNorm.k4 = c[3] - c[1] - c[2] + c[0];
                                            pNorm.k5 = c[5] - c[1] - c[4] + c[0];
                                            pNorm.k6 = c[6] - c[2] - c[4] + c[0];
                                            pNorm.k7 = c[7] - c[3] - c[5] - c[6] + c[1] + c[2] + c[4] - c[0];
                                            const float3 g = eval_trilinear_grad(pNorm, hit.localPos);
                                            const float m = max(abs(g.x), max(abs(g.y), abs(g.z)));
                                            worldNormal = m > 1e-12f ? (g / m) : box_axis_normal(entryAxis, step[entryAxis]);
                                        }
                                        break;
                                    }
                                    fromVoid = false;
                                }

                                if (tCellOut >= tBrickOut || step[nextCellAxis] == 0) break;
                                tCellIn = tCellOut;
                                cellIdx[nextCellAxis] += step[nextCellAxis];
                                if (cellIdx[nextCellAxis] < 0 || cellIdx[nextCellAxis] >= 7) break;
                                tMaxCell[nextCellAxis] =
                                    (float(cellIdx[nextCellAxis] + (step[nextCellAxis] > 0 ? 1 : 0)) - brickOriginRel[nextCellAxis]) * invD[nextCellAxis];
                                entryAxis = nextCellAxis;
                            }
                            if (hitStatus != render_fp32_status_miss) break;
                        }
                    }

                    if (tBrickOut >= tExit || step[nextBrickAxis] == 0) break;
                    tBrickIn = tBrickOut;
                    brickIdx[nextBrickAxis] += step[nextBrickAxis];
                    if (brickIdx[nextBrickAxis] < 0 || brickIdx[nextBrickAxis] >= int(gridExtent[nextBrickAxis])) break;
                    const float nextB = float((firstBrick[nextBrickAxis] + brickIdx[nextBrickAxis] + (step[nextBrickAxis] > 0 ? 1 : 0)) * 7);
                    tMaxBrick[nextBrickAxis] = (nextB - rayO_lat[nextBrickAxis]) * invD[nextBrickAxis];
                    entryAxis = nextBrickAxis;
                }
            }
        }
    }

    float4 outColor = float4(24.0f / 255.0f, 29.0f / 255.0f, 33.0f / 255.0f, 1.0f);
    if (hitStatus != render_fp32_status_miss) {
        const float3 hitWorld = mad(hitT, rayD, rayO);
        viewDepth = dot(hitWorld - camEye, camForward);

        const uint dbg = gFrame.flags & render_fp32_debug_mask;
        if (dbg == render_fp32_debug_bricks) {
            outColor = float4(saturate(float(brickSteps) / 24.0f), saturate(float(cellSteps) / 48.0f), 0.25f, 1.0f);
        } else {
            const float3 viewN = float3(
                dot(worldNormal, camRight),
                dot(worldNormal, camUp),
                dot(worldNormal, camForward));
            const float len = length(viewN);
            const float3 nrm = len > 1e-12f ? (viewN / len) : float3(0.0f, 0.0f, 1.0f);
            const float2 uv = float2(0.5f * nrm.x + 0.5f, 0.5f - 0.5f * nrm.y);
            outColor = float4(saturate(gMatcap.SampleLevel(gLinearClamp, uv, 0).rgb), 1.0f);
        }
    }

    gFrameOut[uint2(px, py)] = outColor;

#ifdef SDF_FP32_DIAG
    const uint flatPixel = py * gFrame.width + px;
    const uint packedInfo = (hitStatus << 28) | ((cellSteps & 0x3fffu) << 14) | (brickSteps & 0x3fffu);
    const uint3 normalBytes = uint3(floor(255.0f * saturate(0.5f * normalize(worldNormal) + 0.5f) + 0.5f));
    const uint packedNormal = normalBytes.x | (normalBytes.y << 8) | (normalBytes.z << 16);
    gDiagOut.Store4(flatPixel * render_fp32_diag_bytes,
                    uint4(asuint(viewDepth), asuint(hitT), packedInfo, packedNormal));
#endif
}
