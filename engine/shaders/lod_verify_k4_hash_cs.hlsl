#include "brick_cache.hlsli"

StructuredBuffer<BrickMetaGPU> gBrickMeta : register(t0);
Texture3D<float> gAtlas : register(t1);

RWStructuredBuffer<uint4> gOutDigests : register(u0);
RWByteAddressBuffer gOutCount : register(u1);

cbuffer HashVerifyConstants : register(b0) {
    uint gMetaPoolCap;
    uint gSlotShiftX;
    uint gSlotMaskX;
    uint gSlotShiftY;
    uint gSlotMaskY;
    uint gMinLevel;
    uint gMaxOutCount;
    uint gPad0;
};

groupshared uint sActive;
groupshared uint sMetaSlot;
groupshared uint sSign;
groupshared uint sMetaDigest;
groupshared uint sOutIdx;
groupshared uint sLaneHash[64];

uint mix_u32(uint h, uint x) {
    h ^= x * 0x85ebca6bu;
    h = ((h << 13) | (h >> 19)) * 0xc2b2ae3du;
    h ^= h >> 16;
    return h;
}

[numthreads(64, 1, 1)]
void CSMain(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex) {
    if (gi == 0u) {
        sActive = 0u;
        sMetaSlot = lod_no_slot;
        sSign = 0u;
        sMetaDigest = 0u;
        sOutIdx = 0xffffffffu;
        if (gid.x < gMetaPoolCap) {
            const BrickMetaGPU m = gBrickMeta[gid.x];
            const uint s = m.slot_state_sign;
            if (unpack_brick_state(s) == lod_state_valid) {
                int3 bcoord;
                uint level;
                unpack_brick_key(uint2(m.key_lo, m.key_hi), bcoord, level);
                if (level >= gMinLevel) {
                    const uint sign = unpack_brick_sign(s);
                    const bool inBand = unpack_brick_in_band(s);
                    const bool pinned = unpack_brick_pinned(s);
                    uint mh = 0x9e3779b9u;
                    mh = mix_u32(mh, m.key_lo);
                    mh = mix_u32(mh, m.key_hi);
                    mh = mix_u32(mh, (sign & 3u) | (inBand ? 4u : 0u) | (pinned ? 8u : 0u));
                    mh = mix_u32(mh, m.minmax_packed);
                    sMetaDigest = mh;
                    sSign = sign;
                    sMetaSlot = unpack_atlas_slot(s);
                    uint idx = 0u;
                    gOutCount.InterlockedAdd(0u, 1u, idx);
                    sOutIdx = idx;
                    sActive = 1u;
                }
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (sActive == 0u) return;

    uint vh = 0x27d4eb2fu;
    if (sSign == lod_sign_may_contain && sMetaSlot != lod_no_slot) {
        const uint3 baseCoord = unpack_atlas_base(sMetaSlot, gSlotShiftX, gSlotMaskX, gSlotShiftY, gSlotMaskY);
        for (uint v = gi; v < 512u; v += 64u) {
            const uint vx = v & 7u;
            const uint vy = (v >> 3) & 7u;
            const uint vz = (v >> 6) & 7u;
            const float fval = gAtlas.Load(int4(int3(baseCoord + uint3(vx, vy, vz)), 0));
            const int ival = clamp(int(round(clamp(fval, -1.0f, 1.0f) * 32767.0f)), -32767, 32767);
            vh = mix_u32(vh, uint(ival & 0xffff) | (v << 16));
        }
    }
    sLaneHash[gi] = vh;
    GroupMemoryBarrierWithGroupSync();

    if (gi == 0u) {
        uint totalV = 0x517cc1b7u;
        [unroll]
        for (uint l = 0u; l < 64u; ++l) {
            totalV = mix_u32(totalV, sLaneHash[l]);
        }
        if (sOutIdx < gMaxOutCount) {
            const BrickMetaGPU m = gBrickMeta[gid.x];
            gOutDigests[sOutIdx] = uint4(m.key_lo, m.key_hi, sMetaDigest, totalV);
        }
    }
}
