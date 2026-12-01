#include "brick_cache.hlsli"

StructuredBuffer<float4> gDirtyBoxes : register(t0);
StructuredBuffer<float> gBrickEvalBand : register(t1);

globallycoherent RWStructuredBuffer<uint> gHashTable : register(u0);
globallycoherent RWStructuredBuffer<BrickMetaGPU> gBrickMeta : register(u1);
RWStructuredBuffer<uint> gFreeSlotStack : register(u2);
RWStructuredBuffer<uint> gFreeMetaStack : register(u3);
RWStructuredBuffer<LodBakeJobGPU> gBakeJobs : register(u4);
globallycoherent RWByteAddressBuffer gCounters : register(u5);
RWByteAddressBuffer gIndirectArgs : register(u6);

ConstantBuffer<LodInvalidateConstants> gInv : register(b0);

[numthreads(64, 1, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID) {
    if (gInv.dirtyBoxCount == 0u) return;

    const uint metaIdx = (gInv.passMode == 0u) ? dtid.x : (gInv.coarseCount + dtid.x);
    if (gInv.passMode == 0u) {
        if (metaIdx >= gInv.coarseCount) return;
    } else {
        if (metaIdx >= gInv.metaPoolCap) return;
    }

    const BrickMetaGPU m = gBrickMeta[metaIdx];
    const uint s = m.slot_state_sign;
    const uint st = unpack_brick_state(s);
    if (st != lod_state_valid && st != lod_state_locked) return;

    const bool pinned = unpack_brick_pinned(s);
    if (gInv.passMode == 0u && !pinned) return;
    if (gInv.passMode != 0u && pinned) return;

    int3 bcoord;
    uint level;
    unpack_brick_key(uint2(m.key_lo, m.key_hi), bcoord, level);

    const float h = lod_cell_spacing(level);
    const float D = float(lod_brick_cells) * h;
    const float B = lod_band_width(level);
    const float W = max(B, gBrickEvalBand[metaIdx]);
    const float3 bMin0 = float3(bcoord) * D;
    const float3 bMax0 = float3(bcoord + int3(1, 1, 1)) * D;
    const float maxAbs = max(max(abs(bMin0.x), abs(bMax0.x)),
                             max(max(abs(bMin0.y), abs(bMax0.y)),
                                 max(abs(bMin0.z), abs(bMax0.z))));
    // Must exceed lod_select_programs_cs query pad factor (1.0032 + 64*eps*(maxAbs+W) + 1e-4) at all coordinates.
    const float pad = W * 1.0033f + max(1e-3f, 64.0f * 1.1920929e-7f * (maxAbs + W)) + 1e-3f;
    const float3 bMin = bMin0 - float3(pad, pad, pad);
    const float3 bMax = bMax0 + float3(pad, pad, pad);

    bool overlaps = false;
    [loop]
    for (uint di = 0u; di < gInv.dirtyBoxCount; ++di) {
        const float3 dLo = gDirtyBoxes[di * 2u].xyz;
        const float3 dHi = gDirtyBoxes[di * 2u + 1u].xyz;
        if (all(bMax >= dLo) && all(bMin <= dHi)) {
            overlaps = true;
            break;
        }
    }
    if (!overlaps) return;

    const uint atlasSlot = unpack_atlas_slot(s);
    if (pinned || atlasSlot != lod_no_slot || gCounters.Load(lod_ctr_accepted_count) < (gInv.maxSyncJobs >> 1)) {
        uint jobIdx = 0u;
        gCounters.InterlockedAdd(lod_ctr_accepted_count, 1u, jobIdx);
        if (jobIdx < gInv.maxSyncJobs) {
            LodBakeJobGPU job;
            job.brick_x = bcoord.x;
            job.brick_y = bcoord.y;
            job.brick_z = bcoord.z;
            job.level = level;
            job.meta_idx = metaIdx;
            job.atlas_slot = atlasSlot;
            job.prog_offset = 0u;
            job.prog_count = 0u;
            job.eval_band = W;
            job.pad0 = gInv.pad0 & 1u;
            job.pad1 = 0u;
            job.pad2 = 0u;
            gBakeJobs[jobIdx] = job;

            gBrickMeta[metaIdx].slot_state_sign = pack_brick_slot_state(
                atlasSlot, unpack_brick_sign(s), unpack_brick_in_band(s), lod_state_locked, pinned) |
                (s & lod_meta_has_child_hint_bit);
            return;
        }
    }

    // Overflow or slotless unpinned dirty brick: tombstone-evict unpinned bricks cleanly without stalling sync queue.
    if (pinned) {
        gCounters.InterlockedOr(lod_ctr_select_overflow, 32u);
        return;
    }

    const uint2 key = uint2(m.key_lo, m.key_hi);
    const uint tag10 = brick_key_tag10(key);
    uint slot = hash_brick_key(key) & gInv.hashMask;
    [loop]
    for (uint probe = 0u; probe < lod_hash_max_probe; ++probe) {
        const uint entry = gHashTable[slot];
        if (entry == lod_hash_empty) break;
        if (entry != lod_hash_tombstone && (entry >> 22) == tag10 && (entry & 0x3fffffu) == metaIdx) {
            uint prev = 0u;
            InterlockedCompareExchange(gHashTable[slot], entry, lod_hash_tombstone, prev);
            if (prev == entry) {
                gCounters.InterlockedAdd(lod_ctr_tombstone_count, 1u);
                gBrickMeta[metaIdx].slot_state_sign = pack_brick_slot_state(
                    lod_no_slot, 0u, false, lod_state_free, false);
                if (atlasSlot != lod_no_slot) {
                    uint slotPos = 0u;
                    gCounters.InterlockedAdd(lod_ctr_free_slot_top, 1u, slotPos);
                    gFreeSlotStack[slotPos] = atlasSlot;
                }
                uint metaPos = 0u;
                gCounters.InterlockedAdd(lod_ctr_free_meta_top, 1u, metaPos);
                gFreeMetaStack[metaPos] = metaIdx;
            }
            break;
        }
        slot = (slot + 1u) & gInv.hashMask;
    }
}
