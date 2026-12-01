#ifndef SDF_LOD_NORMALS_HLSLI
#define SDF_LOD_NORMALS_HLSLI

#include "brick_cache.hlsli"

// Bleed-free trilinear lookup inside a brick slot's valid [0..7]^3 local voxel cube.
// Clamping to [0, 7] + 0.5 ensures linear sampling never crosses into adjacent 8^3 slots.
inline float sample_brick_sdf_bleedfree(
    Texture3D<float> atlas,
    SamplerState linearClamp,
    uint slot,
    float3 qLocal,
    float3 invAtlasDim,
    uint shiftX,
    uint maskX,
    uint shiftY,
    uint maskY)
{
    const uint3 base = unpack_atlas_base(slot, shiftX, maskX, shiftY, maskY);
    const float3 tc = float3(base) + clamp(qLocal, 0.0f, 7.0f) + 0.5f;
    return atlas.SampleLevel(linearClamp, tc * invAtlasDim, 0);
}

// Same-level face-neighbor slot lookup without touching LRU/request buffers.
// Returns lod_no_slot if missing, invalid, or non-surface (positive/negative).
inline uint lookup_same_level_brick_slot(
    ByteAddressBuffer coarseLookup,
    StructuredBuffer<uint> hashTable,
    StructuredBuffer<BrickMetaGPU> brickMeta,
    uint hashMask,
    uint kTop,
    int3 firstCoarse,
    uint3 coarseGrid,
    int3 nbBrick,
    uint level)
{
    if (level == kTop) {
        const int3 rel = nbBrick - firstCoarse;
        if (any(rel < int3(0, 0, 0)) || any(rel >= int3(coarseGrid))) return lod_no_slot;
        const uint flat = (uint(rel.z) * coarseGrid.y + uint(rel.y)) * coarseGrid.x + uint(rel.x);
        const uint metaIdx = coarseLookup.Load(flat * 4u);
        if (metaIdx == 0xffffffffu) return lod_no_slot;
        const BrickMetaGPU m = brickMeta[metaIdx];
        const uint s = m.slot_state_sign;
        const uint sl = unpack_atlas_slot(s);
        if (unpack_brick_state(s) != lod_state_valid || unpack_brick_sign(s) != lod_sign_may_contain ||
            sl == lod_no_slot) {
            return lod_no_slot;
        }
        return sl;
    }
    BrickMetaGPU m;
    const uint metaIdx = lod_hash_lookup_srv(hashTable, brickMeta, hashMask, pack_brick_key(nbBrick, level), m);
    if (metaIdx == 0xffffffffu) return lod_no_slot;
    const uint s = m.slot_state_sign;
    const uint sl = unpack_atlas_slot(s);
    if (unpack_brick_sign(s) != lod_sign_may_contain || sl == lod_no_slot) return lod_no_slot;
    return sl;
}

// Finds nearest coarser resident may_contain ancestor for seam hits ending in slotless negative bricks.
inline bool find_parent_resident_brick(
    ByteAddressBuffer coarseLookup,
    StructuredBuffer<uint> hashTable,
    StructuredBuffer<BrickMetaGPU> brickMeta,
    uint hashMask,
    uint kTop,
    int3 firstCoarse,
    uint3 coarseGrid,
    int3 startBrick,
    uint startLevel,
    out int3 outBrick,
    out uint outLevel,
    out uint outSlot)
{
    outBrick = startBrick;
    outLevel = startLevel;
    outSlot = lod_no_slot;
    [loop]
    for (uint lev = startLevel + 1u; lev <= kTop; ++lev) {
        const uint diff = lev - startLevel;
        const int3 bCoord = startBrick >> int(diff);
        const uint sl = lookup_same_level_brick_slot(
            coarseLookup, hashTable, brickMeta, hashMask, kTop, firstCoarse, coarseGrid, bCoord, lev);
        if (sl != lod_no_slot) {
            outBrick = bCoord;
            outLevel = lev;
            outSlot = sl;
            return true;
        }
    }
    return false;
}

