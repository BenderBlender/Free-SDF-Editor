#include "brick_cache.hlsli"
#include "soderlund_cell.hlsli"
#include "normals.hlsli"

ByteAddressBuffer gCoarseLookup : register(t0);
StructuredBuffer<uint> gHashTable : register(t1);
StructuredBuffer<BrickMetaGPU> gBrickMeta : register(t2);
Texture3D<float> gAtlas : register(t3);
Texture2D<float4> gMatcap : register(t4);
StructuredBuffer<uint> gBrickBakeFrame : register(t5);
SamplerState gLinearClamp : register(s0);

RWTexture2D<unorm float4> gFrameOut : register(u0);
RWStructuredBuffer<uint> gBrickLRU : register(u1);
RWStructuredBuffer<uint> gReqSeen : register(u2);
RWStructuredBuffer<LodRequestGPU> gReqQueue : register(u3);
RWByteAddressBuffer gCounters : register(u4);
#ifdef SDF_FP32_LOD_DIAG
RWByteAddressBuffer gDiagOut : register(u5);
#endif

ConstantBuffer<LodRenderConstants> gFrame : register(b0);

void enqueue_lod_request(uint2 reqKey, uint reqLevel, uint prio, uint parentMeta) {
    const bool sameKey = WaveActiveAllEqual(reqKey.x) && WaveActiveAllEqual(reqKey.y);
    const bool emit = !sameKey || WaveIsFirstLane();
    if (emit) {
        const uint hKey = hash_brick_key(reqKey);
        const uint seenSlot = hKey & lod_req_seen_mask;
        const uint frameStamp = (gFrame.frameIndex % 1048575u) + 1u;
        const uint tag = (frameStamp << 12) | (brick_key_tag10(reqKey) << 2) | (reqKey.y & 0x3u);
        if (gReqSeen[seenSlot] == tag) return;
        const uint bank = hKey & (lod_req_bank_count - 1u);
        const uint lev = min(reqLevel, lod_level_count - 1u);
        const uint bankLev = bank * lod_level_count + lev;
        if (gCounters.Load(lod_ctr_level_counts_base + bankLev * 4u) >= lod_req_bucket_cap + 1u) return;
        uint prev = 0u;
        InterlockedExchange(gReqSeen[seenSlot], tag, prev);
        if (prev != tag) {
            uint pos = 0u;
            gCounters.InterlockedAdd(lod_ctr_level_counts_base + bankLev * 4u, 1u, pos);
            if (pos < lod_req_bucket_cap) {
                LodRequestGPU req;
                req.key_lo = reqKey.x;
                req.key_hi = reqKey.y;
                req.priority = prio;
                req.parent_meta = parentMeta;
                gReqQueue[bankLev * lod_req_bucket_cap + pos] = req;
            }
        }
    }
}

uint hash_color_u32(int3 b, uint level) {
    uint h = uint(b.x) * 0x9e3779b1u ^ uint(b.y) * 0x85ebca6bu ^ uint(b.z) * 0xc2b2ae3du ^ (level * 0x27d4eb2fu);
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    return h;
}

