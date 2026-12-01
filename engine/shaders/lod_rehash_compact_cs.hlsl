#include "brick_cache.hlsli"

globallycoherent RWStructuredBuffer<uint> gHashTable : register(u0);
globallycoherent RWStructuredBuffer<BrickMetaGPU> gBrickMeta : register(u1);
RWByteAddressBuffer gCounters : register(u2);

cbuffer RehashConstants : register(b0) {
    uint gMetaPoolCap;
    uint gHashMask;
    uint gPad0;
    uint gPad1;
};

[numthreads(256, 1, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID) {
    const uint metaIdx = dtid.x;
    if (metaIdx >= gMetaPoolCap) return;

    const BrickMetaGPU m = gBrickMeta[metaIdx];
    const uint st = unpack_brick_state(m.slot_state_sign);
    if (st != lod_state_valid || unpack_brick_pinned(m.slot_state_sign)) return;

    const uint2 key = uint2(m.key_lo, m.key_hi);
    uint existingMeta = 0xffffffffu;
    bool reusedTomb = false;
    if (!lod_hash_insert_cas(gHashTable, gBrickMeta, gHashMask, key, metaIdx, existingMeta, reusedTomb) &&
        existingMeta == 0xffffffffu) {
        gCounters.InterlockedOr(lod_ctr_select_overflow, 64u);
    }
}
