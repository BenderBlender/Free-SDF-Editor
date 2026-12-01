#include "brick_cache.hlsli"

StructuredBuffer<LodRequestGPU> gReqQueue : register(t0);

globallycoherent RWStructuredBuffer<uint> gHashTable : register(u0);
globallycoherent RWStructuredBuffer<BrickMetaGPU> gBrickMeta : register(u1);
RWStructuredBuffer<uint> gFreeSlotStack : register(u2);
RWStructuredBuffer<uint> gFreeMetaStack : register(u3);
RWStructuredBuffer<LodBakeJobGPU> gBakeJobs : register(u4);
RWByteAddressBuffer gCounters : register(u5);
RWByteAddressBuffer gIndirectArgs : register(u6);

ConstantBuffer<LodBakeConstants> gCfg : register(b0);

// 1024-entry bitonic sort in LDS (maxRawRequests = 1024)
groupshared uint sKeyLo[1024];
groupshared uint sKeyHi[1024];
groupshared uint sPrio[1024];
groupshared uint sActive[1024];
groupshared uint sScan[1024];
groupshared uint sRawCount;
groupshared uint sOverflowRaw;
groupshared uint sTotalRawAllLevels;
groupshared uint sUsingBuckets;
groupshared uint sLevelDstOff[11];
groupshared uint sLevelTake[11];
groupshared uint sUniqueCount;
groupshared uint sAccepted;
groupshared uint sBaseSlotTop;
groupshared uint sBaseMetaTop;
groupshared uint sJobBase;

bool key_less(uint aLo, uint aHi, uint bLo, uint bHi) {
    if (aHi != bHi) return aHi < bHi;
    return aLo < bLo;
}

void swap_entry(uint a, uint b) {
    const uint tLo = sKeyLo[a]; sKeyLo[a] = sKeyLo[b]; sKeyLo[b] = tLo;
    const uint tHi = sKeyHi[a]; sKeyHi[a] = sKeyHi[b]; sKeyHi[b] = tHi;
    const uint tPr = sPrio[a];  sPrio[a]  = sPrio[b];  sPrio[b]  = tPr;
    const uint tAc = sActive[a]; sActive[a] = sActive[b]; sActive[b] = tAc;
}