float3 level_palette(uint level) {
    switch (level) {
    case 0u:  return float3(0.08f, 0.72f, 0.96f); // 0.0125 mm cyan-blue
    case 1u:  return float3(0.10f, 0.86f, 0.62f); // 0.025 mm aqua
    case 2u:  return float3(0.22f, 0.85f, 0.25f); // 0.05 mm green
    case 3u:  return float3(0.75f, 0.90f, 0.16f); // 0.10 mm lime
    case 4u:  return float3(0.98f, 0.78f, 0.14f); // 0.20 mm yellow
    case 5u:  return float3(0.96f, 0.45f, 0.14f); // 0.40 mm orange
    case 6u:  return float3(0.92f, 0.18f, 0.26f); // 0.80 mm red
    default:  return float3(0.78f, 0.20f, 0.85f); // >= 1.60 mm magenta
    }
}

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

    const uint minLevel = lod_unpack_min_level(gFrame.minLodLevel);
    const uint slotShiftX = lod_unpack_slot_shift_x(gFrame.minLodLevel);
    const uint slotShiftY = lod_unpack_slot_shift_y(gFrame.minLodLevel);
    const uint slotMaskX = (1u << slotShiftX) - 1u;
    const uint slotMaskY = (1u << slotShiftY) - 1u;

    const bool allowVoidSolid = (gFrame.flags & lod_flag_solid_void) != 0u;
    const bool freezeStream = (gFrame.flags & lod_flag_freeze_stream) != 0u;
    const uint centerBias = uint(saturate(1.0f - 0.5f * (nx * nx + ny * ny)) * 4095.0f);

    uint hitStatus = 0u; // 0 = miss, 1 = hit, 2 = solidFace
    float hitT = asfloat(0x7f800000u);
    float viewDepth = asfloat(0x7f800000u);
    float3 worldNormal = float3(0.0f, 0.0f, 1.0f);
    int3 hitBrick = int3(0, 0, 0);
    uint hitLevel = gFrame.kTop;
    uint hitMetaIdx = 0xffffffffu;
    uint hitSlot = lod_no_slot;
    bool hitFallback = false;
    int3 lastAirBrick = int3(0, 0, 0);
    uint lastAirLevel = gFrame.kTop;
    uint lastAirSlot = lod_no_slot;
    uint brickSteps = 0u;
    uint cellSteps = 0u;

    const int3 firstCoarse = int3(gFrame.coarseFirstX, gFrame.coarseFirstY, gFrame.coarseFirstZ);
    const uint3 coarseGrid = uint3(gFrame.coarseGridX, gFrame.coarseGridY, gFrame.coarseGridZ);

    if (coarseGrid.x > 0u && coarseGrid.y > 0u && coarseGrid.z > 0u) {
        const float hTop = lod_cell_spacing(gFrame.kTop);
        const float DTop = float(lod_brick_cells) * hTop;
        const float3 domLo = float3(firstCoarse) * DTop;
        const float3 domHi = float3(firstCoarse + int3(coarseGrid)) * DTop;

        const int3 step = int3(
            rayD.x > 0.0f ? 1 : (rayD.x < 0.0f ? -1 : 0),
            rayD.y > 0.0f ? 1 : (rayD.y < 0.0f ? -1 : 0),
            rayD.z > 0.0f ? 1 : (rayD.z < 0.0f ? -1 : 0));
        const float3 invD = float3(
            step.x != 0 ? (1.0f / rayD.x) : 0.0f,
            step.y != 0 ? (1.0f / rayD.y) : 0.0f,
            step.z != 0 ? (1.0f / rayD.z) : 0.0f);

        float tMin[3] = {-1e30f, -1e30f, -1e30f};
        float tMax[3] = { 1e30f,  1e30f,  1e30f};
        bool outsideSlab = false;
        [unroll]
        for (uint a = 0u; a < 3u; ++a) {
            if (step[a] == 0) {
                if (rayO[a] < domLo[a] || rayO[a] > domHi[a]) outsideSlab = true;
            } else {
                const float t0 = (domLo[a] - rayO[a]) * invD[a];
                const float t1 = (domHi[a] - rayO[a]) * invD[a];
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
                const float3 pDom = mad(tEnter, rayD, rayO) - domLo;
                int3 coarseIdx = clamp(int3(floor(pDom / DTop)), int3(0, 0, 0), int3(coarseGrid) - 1);

                float3 tMaxCoarse;
                [unroll]
                for (uint a = 0u; a < 3u; ++a) {
                    if (step[a] != 0) {
                        const float boundary = float(firstCoarse[a] + coarseIdx[a] + (step[a] > 0 ? 1 : 0)) * DTop;
                        tMaxCoarse[a] = max(tEnter, (boundary - rayO[a]) * invD[a]);
                    } else {
                        tMaxCoarse[a] = 1e30f;
                    }
                }

                float tBrickIn = tEnter;
                bool fromVoid = (tEnter > gFrame.nearT);
                bool seenAir = false;
                const uint maxCoarseSteps = coarseGrid.x + coarseGrid.y + coarseGrid.z + 4u;

                [loop]
                for (uint cstepCoarse = 0u; cstepCoarse < maxCoarseSteps; ++cstepCoarse) {
                    uint nextCoarseAxis = 0u;
                    float tNextCoarse = tMaxCoarse.x;
                    if (tMaxCoarse.y < tNextCoarse) { tNextCoarse = tMaxCoarse.y; nextCoarseAxis = 1u; }
                    if (tMaxCoarse.z < tNextCoarse) { tNextCoarse = tMaxCoarse.z; nextCoarseAxis = 2u; }
                    const float tBrickOut = min(tExit, max(tBrickIn, tNextCoarse));

                    const uint flatCoarse = (uint(coarseIdx.z) * coarseGrid.y + uint(coarseIdx.y)) * coarseGrid.x + uint(coarseIdx.x);
                    const uint coarseMetaIdx = gCoarseLookup.Load(flatCoarse * 4u);

                    if (coarseMetaIdx == 0xffffffffu) {
                        ++brickSteps;
                        fromVoid = true;
                        seenAir = false;
                    } else {
                        const BrickMetaGPU coarseMeta = gBrickMeta[coarseMetaIdx];
                        const uint coarseSlotState = coarseMeta.slot_state_sign;
                        if (!unpack_brick_in_band(coarseSlotState)) {
                            ++brickSteps;
                            const uint cSign = unpack_brick_sign(coarseSlotState);
                            if (cSign == lod_sign_positive) {
                                fromVoid = false;
                                seenAir = true;
                                lastAirSlot = lod_no_slot;
                            } else if (cSign == lod_sign_negative) {
                                if (fromVoid && allowVoidSolid) {
                                    hitStatus = 2u;
                                    hitT = tBrickIn;
                                    worldNormal = box_axis_normal(entryAxis, step[entryAxis]);
                                    hitBrick = firstCoarse + coarseIdx;
                                    hitLevel = gFrame.kTop;
                                    hitMetaIdx = coarseMetaIdx;
                                    break;
                                }
                                if (seenAir) {
                                    hitStatus = 1u;
                                    hitT = tBrickIn;
                                    worldNormal = box_axis_normal(entryAxis, step[entryAxis]);
                                    hitBrick = firstCoarse + coarseIdx;
                                    hitLevel = gFrame.kTop;
                                    hitMetaIdx = coarseMetaIdx;
                                    break;
                                }
                                fromVoid = false;
                                seenAir = false;
                            }
                        } else {
                            // Descend inside this coarse brick on [tBrickIn, tBrickOut]
                            const int3 coarseGlobal = firstCoarse + coarseIdx;
                            const float3 coarseOriginWorld = float3(coarseGlobal) * DTop;
                            // ENGINE_DESIGN §7: Choose LOD per coarse brick (closest point to camera), keeping neighbors uniform.
                            const float3 coarseClosest = clamp(camEye, coarseOriginWorld, coarseOriginWorld + float3(DTop, DTop, DTop));
                            const float dCamCoarse = (gFrame.orthoMode != 0u) ? 1.0f : max(dot(coarseClosest - camEye, camForward), 0.01f);
                            const float pxWorldCoarse = (2.0f * dCamCoarse * gFrame.projScaleX) / float(gFrame.width);
                            const uint desiredRatioCoarse = max(uint(floor((pxWorldCoarse * gFrame.lodScale) / lod_base_spacing_mm)), 1u);
                            const uint kTarget = clamp(firstbithigh(desiredRatioCoarse), minLevel, gFrame.kTop);
                            float tSub = tBrickIn;

                            [loop]
                            for (uint subIter = 0u; subIter < 1024u; ++subIter) {
                                if (tSub >= tBrickOut) break;
                                ++brickSteps;

                                const float epsStep = min(1e-5f * DTop + 1e-6f, 0.5f * (tBrickOut - tSub));
                                const float tSample = tSub + epsStep;
                                const float3 pSample = mad(tSample, rayD, rayO);

                                uint useLevel = gFrame.kTop;
                                int3 useBrick = coarseGlobal;
                                uint useMetaIdx = coarseMetaIdx;
                                BrickMetaGPU useMeta = coarseMeta;

                                int3 lastMissBrick = coarseGlobal;
                                uint lastMissLevel = gFrame.kTop;
                                bool haveMiss = false;

                                // Top-down descent: stop immediately at first missing child OR first non-surface brick.
                                [loop]
                                for (int lev = int(gFrame.kTop) - 1; lev >= int(kTarget); --lev) {
                                    const uint ulev = uint(lev);
                                    const uint diff = gFrame.kTop - ulev;
                                    const float invD_lev = 1.0f / (float(lod_brick_cells) * lod_cell_spacing(ulev));
                                    const int maxLocalIdx = int((1u << diff) - 1u);
                                    const int3 relLocal = clamp(
                                        int3(floor((pSample - coarseOriginWorld) * invD_lev)),
                                        int3(0, 0, 0),
                                        int3(maxLocalIdx, maxLocalIdx, maxLocalIdx));
                                    const int3 candBrick = (coarseGlobal << int(diff)) + relLocal;

                                    BrickMetaGPU candMeta;
                                    const uint candMetaIdx = lod_hash_lookup_srv(
                                        gHashTable, gBrickMeta, gFrame.hashMask,
                                        pack_brick_key(candBrick, ulev), candMeta);
                                    if (candMetaIdx == 0xffffffffu) {
                                        lastMissBrick = candBrick;
                                        lastMissLevel = ulev;
                                        haveMiss = true;
                                        break;
                                    }
                                    if (gBrickLRU[candMetaIdx] != gFrame.frameIndex) {
                                        gBrickLRU[candMetaIdx] = gFrame.frameIndex;
                                    }
                                    useLevel = ulev;
                                    useBrick = candBrick;
                                    useMetaIdx = candMetaIdx;
                                    useMeta = candMeta;
                                    if (!unpack_brick_in_band(candMeta.slot_state_sign) &&
                                        (candMeta.slot_state_sign & lod_meta_has_child_hint_bit) == 0u) {
                                        break;
                                    }
                                }

                                const uint uSlotState = useMeta.slot_state_sign;
                                const bool uInBand = unpack_brick_in_band(uSlotState);
                                const uint uSign = unpack_brick_sign(uSlotState);
                                const uint uSlot = unpack_atlas_slot(uSlotState);

                                if (!freezeStream && haveMiss && (uInBand || ((uSlotState & lod_meta_has_child_hint_bit) != 0u))) {
                                    const float DMiss = float(lod_brick_cells) * lod_cell_spacing(lastMissLevel);
                                    const float3 missCenter = (float3(lastMissBrick) + float3(0.5f, 0.5f, 0.5f)) * DMiss;
                                    const float3 toMiss = missCenter - camEye;
                                    const float brickDist = max(0.0f, length(toMiss));
                                    const uint depthScore = 0xfffu - min(uint(brickDist * 4.0f), 0xfffu);
                                    const float dFwd = max(0.01f, dot(toMiss, camForward));
                                    const float invScaleX = 1.0f / max(1e-4f, gFrame.projScaleX);
                                    const float invScaleY = 1.0f / max(1e-4f, gFrame.projScaleY);
                                    const float bnx = (gFrame.orthoMode != 0u) ? (dot(toMiss, camRight) * invScaleX) : (dot(toMiss, camRight) * invScaleX / dFwd);
                                    const float bny = (gFrame.orthoMode != 0u) ? (dot(toMiss, camUp) * invScaleY) : (dot(toMiss, camUp) * invScaleY / dFwd);
                                    const uint bCenterBias = uint(saturate(1.0f - 0.5f * (bnx * bnx + bny * bny)) * 4095.0f);
                                    const uint prio = ((lastMissLevel & 0xfu) << 28) | (depthScore << 16) | (bCenterBias << 4);
                                    enqueue_lod_request(pack_brick_key(lastMissBrick, lastMissLevel), lastMissLevel, prio, useMetaIdx);
                                }

                                const float hUse = lod_cell_spacing(useLevel);
                                const float DUse = float(lod_brick_cells) * hUse;
                                const float3 useOriginWorld = float3(useBrick) * DUse;

                                float DExit = DUse;
                                float3 exitOriginWorld = useOriginWorld;
                                if (haveMiss && !uInBand && ((uSlotState & lod_meta_has_child_hint_bit) != 0u)) {
                                    DExit = float(lod_brick_cells) * lod_cell_spacing(lastMissLevel);
                                    exitOriginWorld = float3(lastMissBrick) * DExit;
                                }

                                uint subExitAxis = nextCoarseAxis;
                                float tFaceExit = tBrickOut;
                                [unroll]
                                for (uint a = 0u; a < 3u; ++a) {
                                    if (step[a] != 0) {
                                        const float bCoord = exitOriginWorld[a] + (step[a] > 0 ? DExit : 0.0f);
                                        const float tCand = (bCoord - rayO[a]) * invD[a];
                                        if (tCand < tFaceExit) {
                                            tFaceExit = tCand;
                                            subExitAxis = a;
                                        }
                                    }
                                }
                                const float tSubOut = clamp(min(tBrickOut, tFaceExit), tSub, tBrickOut);

                                if (uSign == lod_sign_positive) {
                                    fromVoid = false;
                                    seenAir = true;
                                    lastAirSlot = lod_no_slot;
                                } else if (uSign == lod_sign_negative) {
                                    if (fromVoid && allowVoidSolid) {
                                        hitStatus = 2u;
                                        hitT = tSub;
                                        worldNormal = box_axis_normal(entryAxis, step[entryAxis]);
                                        hitBrick = useBrick;
                                        hitLevel = useLevel;
                                        hitMetaIdx = useMetaIdx;
                                        hitFallback = (useLevel > kTarget);
                                        break;
                                    }
                                    if (seenAir) {
                                        hitStatus = 1u;
                                        hitT = tSub;
                                        worldNormal = box_axis_normal(entryAxis, step[entryAxis]);
                                        hitBrick = useBrick;
                                        hitLevel = useLevel;
                                        hitMetaIdx = useMetaIdx;
                                        hitFallback = (useLevel > kTarget);
                                        break;
                                    }
                                    fromVoid = false;
                                    seenAir = false;
                                } else if (uSlot != lod_no_slot) {
                                    const uint3 atlasBase = unpack_atlas_base(uSlot, slotShiftX, slotMaskX, slotShiftY, slotMaskY);
                                    const float invH = 1.0f / hUse;
                                    const float3 pSubStart = clamp((pSample - useOriginWorld) * invH, 0.0f, 7.0f);
                                    int3 cellIdx = clamp(int3(floor(pSubStart)), int3(0, 0, 0), int3(6, 6, 6));

                                    float3 tMaxCell;
                                    [unroll]
                                    for (uint a = 0u; a < 3u; ++a) {
                                        if (step[a] != 0) {
                                            const float cCoord = mad(float(cellIdx[a] + (step[a] > 0 ? 1 : 0)), hUse, useOriginWorld[a]);
                                            tMaxCell[a] = max(tSub, (cCoord - rayO[a]) * invD[a]);
                                        } else {
                                            tMaxCell[a] = 1e30f;
                                        }
                                    }

                                    float tCellIn = tSub;
                                    [loop]
                                    for (uint cstep = 0u; cstep < 32u; ++cstep) {
                                        ++cellSteps;
                                        uint nextCellAxis = 0u;
                                        float tNextCell = tMaxCell.x;
                                        if (tMaxCell.y < tNextCell) { tNextCell = tMaxCell.y; nextCellAxis = 1u; }
                                        if (tMaxCell.z < tNextCell) { tNextCell = tMaxCell.z; nextCellAxis = 2u; }
                                        const float tCellOut = min(tSubOut, max(tCellIn, tNextCell));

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
                                            seenAir = true;
                                            fromVoid = false;
                                        } else if (cMax < 0.0f) {
                                            if (fromVoid && allowVoidSolid) {
                                                hitStatus = 2u;
                                                hitT = tCellIn;
                                                worldNormal = box_axis_normal(entryAxis, step[entryAxis]);
                                                hitBrick = useBrick;
                                                hitLevel = useLevel;
                                                hitMetaIdx = useMetaIdx;
                                                hitSlot = uSlot;
                                                hitFallback = (useLevel > kTarget);
                                                break;
                                            }
                                            if (seenAir) {
                                                hitStatus = 1u;
                                                hitT = tCellIn;
                                                worldNormal = box_axis_normal(entryAxis, step[entryAxis]);
                                                hitBrick = useBrick;
                                                hitLevel = useLevel;
                                                hitMetaIdx = useMetaIdx;
                                                hitSlot = uSlot;
                                                hitFallback = (useLevel > kTarget);
                                                break;
                                            }
                                            fromVoid = false;
                                            seenAir = false;
                                        } else {
                                            const float3 cellBase = useOriginWorld + float3(cellIdx) * hUse;
                                            const float3 aLocal = clamp((mad(tCellIn, rayD, rayO) - cellBase) * invH, 0.0f, 1.0f);
                                            const float3 bLocal = clamp((mad(tCellOut, rayD, rayO) - cellBase) * invH, 0.0f, 1.0f);
                                            const CellResult hit = intersect_cell_fp32_lod(
                                                c, aLocal, bLocal, fromVoid, seenAir, allowVoidSolid);
                                            if (hit.hit) {
                                                hitStatus = hit.solidFace ? 2u : 1u;
                                                hitT = lerp(tCellIn, tCellOut, hit.u);
                                                hitBrick = useBrick;
                                                hitLevel = useLevel;
                                                hitMetaIdx = useMetaIdx;
                                                hitSlot = uSlot;
                                                hitFallback = (useLevel > kTarget);
                                                worldNormal = box_axis_normal(entryAxis, step[entryAxis]);
                                                break;
                                            }
                                            fromVoid = false;
                                        }

                                        if (tCellOut >= tSubOut || step[nextCellAxis] == 0) break;
                                        tCellIn = tCellOut;
                                        cellIdx[nextCellAxis] += step[nextCellAxis];
                                        if (cellIdx[nextCellAxis] < 0 || cellIdx[nextCellAxis] >= 7) break;
                                        const float nextC = mad(float(cellIdx[nextCellAxis] + (step[nextCellAxis] > 0 ? 1 : 0)),
                                                                hUse, useOriginWorld[nextCellAxis]);
                                        tMaxCell[nextCellAxis] = max(tCellIn, (nextC - rayO[nextCellAxis]) * invD[nextCellAxis]);
                                        entryAxis = nextCellAxis;
                                    }
                                    if (hitStatus != 0u) break;
                                }

                                if (hitStatus == 0u && uSlot != lod_no_slot && uSign == lod_sign_may_contain) {
                                    lastAirBrick = useBrick;
                                    lastAirLevel = useLevel;
                                    lastAirSlot = uSlot;
                                }
                                const float minAdvance = max(1e-4f * hUse, 4.0f * abs(tSub) * 1.1920929e-7f);
                                if (tSubOut <= tSub + 0.5f * minAdvance) {
                                    tSub = min(tBrickOut, tSub + minAdvance);
                                } else {
                                    tSub = tSubOut;
                                }
                                entryAxis = subExitAxis;
                            }
                            if (hitStatus != 0u) break;
                        }
                    }

                    if (tBrickOut >= tExit || step[nextCoarseAxis] == 0) break;
                    tBrickIn = tBrickOut;
                    coarseIdx[nextCoarseAxis] += step[nextCoarseAxis];
                    if (coarseIdx[nextCoarseAxis] < 0 || coarseIdx[nextCoarseAxis] >= int(coarseGrid[nextCoarseAxis])) break;
                    const float nextB = float(firstCoarse[nextCoarseAxis] + coarseIdx[nextCoarseAxis] + (step[nextCoarseAxis] > 0 ? 1 : 0)) * DTop;
                    tMaxCoarse[nextCoarseAxis] = max(tBrickIn, (nextB - rayO[nextCoarseAxis]) * invD[nextCoarseAxis]);
                    entryAxis = nextCoarseAxis;
                }
            }
        }
    }

    float4 outColor = float4(24.0f / 255.0f, 29.0f / 255.0f, 33.0f / 255.0f, 1.0f);
    if (hitStatus != 0u) {
        const float3 hitWorld = mad(hitT, rayD, rayO);
        viewDepth = dot(hitWorld - camEye, camForward);

        if (hitStatus == 1u) {
            uint aw = 1u, ah = 1u, ad = 1u;
            gAtlas.GetDimensions(aw, ah, ad);
            const float3 invAtlasDim = 1.0f / float3(max(aw, 1u), max(ah, 1u), max(ad, 1u));
            worldNormal = eval_continuous_normal(
                gAtlas, gLinearClamp, gCoarseLookup, gHashTable, gBrickMeta,
                invAtlasDim, slotShiftX, slotMaskX, slotShiftY, slotMaskY,
                gFrame.hashMask, gFrame.kTop, firstCoarse, coarseGrid,
                hitBrick, hitLevel, hitSlot, lastAirBrick, lastAirLevel, lastAirSlot,
                hitWorld, worldNormal);
        }

        const uint dbg = gFrame.flags & lod_debug_mask;
        if (dbg == lod_debug_shaded) {
            outColor = float4(saturate(0.5f * worldNormal + 0.5f), 1.0f);
        } else {
            const float3 viewN = float3(
                dot(worldNormal, camRight),
                dot(worldNormal, camUp),
                dot(worldNormal, camForward));
            const float len = length(viewN);
            const float3 nrm = (len > 1e-12f) ? (viewN / len) : float3(0.0f, 0.0f, 1.0f);
            const float2 uv = float2(0.5f * nrm.x + 0.5f, 0.5f - 0.5f * nrm.y);
            const float3 clay = saturate(gMatcap.SampleLevel(gLinearClamp, uv, 0).rgb);

            if (dbg == lod_debug_bricks) {
                const uint h = hash_color_u32(hitBrick, hitLevel);
                const float3 bcol = float3(
                    float((h) & 255u) / 255.0f,
                    float((h >> 8) & 255u) / 255.0f,
                    float((h >> 16) & 255u) / 255.0f);
                outColor = float4(lerp(clay, bcol, 0.65f), 1.0f);
            } else if (dbg == lod_debug_levels) {
                float3 lcol = level_palette(hitLevel);
                if (hitFallback && (((px + py) & 4u) != 0u)) {
                    lcol *= 0.45f;
                }
                outColor = float4(lerp(clay, lcol, 0.72f), 1.0f);
            } else if (dbg == lod_debug_steps) {
                outColor = float4(saturate(float(brickSteps) / 24.0f),
                                  saturate(float(cellSteps) / 48.0f),
                                  0.25f, 1.0f);
            } else if (dbg == lod_debug_normals) {
                const float wnLen = length(worldNormal);
                const float3 wn = (wnLen > 1e-12f) ? (worldNormal / wnLen) : float3(0.0f, 0.0f, 1.0f);
                outColor = float4(saturate(0.5f * wn + 0.5f), 1.0f);
            } else if (dbg == lod_debug_frame_bricks) {
                const uint h = hash_color_u32(hitBrick, hitLevel);
                const float3 bcol = float3(
                    float((h) & 255u) / 255.0f,
                    float((h >> 8) & 255u) / 255.0f,
                    float((h >> 16) & 255u) / 255.0f);
                const float DHit = float(lod_brick_cells) * lod_cell_spacing(hitLevel);
                const float3 fracInBrick = frac(hitWorld / DHit);
                const float edgeDist = min(min(fracInBrick.x, 1.0f - fracInBrick.x),
                                           min(min(fracInBrick.y, 1.0f - fracInBrick.y),
                                               min(fracInBrick.z, 1.0f - fracInBrick.z)));
                const uint lastBake = gCounters.Load(lod_ctr_last_bake_frame);
                const uint bFrame = (hitMetaIdx != 0xffffffffu) ? gBrickBakeFrame[hitMetaIdx] : 0u;
                const bool freshlyBaked = (bFrame != 0u) && (bFrame == gFrame.frameIndex || bFrame == lastBake);
                float3 fcol = lerp(clay * 0.45f, bcol, 0.45f);
                if (freshlyBaked) {
                    fcol = lerp(clay, float3(1.0f, 0.42f, 0.12f), 0.72f);
                }
                if (edgeDist < 0.045f) {
                    fcol *= 0.45f;
                }
                outColor = float4(fcol, 1.0f);
            } else {
                outColor = float4(clay, 1.0f);
            }
        }
    }

    gFrameOut[uint2(px, py)] = outColor;

#ifdef SDF_FP32_LOD_DIAG
    const uint flatPixel = py * gFrame.width + px;
    const uint packedInfo = ((hitStatus & 0xfu) << 28) |
                            ((hitLevel & 0xfu) << 24) |
                            (hitFallback ? (1u << 23) : 0u) |
                            ((min(cellSteps, 2047u)) << 12) |
                            min(brickSteps, 4095u);
    const uint packedNormal = pack_oct16_normal(worldNormal);
    gDiagOut.Store4(flatPixel * 16u,
                    uint4(asuint(viewDepth), asuint(hitT), packedInfo, packedNormal));
#endif
}
