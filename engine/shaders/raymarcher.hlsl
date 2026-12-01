// raymarcher.hlsl — Primary ray marching compute shader (S3)
// Renders SDF scene by sampling brick cache with Söderlund intersection

#include "brick_cache.hlsli"
#include "sdf_core.hlsli"

// Root constants
cbuffer RaymarcherParams : register(b0) {
    float3 camera_pos;
    float3 camera_forward;
    float3 camera_right;
    float3 camera_up;
    float fov_tan;           // tan(fov / 2)
    uint2 resolution;        // Output texture size
    uint current_level;      // Current pyramid level
};

// UAV resources
RWStructuredBuffer<HashEntry> hash_table : register(u0);
RWStructuredBuffer<float> brick_data : register(u1);
RWTexture2D<float4> output_texture : register(u2);

// Söderlund trilinear ray-box intersection (ENGINE_DESIGN.md §6.2)
// Returns t_min, t_max; negative t_min if ray misses
float2 ray_brick_intersection(float3 ray_origin, float3 ray_dir, float3 brick_min, float3 brick_max) {
    float3 t0 = (brick_min - ray_origin) / ray_dir;
    float3 t1 = (brick_max - ray_origin) / ray_dir;

    float3 t_min_vec = min(t0, t1);
    float3 t_max_vec = max(t0, t1);

    float t_min = max(max(t_min_vec.x, t_min_vec.y), t_min_vec.z);
    float t_max = min(min(t_max_vec.x, t_max_vec.y), t_max_vec.z);

    if (t_max < t_min || t_max < 0.0) {
        return float2(-1.0, -1.0); // Miss
    }

    return float2(max(t_min, 0.0), t_max);
}

// Raymarch single ray (simplified — no hierarchical traversal yet)
float3 raymarch(float3 ray_origin, float3 ray_dir) {
    BrickCacheResources cache;
    cache.hash_table = hash_table;
    cache.brick_data = brick_data;

    float t = 0.1; // Near plane
    const float t_max = 1000.0; // Far plane
    const float epsilon = 0.001;

    [loop]
    for (int i = 0; i < 128; i++) {
        float3 pos = ray_origin + ray_dir * t;

        // Sample brick cache
        float dist = sample_brick_cache(cache, pos, current_level);

        if (dist < epsilon) {
            // Hit surface — compute normal via gradient
            float3 normal = normalize(float3(
                sample_brick_cache(cache, pos + float3(epsilon, 0, 0), current_level) - dist,
                sample_brick_cache(cache, pos + float3(0, epsilon, 0), current_level) - dist,
                sample_brick_cache(cache, pos + float3(0, 0, epsilon), current_level) - dist
            ));

            // Simple shading
            float3 light_dir = normalize(float3(1, 1, -1));
            float ndotl = max(0.0, dot(normal, light_dir));
            return float3(0.8, 0.8, 0.9) * (0.3 + 0.7 * ndotl);
        }

        if (dist >= 1e6 || t > t_max) {
            break; // Miss or far plane
        }

        t += max(dist * 0.9, epsilon); // Conservative step
    }

    // Sky gradient
    float sky = 0.5 + 0.5 * ray_dir.y;
    return lerp(float3(0.7, 0.8, 0.9), float3(0.3, 0.5, 0.8), sky);
}

[numthreads(8, 8, 1)]
void CSMain(uint3 dispatch_id : SV_DispatchThreadID) {
    if (any(dispatch_id.xy >= resolution)) {
        return;
    }

    // Compute ray direction
    float2 uv = (float2(dispatch_id.xy) + 0.5) / float2(resolution);
    float2 ndc = uv * 2.0 - 1.0; // [-1, 1]
    ndc.y = -ndc.y; // Flip Y

    float3 ray_dir = normalize(
        camera_forward +
        camera_right * ndc.x * fov_tan +
        camera_up * ndc.y * fov_tan
    );

    // Raymarch
    float3 color = raymarch(camera_pos, ray_dir);

    // Write output
    output_texture[dispatch_id.xy] = float4(color, 1.0);
}
