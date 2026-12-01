#include "brick_cache.hlsli"

globallycoherent RWStructuredBuffer<uint> gHashTable : register(u0);
globallycoherent RWStructuredBuffer<BrickMetaGPU> gBrickMeta : register(u1);
RWStructuredBuffer<uint> gBrickLRU : register(u2);
RWStructuredBuffer<uint> gFreeSlotStack : register(u3);
RWStructuredBuffer<uint> gFreeMetaStack : register(u4);
globallycoherent RWByteAddressBuffer gCounters : register(u5);

cbuffer EvictConstants : register(b0) {
    uint gFrameIndex;
    uint gHashMask;
    uint gMetaPoolCap;
    uint gTargetFreeSlots;
};

groupshared uint sStopEvict;
groupshared int sSlotBudget;
groupshared int sMetaBudget;
groupshared uint sWantSlot[256];
groupshared uint sWantMeta[256];
groupshared uint sGrant[256];
groupshared uint sClearedSlot[256];
groupshared uint sClearedMeta[256];
groupshared uint sSlotPos[256];
groupshared uint sMetaPos[256];
groupshared uint sBaseSlotTop;
groupshared uint sBaseMetaTop;

[numthreads(256, 1, 1)]
void CSMain(uint gi : SV_GroupIndex) {
    if (gi == 0u) {
        const uint fs = gCounters.Load(lod_ctr_free_slot_top);
        const uint fm = gCounters.Load(lod_ctr_free_meta_top);
        const bool needSlots = fs < gTargetFreeSlots;
        const bool needMeta  = fm < gTargetFreeSlots;
        sSlotBudget = needSlots ? int(gTargetFreeSlots - fs) : 0;
        sMetaBudget = needMeta ? int(gTargetFreeSlots - fm) : 0;
        sStopEvict = (needSlots || needMeta) ? 0u : 1u;
    }
    GroupMemoryBarrierWithGroupSync();
    if (sStopEvict != 0u) return;

    const uint baseCursor = gCounters.Load(lod_ctr_evict_cursor);
    const uint curFreeSlots = gCounters.Load(lod_ctr_free_slot_top);
    const bool tightSlots = curFreeSlots < (gTargetFreeSlots / 2u);
    const uint scanCount = min(gMetaPoolCap, 16384u);
    const uint maxProbe = min(gHashMask + 1u, lod_hash_max_probe);

    for (uint chunk = 0u; chunk < scanCount; chunk += 256u) {
        if (sSlotBudget <= 0 && sMetaBudget <= 0) break;
        const uint i = chunk + gi;
        uint candMeta = 0u;
        uint candSlot = lod_no_slot;
        uint2 candKey = uint2(0u, 0u);
        uint wantS = 0u;
        uint wantM = 0u;

        if (i < scanCount) {
            candMeta = (baseCursor + i) % gMetaPoolCap;
            const BrickMetaGPU m = gBrickMeta[candMeta];
            const uint s = m.slot_state_sign;
            const uint st = unpack_brick_state(s);
            if ((st == lod_state_valid || st == lod_state_locked) && !unpack_brick_pinned(s)) {
                candSlot = unpack_atlas_slot(s);
                if (candSlot != lod_no_slot || sMetaBudget > 0) {
                    const uint lastFrame = gBrickLRU[candMeta];
                    const uint minAge = (st == lod_state_locked) ? 24u
                        : (tightSlots ? ((candSlot == lod_no_slot) ? 12u : 6u)
                                      : ((candSlot == lod_no_slot) ? 32u : 16u));
                    if (gFrameIndex - lastFrame >= minAge) {
                        candKey = uint2(m.key_lo, m.key_hi);
                        wantM = 1u;
                        wantS = (candSlot != lod_no_slot) ? 1u : 0u;
                    }
                }
            }
        }
        sWantSlot[gi] = wantS;
        sWantMeta[gi] = wantM;
        sClearedSlot[gi] = 0u;
        sClearedMeta[gi] = 0u;
        GroupMemoryBarrierWithGroupSync();

        // Phase 1: deterministically pick up to remaining budget in ascending index order.
        if (gi == 0u) {
            int remS = sSlotBudget;
            int remM = sMetaBudget;
            for (uint t = 0u; t < 256u; ++t) {
                sGrant[t] = 0u;
                if (sWantMeta[t] == 0u) continue;
                const bool needSlot = (sWantSlot[t] != 0u);
                if (needSlot && remS <= 0 && remM <= 0) continue;
                if (!needSlot && remM <= 0) continue;
                sGrant[t] = 1u;
                if (needSlot) --remS;
                --remM;
            }
        }
        GroupMemoryBarrierWithGroupSync();

        // Phase 2: tombstone hash slot & release meta state FIRST, only count actually cleared entries.
        if (sGrant[gi] != 0u) {
            const uint tag10 = brick_key_tag10(candKey);
            uint slot = hash_brick_key(candKey) & gHashMask;
            [loop]
            for (uint probe = 0u; probe < maxProbe; ++probe) {
                const uint entry = gHashTable[slot];
                if (entry == lod_hash_empty) break;
                if (entry != lod_hash_tombstone && (entry >> 22) == tag10 && (entry & 0x3fffffu) == candMeta) {
                    gHashTable[slot] = lod_hash_tombstone;
                    gBrickMeta[candMeta].slot_state_sign = pack_brick_slot_state(
                        lod_no_slot, 0u, false, lod_state_free, false);
                    sClearedMeta[gi] = 1u;
                    sClearedSlot[gi] = (candSlot != lod_no_slot) ? 1u : 0u;
                    break;
                }
                slot = (slot + 1u) & gHashMask;
            }
        }
        GroupMemoryBarrierWithGroupSync();

        // Phase 3: advance free stack tops & tombstone count ONLY by the exact count cleared in Phase 2.
        if (gi == 0u) {
            uint addS = 0u;
            uint addM = 0u;
            for (uint t = 0u; t < 256u; ++t) {
                if (sClearedMeta[t] == 0u) continue;
                if (sClearedSlot[t] != 0u) {
                    sSlotPos[t] = addS++;
                    --sSlotBudget;
                }
                sMetaPos[t] = addM++;
                --sMetaBudget;
            }
            if (addS > 0u) {
                uint baseS = 0u;
                gCounters.InterlockedAdd(lod_ctr_free_slot_top, addS, baseS);
                sBaseSlotTop = baseS;
            }
            if (addM > 0u) {
                uint baseM = 0u;
                gCounters.InterlockedAdd(lod_ctr_free_meta_top, addM, baseM);
                sBaseMetaTop = baseM;
                gCounters.InterlockedAdd(lod_ctr_tombstone_count, addM);
            }
        }
        GroupMemoryBarrierWithGroupSync();

        if (sClearedMeta[gi] != 0u) {
            if (sClearedSlot[gi] != 0u) {
                gFreeSlotStack[sBaseSlotTop + sSlotPos[gi]] = candSlot;
            }
            gFreeMetaStack[sBaseMetaTop + sMetaPos[gi]] = candMeta;
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (gi == 0u) {
        gCounters.Store(lod_ctr_evict_cursor, (baseCursor + scanCount) % gMetaPoolCap);
    }
}
