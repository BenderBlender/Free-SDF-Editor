// raymarch_ps.hlsl — Simple pixel shader raymarcher (S3 pilot)
// Basic sphere-tracing through brick cache for first render test

// SRV resources
StructuredBuffer<uint> brick_data : register(t0);
StructuredBuffer<uint> hash_table : register(t1);

struct PSInput {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

// Simple camera (fixed for test)
static const float3 camera_pos = float3(0.0, 0.0, -3.0);
static const float3 camera_forward = float3(0.0, 0.0, 1.0);
static const float3 camera_right = float3(1.0, 0.0, 0.0);
static const float3 camera_up = float3(0.0, 1.0, 0.0);
static const float fov_tan = 0.577; // ~30 degrees

// Hash function for brick lookup (simple for pilot)
uint hash3(int3 coord) {
    return (coord.x * 73856093u) ^ (coord.y * 19349663u) ^ (coord.z * 83492791u);
}

// Sample SDF from brick cache at world position
float sample_brick_cache(float3 world_pos) {
    // Convert world position to brick coordinates (assume 8mm brick size, level 2)
    float brick_size = 0.008; // 8mm = level 2
    int3 brick_coord = int3(floor(world_pos / brick_size));

    // Look up brick in hash table (simplified — no collision handling)
    uint hash = hash3(brick_coord) % 65536;
    uint entry = hash_table[hash * 4]; // First uint of HashEntry

    // If entry == 0, brick not allocated → return large distance
    if (entry == 0) {
        return 1000.0;
    }

    // Entry contains brick index (simplified)
    uint brick_index = entry;

    // Sample center of brick (simplified — no trilinear interpolation yet)
    uint voxel_offset = brick_index * 512; // 8³ voxels per brick
    uint center_offset = voxel_offset + 256; // Center voxel

    // Decode distance from brick_data (simplified — assuming float encoding)
    float distance = asfloat(brick_data[center_offset]);

    return distance;
}

// Simple sphere-tracing raymarch
float4 PSMain(PSInput input) : SV_Target {
    // Compute ray direction from UV
    float2 ndc = input.uv * 2.0 - 1.0;
    ndc.y = -ndc.y; // Flip Y
    float3 ray_dir = normalize(camera_forward + camera_right * ndc.x * fov_tan + camera_up * ndc.y * fov_tan);

    // Raymarch
    float t = 0.01; // Start slightly ahead
    float max_t = 10.0;
    int max_steps = 64;

    for (int step = 0; step < max_steps; step++) {
        float3 pos = camera_pos + ray_dir * t;
        float dist = sample_brick_cache(pos);

        if (dist < 0.001) {
            // Hit — simple shading (normal approximation)
            float3 eps = float3(0.001, 0.0, 0.0);
            float3 normal = normalize(float3(
                sample_brick_cache(pos + eps.xyy) - sample_brick_cache(pos - eps.xyy),
                sample_brick_cache(pos + eps.yxy) - sample_brick_cache(pos - eps.yxy),
                sample_brick_cache(pos + eps.yyx) - sample_brick_cache(pos - eps.yyx)
            ));

            float lambert = max(0.0, dot(normal, normalize(float3(1.0, 1.0, -1.0))));
            float3 color = float3(0.8, 0.9, 1.0) * (0.3 + 0.7 * lambert);
            return float4(color, 1.0);
        }

        t += dist;
        if (t > max_t) break;
    }

    // Miss — background
    return float4(0.05, 0.05, 0.08, 1.0);
}
