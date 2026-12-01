// brick_fill.hlsl — Compute shader to fill a brick with SDF values
// Called when a brick cache miss occurs during rendering

#include "brick_cache.hlsli"
#include "sdf_core.hlsli"

// Root constants
cbuffer BrickFillParams : register(b0) {
    uint brick_key;           // BrickKey.packed
    uint brick_index;         // Destination brick index
    float3 brick_origin_mm;   // World-space origin of brick corner
    float voxel_size_mm;      // Resolution at this pyramid level
};

// UAV resources
RWStructuredBuffer<float> brick_data : register(u0);

// Fill brick by evaluating SDF scene at each voxel
// TODO: Replace hardcoded scene with operation graph traversal
[numthreads(8, 8, 8)]
void CSMain(uint3 dispatch_id : SV_DispatchThreadID) {
    // Each thread fills one voxel
    if (any(dispatch_id >= BRICK_SIZE)) {
        return;
    }

    // Compute world-space position
    float3 voxel_offset = float3(dispatch_id) * voxel_size_mm;
    float3 world_pos = brick_origin_mm + voxel_offset;

    // Evaluate SDF (hardcoded test scene: sphere at origin)
    float dist = sdf_sphere(world_pos, 50.0); // 50mm radius

    // Write to brick data buffer
    uint linear_index = dispatch_id.z * BRICK_SIZE * BRICK_SIZE +
                        dispatch_id.y * BRICK_SIZE +
                        dispatch_id.x;
    uint brick_offset = brick_index * BRICK_VOXEL_COUNT;
    brick_data[brick_offset + linear_index] = dist;
}
