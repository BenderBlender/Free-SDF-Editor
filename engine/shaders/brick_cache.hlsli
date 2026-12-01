// brick_cache.hlsli — 64-bit LOD brick cache helpers for SM 6.0 (k = 0..10)
#ifndef BRICK_CACHE_HLSLI
#define BRICK_CACHE_HLSLI

#include "brick_cache_lod_common.hlsli"

#define BRICK_SIZE 8
#define BRICK_VOXEL_COUNT 512
#define BRICK_CELL_PITCH 7
#define BRICK_PADDING 1
#define PYRAMID_LEVELS 11
#define PYRAMID_BASE_RESOLUTION 0.0125f
#define HASH_TABLE_SIZE 1048576u
#define HASH_EMPTY_KEY 0xFFFFFFFFu

float lod_cell_spacing(uint level) {
    return lod_base_spacing_mm * float(1u << level);
}

float lod_band_width(uint level) {
    // Band = 1.0 * h_k >= (sqrt(3)/2) * h_k keeps cell-center distances strictly < +32767.
    return lod_cell_spacing(level);
}

uint2 pack_brick_key(int3 brick, uint level) {
    const uint ux = uint(brick.x + int(lod_coord_bias)) & 0xffffu;
    const uint uy = uint(brick.y + int(lod_coord_bias)) & 0xffffu;
    const uint uz = uint(brick.z + int(lod_coord_bias)) & 0xffffu;
    return uint2(ux | (uy << 16), uz | ((level & 0xfu) << 16));
}

void unpack_brick_key(uint2 key, out int3 brick, out uint level) {
    brick.x = int(key.x & 0xffffu) - int(lod_coord_bias);
    brick.y = int(key.x >> 16) - int(lod_coord_bias);
    brick.z = int(key.y & 0xffffu) - int(lod_coord_bias);
    level   = (key.y >> 16) & 0xfu;
}

uint hash_brick_key(uint2 key) {
    uint h = key.x * 0x9e3779b1u + 0x85ebca77u;
    h = (h ^ (h >> 16)) * 0x85ebca6bu;
    h ^= key.y * 0xc2b2ae3du;
    h = (h ^ (h >> 15)) * 0x27d4eb2fu;
    h ^= h >> 16;
    return h;
}

uint brick_key_tag10(uint2 key) {
    uint h = (key.x ^ (key.y * 0x9e3779b9u)) * 0x85ebca6bu;
    h ^= h >> 16;
    return h & 0x3ffu;
}

uint pack_brick_slot_state(uint atlasSlot, uint sign, bool inBand, uint state, bool pinned) {
    return (atlasSlot & 0x1fffffu) |
           ((sign & 0x3u) << 21) |
           (inBand ? (1u << 23) : 0u) |
           ((state & 0x7u) << 24) |
           (pinned ? (1u << 27) : 0u);
}

uint unpack_atlas_slot(uint s) { return s & 0x1fffffu; }
uint unpack_brick_sign(uint s) { return (s >> 21) & 0x3u; }
bool unpack_brick_in_band(uint s) { return ((s >> 23) & 1u) != 0u; }
uint unpack_brick_state(uint s) { return (s >> 24) & 0x7u; }
bool unpack_brick_pinned(uint s) { return ((s >> 27) & 1u) != 0u; }

uint pack_minmax_i16(int mn, int mx) {
    return (uint(mn) & 0xffffu) | ((uint(mx) & 0xffffu) << 16);
}

void unpack_minmax_i16(uint packed, out int mn, out int mx) {
    mn = (int(packed) << 16) >> 16;
    mx = int(packed) >> 16;
}

uint3 unpack_atlas_base(uint slot, uint slotShiftX, uint slotMaskX, uint slotShiftY, uint slotMaskY) {
    const uint sx = slot & slotMaskX;
    const uint sy = (slot >> slotShiftX) & slotMaskY;
    const uint sz = slot >> (slotShiftX + slotShiftY);
    return uint3(sx, sy, sz) << 3;
}

uint lod_hash_lookup_srv(StructuredBuffer<uint> table, StructuredBuffer<BrickMetaGPU> metaBuf,
                         uint hashMask, uint2 key, out BrickMetaGPU outMeta) {
    outMeta = (BrickMetaGPU)0;
    const uint tag10 = brick_key_tag10(key);
    uint slot = hash_brick_key(key) & hashMask;
    [loop]
    for (uint probe = 0u; probe < lod_hash_max_probe; ++probe) {
        const uint entry = table[slot];
        if (entry == lod_hash_empty) return 0xffffffffu;
        if (entry != lod_hash_tombstone && (entry >> 22) == tag10) {
            const uint metaIdx = entry & 0x3fffffu;
            const BrickMetaGPU candidate = metaBuf[metaIdx];
            if (candidate.key_lo == key.x && candidate.key_hi == key.y) {
                if (unpack_brick_state(candidate.slot_state_sign) == lod_state_valid) {
                    outMeta = candidate;
                    return metaIdx;
                }
                return 0xffffffffu;
            }
        }
        slot = (slot + 1u) & hashMask;
    }
    return 0xffffffffu;
}

