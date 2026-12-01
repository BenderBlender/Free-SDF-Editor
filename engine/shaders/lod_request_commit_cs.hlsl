#include "brick_cache.hlsli"

// Reuses kPrepSrvBase / kPrepUavBase descriptors in single-group deterministic commit.
StructuredBuffer<LodRequestGPU> gReqQueueUnused : register(t0);

globallycoherent RWStructuredBuffer<uint> gHashTable : register(u0);
globallycoherent RWStructuredBuffer<BrickMetaGPU> gBrickMeta : register(u1);
RWStructuredBuffer<uint> gFreeSlotStack : register(u2);
RWStructuredBuffer<uint> gFreeMetaStack : register(u3);
RWStructuredBuffer<LodBakeJobGPU> gBakeJobs : register(u4);
RWByteAddressBuffer gCounters : register(u5);
RWByteAddressBuffer gIndirectArgs : register(u6);

ConstantBuffer<LodBakeConstants> gCfg : register(b0);

groupshared uint sBankCount[4];
groupshared uint sBankTake[4];
groupshared uint sBankDstOff[4];
groupshared uint sGrandTake;
groupshared uint sBaseSlotTop;
groupshared uint sBaseMetaTop;

[numthreads(512, 1, 1)]
void CSMain(uint gi : SV_GroupIndex) {
    if (gi == 0u) {
        uint sumCnt = 0u;
        [unroll]
        for (uint b = 0u; b < 4u; ++b) {
            const uint c = min(gCounters.Load(lod_ctr_bank_unique_base + b * 4u), lod_max_raw_requests);
            gCounters.Store(lod_ctr_bank_unique_base + b * 4u, 0u);
            sBankCount[b] = c;
            sBankTake[b] = 0u;
            sumCnt += c;
        }

        const uint availSlots = gCounters.Load(lod_ctr_free_slot_top);
        const uint availMeta = gCounters.Load(lod_ctr_free_meta_top);
        const uint cap = min(gCfg.maxBakePerFrame, lod_max_bake_per_frame);
        const uint budget = min(sumCnt, min(cap, min(availSlots, availMeta)));

        // Water-filling across the 4 banks so small pools never starve even when availSlots < 4.
        uint rem = budget;
        uint activeBanks = 0u;
        [unroll]
        for (uint b0 = 0u; b0 < 4u; ++b0) {
            if (sBankCount[b0] > 0u) ++activeBanks;
        }
        [loop]
        for (uint iter = 0u; iter < 4u && rem > 0u && activeBanks > 0u; ++iter) {
            const uint share = max(1u, rem / activeBanks);
            activeBanks = 0u;
            [unroll]
            for (uint b1 = 0u; b1 < 4u; ++b1) {
                const uint need = sBankCount[b1] - sBankTake[b1];
                if (need > 0u && rem > 0u) {
                    const uint give = min(need, min(share, rem));
                    sBankTake[b1] += give;
                    rem -= give;
                    if (sBankTake[b1] < sBankCount[b1]) ++activeBanks;
                }
            }
        }

        uint grand = 0u;
        [unroll]
        for (uint b2 = 0u; b2 < 4u; ++b2) {
            sBankDstOff[b2] = grand;
            grand += sBankTake[b2];
        }
        sGrandTake = grand;

        if (grand > 0u) {
            gCounters.Store(lod_ctr_free_slot_top, availSlots - grand);
            gCounters.Store(lod_ctr_free_meta_top, availMeta - grand);
            sBaseSlotTop = availSlots - grand;
            sBaseMetaTop = availMeta - grand;
            gCounters.Store(lod_ctr_accepted_count, grand);
            gIndirectArgs.Store(0u, grand);
        } else {
            sBaseSlotTop = availSlots;
            sBaseMetaTop = availMeta;
            gCounters.Store(lod_ctr_accepted_count, 0u);
            gIndirectArgs.Store(0u, 0u);
        }
        if (grand > 0u || grand < sumCnt) {
            gCounters.InterlockedOr(lod_ctr_has_pending, 1u);
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if (sGrandTake == 0u) {
        return;
    }

    // Max 4096 jobs / 512 threads = 8 iterations per thread -> keep reclaim state cleanly in registers.
    uint reclaimMeta[8];
    uint reclaimSlot[8];
    bool reclaimFlag[8];
    [unroll]
    for (uint initPass = 0u; initPass < 8u; ++initPass) {
        reclaimMeta[initPass] = 0u;
        reclaimSlot[initPass] = 0u;
        reclaimFlag[initPass] = false;
    }

    // Phase 1: Pop-only allocation + lock-free CAS hash insertion (NO push onto free stacks yet!)
    [unroll]
    for (uint pass = 0u; pass < 8u; ++pass) {
        const uint j = gi + pass * 512u;
        if (j < sGrandTake) {
            uint srcBank = 0u;
            uint localIdx = j;
            [unroll]
            for (uint b = 1u; b < 4u; ++b) {
                if (j >= sBankDstOff[b]) {
                    srcBank = b;
                    localIdx = j - sBankDstOff[b];
                }
            }

            const LodBakeJobGPU staged = gBakeJobs[lod_stream_stage_base + srcBank * lod_max_raw_requests + localIdx];
            const uint2 key = uint2(staged.meta_idx, staged.atlas_slot);

            const uint metaIdx = gFreeMetaStack[sBaseMetaTop + j];
            const uint atlasSlot = gFreeSlotStack[sBaseSlotTop + j];

            const uint hintBit = ((staged.prog_offset & 1u) != 0u) ? lod_meta_has_child_hint_bit : 0u;
            gBrickMeta[metaIdx].key_lo = key.x;
            gBrickMeta[metaIdx].key_hi = key.y;
            gBrickMeta[metaIdx].slot_state_sign = pack_brick_slot_state(atlasSlot, lod_sign_may_contain, true, lod_state_locked, false) | hintBit;
            gBrickMeta[metaIdx].minmax_packed = 0u;
            DeviceMemoryBarrier();

            uint existingMeta = 0xffffffffu;
            bool reusedTomb = false;
            const bool inserted = lod_hash_insert_cas(gHashTable, gBrickMeta, gCfg.hashMask, key, metaIdx, existingMeta, reusedTomb);
            if (reusedTomb) {
                gCounters.InterlockedAdd(lod_ctr_tombstone_count, uint(-1));
            }

            LodBakeJobGPU job;
            job.brick_x = staged.brick_x;
            job.brick_y = staged.brick_y;
            job.brick_z = staged.brick_z;
            job.level = staged.level;
            job.meta_idx = inserted ? metaIdx : 0xffffffffu;
            job.atlas_slot = inserted ? atlasSlot : lod_no_slot;
            job.prog_offset = 0u;
            job.prog_count = 0u;
            job.eval_band = 0.0f;
            job.pad0 = staged.prog_offset & 1u;
            job.pad1 = 0u;
            job.pad2 = 0u;
            gBakeJobs[j] = job;

            if (!inserted) {
                reclaimFlag[pass] = true;
                reclaimMeta[pass] = metaIdx;
                reclaimSlot[pass] = atlasSlot;
                gBrickMeta[metaIdx].slot_state_sign = pack_brick_slot_state(lod_no_slot, 0u, false, lod_state_free, false);
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();

    // Phase 2: Conflict-free reclaim AFTER all pops finished.
    [unroll]
    for (uint passR = 0u; passR < 8u; ++passR) {
        if (reclaimFlag[passR]) {
            uint sp = 0u, mp = 0u;
            gCounters.InterlockedAdd(lod_ctr_free_slot_top, 1u, sp);
            gFreeSlotStack[sp] = reclaimSlot[passR];
            gCounters.InterlockedAdd(lod_ctr_free_meta_top, 1u, mp);
            gFreeMetaStack[mp] = reclaimMeta[passR];
        }
    }
}
