// voxelizer.hlsl — GPU voxelizer for Edit operations (S3)
// Evaluates SDF at voxel grid points and fills brick cache

#include "brick_cache.hlsli"
#include "sdf_core.hlsli"

// Root constants
cbuffer VoxelizerParams : register(b0) {
    float3 volume_min_mm;        // AABB min corner
    float3 volume_max_mm;        // AABB max corner
    uint target_level;           // Pyramid level to voxelize
    uint operation_root;         // Index of root operation in operation graph
};

// UAV resources
RWStructuredBuffer<HashEntry> hash_table : register(u0);
RWStructuredBuffer<float> brick_data : register(u1);
RWByteAddressBuffer lru_counter : register(u2);

// Allocate a new brick index (simplified for S3 — no LRU eviction yet)
uint allocate_brick_index() {
    uint index;
    lru_counter.InterlockedAdd(0, 1, index);
    return index;
}

// Voxelize one brick: dispatch as (num_bricks_x, num_bricks_y, num_bricks_z)
// Each group fills one brick (8×8×8 threads)
[numthreads(BRICK_SIZE, BRICK_SIZE, BRICK_SIZE)]
void CSMain(
    uint3 group_id : SV_GroupID,
    uint3 thread_id : SV_GroupThreadID
) {
    // Compute brick world-space origin
    float voxel_size = PYRAMID_BASE_RESOLUTION * (1u << target_level);
    float brick_size_mm = BRICK_SIZE * voxel_size;

    int3 brick_coord = int3(group_id);
    float3 brick_origin_mm = volume_min_mm + float3(brick_coord) * brick_size_mm;

    // Compute voxel world position
    float3 voxel_offset = float3(thread_id) * voxel_size;
    float3 world_pos = brick_origin_mm + voxel_offset;

    // Evaluate SDF (TODO S4: replace with operation graph traversal)
    float dist = sdf_sphere(world_pos, 50.0); // Hardcoded test scene

    // Allocate brick on first thread
    uint brick_index;
    if (all(thread_id == 0)) {
        BrickKey key = BrickKey::make(target_level, brick_coord);

        // Check if brick already exists
        brick_index = hash_table_lookup(hash_table, key.packed);

        if (brick_index == 0xFFFFFFFF) {
            // Allocate new brick
            brick_index = allocate_brick_index();

            // Insert into hash table
            uint timestamp = 0; // TODO: Get from lru_counter
            hash_table_insert(hash_table, key.packed, brick_index, timestamp);
        }
    }

    // Broadcast brick_index to all threads in group
    brick_index = WaveReadLaneFirst(brick_index);

    // Write SDF value to brick data
    uint linear_index = thread_id.z * BRICK_SIZE * BRICK_SIZE +
                        thread_id.y * BRICK_SIZE +
                        thread_id.x;
    uint brick_offset = brick_index * BRICK_VOXEL_COUNT;
    brick_data[brick_offset + linear_index] = dist;
}
