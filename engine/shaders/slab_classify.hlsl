#include "camera_render_layout.hlsli"
#include "slab_clip.hlsli"

ByteAddressBuffer frame_input : register(t0);
RWStructuredBuffer<uint> frame_output : register(u0);
RWByteAddressBuffer slab_mask : register(u1);
cbuffer Phase : register(b0) { uint ray_count; uint ray_offset; uint tile_origin; };

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    if (id.x >= ray_count) return;
    const uint address = ray_offset + id.x * camera_render_ray_bytes;
    const uint4 first = frame_input.Load4(address);
    const uint4 last = frame_input.Load4(address + 16);
    SlabRawRay ray;
    ray.origin[0] = first.x; ray.origin[1] = first.y; ray.origin[2] = first.z;
    ray.direction[0] = first.w; ray.direction[1] = last.x; ray.direction[2] = last.y;
    ray.near_bits = last.z; ray.far_bits = last.w;
    const int3 low = asint(frame_input.Load3(4 * camera_scene_off_lower));
    const int3 high = asint(frame_input.Load3(4 * camera_scene_off_upper));
    const int lower[3] = {low.x, low.y, low.z};
    const int upper[3] = {high.x, high.y, high.z};
    const bool miss = slab_exact_miss(ray, lower, upper);
    slab_mask.Store(id.x * 4, miss ? 1u : 0u);
    if (!miss) return;
    const uint output = id.x * camera_viewport_words;
    frame_output[output] = 0xff211d18u;
    frame_output[output + 1] = 0u;
    frame_output[output + 2] = (camera_render_miss << 16) | camera_render_flag_written;
    frame_output[output + 3] = camera_render_viewport_marker(tile_origin, id.x);
}
