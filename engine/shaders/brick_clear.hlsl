// brick_clear.hlsl — Clear hash table to empty state

#include "brick_cache.hlsli"

RWStructuredBuffer<HashEntry> hash_table : register(u0);

[numthreads(256, 1, 1)]
void CSMain(uint3 dispatch_id : SV_DispatchThreadID) {
    uint index = dispatch_id.x;
    if (index >= HASH_TABLE_SIZE) {
        return;
    }

    hash_table[index].key = HASH_EMPTY_KEY;
    hash_table[index].brick_index = 0;
    hash_table[index].lru_timestamp = 0;
    hash_table[index].lock = 0;
}