[numthreads(512, 1, 1)]
void CSMain(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex) {
    const uint bank = gid.x;
    if (gi == 0u) {
        const uint flatRaw = (bank == 0u) ? gCounters.Load(lod_ctr_req_count) : 0u;
        if (bank == 0u) {
            gCounters.Store(lod_ctr_req_count, 0u);
            gCounters.Store(lod_ctr_arena_head, 0u);
        }

        uint dstCursor = 0u;
        uint overflow = 0u;
        uint totalAll = flatRaw;

        for (int lev = int(lod_level_count) - 1; lev >= 0; --lev) {
            const uint bankLev = bank * lod_level_count + uint(lev);
            const uint cnt = gCounters.Load(lod_ctr_level_counts_base + bankLev * 4u);
            gCounters.Store(lod_ctr_level_counts_base + bankLev * 4u, 0u);
            totalAll += cnt;
            if (cnt > lod_req_bucket_cap) overflow = 1u;
            const uint capped = min(cnt, lod_req_bucket_cap);
            const uint take = min(capped, lod_max_raw_requests - dstCursor);
            sLevelDstOff[lev] = dstCursor;
            sLevelTake[lev] = take;
            dstCursor += take;
            if (capped > take) overflow = 1u;
        }

        if (flatRaw > lod_max_raw_requests && dstCursor == 0u) overflow = 1u;

        sUsingBuckets = (dstCursor > 0u) ? 1u : 0u;
        sRawCount = (dstCursor > 0u) ? dstCursor : min(flatRaw, lod_max_raw_requests);
        sOverflowRaw = overflow;
        sTotalRawAllLevels = totalAll;
        if (totalAll > 0u || overflow != 0u) {
            gCounters.InterlockedOr(lod_ctr_has_pending, 1u);
        }
    }
    GroupMemoryBarrierWithGroupSync();

    // Load up to 1024 requests from this bank's coarsest-first buckets (2 per thread)
    [unroll]
    for (uint pass = 0u; pass < 2u; ++pass) {
        const uint idx = gi + pass * 512u;
        if (idx < sRawCount) {
            uint srcIdx = idx;
            if (sUsingBuckets != 0u) {
                for (int lev = int(lod_level_count) - 1; lev >= 0; --lev) {
                    const uint st = sLevelDstOff[lev];
                    const uint tk = sLevelTake[lev];
                    if (idx >= st && idx < st + tk) {
                        const uint bankLev = bank * lod_level_count + uint(lev);
                        srcIdx = bankLev * lod_req_bucket_cap + (idx - st);
                        break;
                    }
                }
            }
            const LodRequestGPU req = gReqQueue[srcIdx];
            sKeyLo[idx] = req.key_lo;
            sKeyHi[idx] = req.key_hi;
            sPrio[idx]  = req.priority;
            sActive[idx] = 1u;
        } else {
            sKeyLo[idx] = 0xffffffffu;
            sKeyHi[idx] = 0xffffffffu;
            sPrio[idx]  = 0u;
            sActive[idx] = 0u;
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if (sRawCount == 0u) {
        return;
    }

    // Step 1: Bitonic sort 1024 items by (key_hi, key_lo) ascending so identical keys become adjacent.
    for (uint k = 2u; k <= 1024u; k <<= 1u) {
        for (uint j = k >> 1u; j > 0u; j >>= 1u) {
            [unroll]
            for (uint pass = 0u; pass < 2u; ++pass) {
                const uint i = gi + pass * 512u;
                const uint ixj = i ^ j;
                if (ixj > i) {
                    const bool asc = (i & k) == 0u;
                    const bool lt = key_less(sKeyLo[i], sKeyHi[i], sKeyLo[ixj], sKeyHi[ixj]);
                    if ((asc && !lt && (sKeyLo[i] != sKeyLo[ixj] || sKeyHi[i] != sKeyHi[ixj])) ||
                        (!asc && lt)) {
                        swap_entry(i, ixj);
                    }
                }
            }
            GroupMemoryBarrierWithGroupSync();
        }
    }

    // Step 2: Deduplicate adjacent keys and drop keys already present in gHashTable.
    [unroll]
    for (uint pass = 0u; pass < 2u; ++pass) {
        const uint idx = gi + pass * 512u;
        uint keep = sActive[idx];
        if (keep != 0u && idx > 0u) {
            if (sKeyLo[idx] == sKeyLo[idx - 1u] && sKeyHi[idx] == sKeyHi[idx - 1u]) {
                keep = 0u;
            }
        }
        if (keep != 0u) {
            const uint2 key = uint2(sKeyLo[idx], sKeyHi[idx]);
            if (lod_hash_lookup_uav(gHashTable, gBrickMeta, gCfg.hashMask, key) != 0xffffffffu) {
                keep = 0u;
            }
        }
        sActive[idx] = keep;
        if (keep == 0u) sPrio[idx] = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    // Step 3: Bitonic sort 1024 items by (active, priority) DESCENDING so highest priority items sit at 0..uniqueCount-1.
    for (uint k2 = 2u; k2 <= 1024u; k2 <<= 1u) {
        for (uint j2 = k2 >> 1u; j2 > 0u; j2 >>= 1u) {
            [unroll]
            for (uint pass = 0u; pass < 2u; ++pass) {
                const uint i = gi + pass * 512u;
                const uint ixj = i ^ j2;
                if (ixj > i) {
                    const bool keyGt = key_less(sKeyLo[ixj], sKeyHi[ixj], sKeyLo[i], sKeyHi[i]);
                    const bool keyLt = key_less(sKeyLo[i], sKeyHi[i], sKeyLo[ixj], sKeyHi[ixj]);
                    const bool dirDesc = (i & k2) == 0u; // Want descending order at index 0
                    const bool swapDesc = (sActive[i] < sActive[ixj]) ||
                                          (sActive[i] == sActive[ixj] && sPrio[i] < sPrio[ixj]) ||
                                          (sActive[i] == sActive[ixj] && sPrio[i] == sPrio[ixj] && keyGt);
                    const bool swapAsc  = (sActive[i] > sActive[ixj]) ||
                                          (sActive[i] == sActive[ixj] && sPrio[i] > sPrio[ixj]) ||
                                          (sActive[i] == sActive[ixj] && sPrio[i] == sPrio[ixj] && keyLt);
                    if ((dirDesc && swapDesc) || (!dirDesc && swapAsc)) {
                        swap_entry(i, ixj);
                    }
                }
            }
            GroupMemoryBarrierWithGroupSync();
        }
    }

    // Count active entries cleanly via parallel prefix/reduction
    [unroll]
    for (uint pass = 0u; pass < 2u; ++pass) {
        const uint idx = gi + pass * 512u;
        sScan[idx] = sActive[idx];
    }
    GroupMemoryBarrierWithGroupSync();
    [unroll]
    for (uint stride = 512u; stride >= 1u; stride >>= 1u) {
        if (gi < stride) sScan[gi] += sScan[gi + stride];
        GroupMemoryBarrierWithGroupSync();
    }

    if (gi == 0u) {
        sUniqueCount = sScan[0];
        const uint take = min(sUniqueCount, lod_max_raw_requests);
        sAccepted = take;
        gCounters.Store(lod_ctr_bank_unique_base + bank * 4u, take);
        if (sTotalRawAllLevels > take || sUniqueCount > take || sOverflowRaw != 0u) {
            gCounters.InterlockedOr(lod_ctr_has_pending, 1u);
        }
    }
    GroupMemoryBarrierWithGroupSync();

    // Stage sorted deduplicated unique requests into second half of gBakeJobs (slots 4096..8191)
    // so lod_request_commit_cs performs conflict-free sequential pop & CAS insertion across all 4 banks.
    [unroll]
    for (uint pass = 0u; pass < 2u; ++pass) {
        const uint j = gi + pass * 512u;
        if (j < sAccepted) {
            const uint2 key = uint2(sKeyLo[j], sKeyHi[j]);
            int3 brick;
            uint level;
            unpack_brick_key(key, brick, level);

            LodBakeJobGPU staged;
            staged.brick_x = brick.x;
            staged.brick_y = brick.y;
            staged.brick_z = brick.z;
            staged.level = level;
            staged.meta_idx = key.x;
            staged.atlas_slot = key.y;
            staged.prog_offset = sPrio[j];
            staged.prog_count = bank;
            staged.eval_band = 0.0f;
            staged.pad0 = 0u;
            staged.pad1 = 0u;
            staged.pad2 = 0u;
            gBakeJobs[lod_stream_stage_base + bank * lod_max_raw_requests + j] = staged;
        }
    }
}