// Continuous 6-tap trilinear gradient normal at hitWorld (delta = +/-0.5*h_k).
// Keeps all samples inside the unclipped B_k = h_k band, bridges same-level 7^3 brick seams,
// and falls back cleanly to clamped intra-brick differences across k <-> k+1 boundaries.
inline float3 eval_continuous_normal(
    Texture3D<float> atlas,
    SamplerState linearClamp,
    ByteAddressBuffer coarseLookup,
    StructuredBuffer<uint> hashTable,
    StructuredBuffer<BrickMetaGPU> brickMeta,
    float3 invAtlasDim,
    uint shiftX,
    uint maskX,
    uint shiftY,
    uint maskY,
    uint hashMask,
    uint kTop,
    int3 firstCoarse,
    uint3 coarseGrid,
    int3 hitBrick,
    uint hitLevel,
    uint hitSlot,
    int3 lastAirBrick,
    uint lastAirLevel,
    uint lastAirSlot,
    float3 hitWorld,
    float3 fallbackNormal)
{
    int3 bCoord = hitBrick;
    uint bLevel = hitLevel;
    uint bSlot = hitSlot;
    if (bSlot == lod_no_slot) {
        if (!find_parent_resident_brick(
                coarseLookup, hashTable, brickMeta, hashMask, kTop, firstCoarse, coarseGrid,
                hitBrick, hitLevel, bCoord, bLevel, bSlot)) {
            if (lastAirSlot != lod_no_slot) {
                bCoord = lastAirBrick;
                bLevel = lastAirLevel;
                bSlot = lastAirSlot;
            } else {
                const int3 airStep = int3(round(fallbackNormal));
                const int3 nbCoord = hitBrick + airStep;
                const uint nbSlot = lookup_same_level_brick_slot(
                    coarseLookup, hashTable, brickMeta, hashMask, kTop, firstCoarse, coarseGrid,
                    nbCoord, hitLevel);
                if (nbSlot != lod_no_slot) {
                    bCoord = nbCoord;
                    bLevel = hitLevel;
                    bSlot = nbSlot;
                } else if (!find_parent_resident_brick(
                        coarseLookup, hashTable, brickMeta, hashMask, kTop, firstCoarse, coarseGrid,
                        nbCoord, hitLevel, bCoord, bLevel, bSlot)) {
                    return fallbackNormal;
                }
            }
        }
    }

    const float h = lod_cell_spacing(bLevel);
    const float D = float(lod_brick_cells) * h;
    const float3 pCell = clamp((hitWorld - float3(bCoord) * D) / h, 0.0f, 7.0f);
    const float delta = 0.5f;

    float3 grad = float3(0.0f, 0.0f, 0.0f);
    [unroll]
    for (uint a = 0u; a < 3u; ++a) {
        int3 axisOffset = int3(0, 0, 0);
        axisOffset[a] = 1;

        float uMinus = pCell[a] - delta;
        uint slotMinus = bSlot;
        float3 qMinus = pCell;
        if (uMinus < 0.0f) {
            const uint nbSlot = lookup_same_level_brick_slot(
                coarseLookup, hashTable, brickMeta, hashMask, kTop, firstCoarse, coarseGrid,
                bCoord - axisOffset, bLevel);
            if (nbSlot != lod_no_slot) {
                slotMinus = nbSlot;
                qMinus[a] = 7.0f + uMinus;
            } else {
                uMinus = 0.0f;
                qMinus[a] = 0.0f;
            }
        } else {
            qMinus[a] = uMinus;
        }
        const float fMinus = sample_brick_sdf_bleedfree(
            atlas, linearClamp, slotMinus, qMinus, invAtlasDim, shiftX, maskX, shiftY, maskY);

        float uPlus = pCell[a] + delta;
        uint slotPlus = bSlot;
        float3 qPlus = pCell;
        if (uPlus > 7.0f) {
            const uint nbSlot = lookup_same_level_brick_slot(
                coarseLookup, hashTable, brickMeta, hashMask, kTop, firstCoarse, coarseGrid,
                bCoord + axisOffset, bLevel);
            if (nbSlot != lod_no_slot) {
                slotPlus = nbSlot;
                qPlus[a] = uPlus - 7.0f;
            } else {
                uPlus = 7.0f;
                qPlus[a] = 7.0f;
            }
        } else {
            qPlus[a] = uPlus;
        }
        const float fPlus = sample_brick_sdf_bleedfree(
            atlas, linearClamp, slotPlus, qPlus, invAtlasDim, shiftX, maskX, shiftY, maskY);

        grad[a] = (fPlus - fMinus) / max(uPlus - uMinus, 1e-4f);
    }

    const float gLen = length(grad);
    return (gLen > 1e-12f) ? (grad / gLen) : fallbackNormal;
}

// Packs unit normal into octahedral 16:16 UNORM (< 0.005 deg quantization error).
inline uint pack_oct16_normal(float3 n) {
    const float len = length(n);
    n = (len > 1e-12f) ? (n / len) : float3(0.0f, 0.0f, 1.0f);
    n /= (abs(n.x) + abs(n.y) + abs(n.z));
    float2 oct = n.xy;
    if (n.z < 0.0f) {
        oct = (1.0f - abs(n.yx)) * float2(n.x >= 0.0f ? 1.0f : -1.0f, n.y >= 0.0f ? 1.0f : -1.0f);
    }
    const uint2 q = uint2(round(saturate(0.5f * oct + 0.5f) * 65535.0f));
    return (q.x & 0xffffu) | ((q.y & 0xffffu) << 16);
}

inline float3 unpack_oct16_normal(uint packed) {
    const float2 oct = float2(float(packed & 0xffffu), float((packed >> 16) & 0xffffu)) * (2.0f / 65535.0f) - 1.0f;
    float3 n = float3(oct.x, oct.y, 1.0f - abs(oct.x) - abs(oct.y));
    if (n.z < 0.0f) {
        const float t = max(-n.z, 0.0f);
        n.x += (n.x >= 0.0f) ? -t : t;
        n.y += (n.y >= 0.0f) ? -t : t;
    }
    const float len = length(n);
    return (len > 1e-12f) ? (n / len) : float3(0.0f, 0.0f, 1.0f);
}

#endif // SDF_LOD_NORMALS_HLSLI