uint lod_hash_lookup_uav(globallycoherent RWStructuredBuffer<uint> table,
                         globallycoherent RWStructuredBuffer<BrickMetaGPU> metaBuf,
                         uint hashMask, uint2 key) {
    const uint tag10 = brick_key_tag10(key);
    uint slot = hash_brick_key(key) & hashMask;
    [loop]
    for (uint probe = 0u; probe < lod_hash_max_probe; ++probe) {
        const uint entry = table[slot];
        if (entry == lod_hash_empty) return 0xffffffffu;
        if (entry != lod_hash_tombstone && (entry >> 22) == tag10) {
            const uint metaIdx = entry & 0x3fffffu;
            const BrickMetaGPU candidate = metaBuf[metaIdx];
            if (candidate.key_lo == key.x && candidate.key_hi == key.y) {
                const uint st = unpack_brick_state(candidate.slot_state_sign);
                if (st == lod_state_valid || st == lod_state_locked) {
                    return metaIdx;
                }
                return 0xffffffffu;
            }
        }
        slot = (slot + 1u) & hashMask;
    }
    return 0xffffffffu;
}

// Wait-free 32-bit CAS insertion for deduplicated batch of distinct keys (reuses tombstones even on full probe).
bool lod_hash_insert_cas(globallycoherent RWStructuredBuffer<uint> table,
                         globallycoherent RWStructuredBuffer<BrickMetaGPU> metaBuf,
                         uint hashMask, uint2 key, uint metaIdx,
                         out uint existingMeta, out bool reusedTomb) {
    existingMeta = 0xffffffffu;
    reusedTomb = false;
    const uint tag10 = brick_key_tag10(key);
    const uint newEntry = (tag10 << 22) | (metaIdx & 0x3fffffu);
    uint slot = hash_brick_key(key) & hashMask;
    uint firstTomb = 0xffffffffu;

    [loop]
    for (uint probe = 0u; probe < lod_hash_max_probe; ++probe) {
        const uint entry = table[slot];
        if (entry == lod_hash_empty) {
            if (firstTomb != 0xffffffffu) {
                uint prevT = 0u;
                InterlockedCompareExchange(table[firstTomb], lod_hash_tombstone, newEntry, prevT);
                if (prevT == lod_hash_tombstone) {
                    reusedTomb = true;
                    return true;
                }
                if (prevT != lod_hash_empty && prevT != lod_hash_tombstone && (prevT >> 22) == tag10) {
                    const uint winMetaT = prevT & 0x3fffffu;
                    const BrickMetaGPU mT = metaBuf[winMetaT];
                    if (mT.key_lo == key.x && mT.key_hi == key.y) {
                        existingMeta = winMetaT;
                        return false;
                    }
                }
                firstTomb = 0xffffffffu;
            }
            uint prev = 0u;
            InterlockedCompareExchange(table[slot], lod_hash_empty, newEntry, prev);
            if (prev == lod_hash_empty) return true;
            // Contended empty bucket: check winner's already-published key (DeviceMemoryBarrier before CAS).
            if (prev != lod_hash_empty && prev != lod_hash_tombstone && (prev >> 22) == tag10) {
                const uint winMeta = prev & 0x3fffffu;
                const BrickMetaGPU m = metaBuf[winMeta];
                if (m.key_lo == key.x && m.key_hi == key.y) {
                    existingMeta = winMeta;
                    return false;
                }
            }
        } else if (entry == lod_hash_tombstone) {
            if (firstTomb == 0xffffffffu) firstTomb = slot;
        } else if ((entry >> 22) == tag10) {
            const uint candMeta = entry & 0x3fffffu;
            const BrickMetaGPU m = metaBuf[candMeta];
            if (m.key_lo == key.x && m.key_hi == key.y) {
                existingMeta = candMeta;
                return false;
            }
        }
        slot = (slot + 1u) & hashMask;
    }
    if (firstTomb != 0xffffffffu) {
        uint prevEnd = 0u;
        InterlockedCompareExchange(table[firstTomb], lod_hash_tombstone, newEntry, prevEnd);
        if (prevEnd == lod_hash_tombstone) {
            reusedTomb = true;
            return true;
        }
    }
    return false;
}

#endif // BRICK_CACHE_HLSLI
