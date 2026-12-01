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

groupshared uint sJobCount;
groupshared int sFreeSlotTop;

void tombstone_evict_meta(uint metaIdx) {
    const BrickMetaGPU m = gBrickMeta[metaIdx];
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
                uint metaPos = 0u;
                gCounters.InterlockedAdd(lod_ctr_free_meta_top, 1u, metaPos);
                gFreeMetaStack[metaPos] = metaIdx;
            }
            break;
        }
        slot = (slot + 1u) & gInv.hashMask;
    }
}

[numthreads(256, 1, 1)]
void CSMain(uint gi : SV_GroupIndex) {
    if (gi == 0u) {
        const uint rawCount = gCounters.Load(lod_ctr_accepted_count);
        sJobCount = min(rawCount, gInv.maxSyncJobs);
        sFreeSlotTop = int(gCounters.Load(lod_ctr_free_slot_top));
    }
    GroupMemoryBarrierWithGroupSync();

    const uint jobCount = sJobCount;
    for (uint i = gi; i < jobCount; i += 256u) {
        const LodBakeJobGPU job = gBakeJobs[i];
        if (job.meta_idx == 0xffffffffu || job.atlas_slot != lod_no_slot) continue;

        const BrickMetaGPU m = gBrickMeta[job.meta_idx];
        const bool pinned = unpack_brick_pinned(m.slot_state_sign);
        const int minKeep = pinned ? 0 : int(gInv.slotReserve);

        bool gotSlot = false;
        int slotIdx = 0;
        int prev = sFreeSlotTop;
        [loop]
        while (prev > minKeep) {
            int orig = 0;
            InterlockedCompareExchange(sFreeSlotTop, prev, prev - 1, orig);
            if (orig == prev) {
                slotIdx = prev - 1;
                gotSlot = true;
                break;
            }
            prev = orig;
        }

        if (gotSlot) {
            gBakeJobs[i].atlas_slot = gFreeSlotStack[uint(slotIdx)];
        } else if (!pinned) {
            tombstone_evict_meta(job.meta_idx);
            gBakeJobs[i].meta_idx = 0xffffffffu;
        } else {
            // Never leave pinned bricks orphaned in lod_state_locked; restore prior valid state and signal overflow for safe full fallback.
            gBrickMeta[job.meta_idx].slot_state_sign = pack_brick_slot_state(
                lod_no_slot, unpack_brick_sign(m.slot_state_sign), unpack_brick_in_band(m.slot_state_sign),
                lod_state_valid, true) | (m.slot_state_sign & lod_meta_has_child_hint_bit);
            gCounters.InterlockedOr(lod_ctr_select_overflow, 16u);
            gBakeJobs[i].meta_idx = 0xffffffffu;
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if (gi == 0u) {
        gCounters.Store(lod_ctr_free_slot_top, uint(max(0, sFreeSlotTop)));
        gCounters.Store(lod_ctr_accepted_count, jobCount);
        gIndirectArgs.Store(0u, jobCount);
        gIndirectArgs.Store(4u, 1u);
        gIndirectArgs.Store(8u, 1u);
        gIndirectArgs.Store(12u, 0u);
    }
}
