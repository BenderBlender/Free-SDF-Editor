#include "sdf_core.hlsli"

struct Edit {
    float3 center;
    uint shape;
    float3 size;
    uint op;
};

StructuredBuffer<Edit> edits : register(t0);
RWStructuredBuffer<float> depths : register(u0);
cbuffer Frame : register(b0) {
    uint firstPixel;
    uint width;
    uint height;
    uint editCount;
};

float scene_distance(float3 p) {
    float result = 1.0e10f;
    [loop] for (uint i = 0; i < editCount; ++i) {
        Edit e = edits[i];
        float3 q = p - e.center;
        float d;
        if (e.shape == 0) d = sdf_box(q, e.size);
        else if (e.shape == 1) d = sdf_sphere(q, e.size.x);
        else d = sdf_capped_cylinder_y(q.xzy, e.size.x, e.size.y);
        result = e.op == 0 ? sdf_union(result, d) : sdf_subtract(result, d);
    }
    return result;
}

// У почти параллельной стенки безопасный шаг SDF может оставаться микроскопическим.
// Для трёх форм этой ортографической сцены последовательность границ по Z конечна.
// На каждой границе снова применяем весь стек в исходном порядке.
float boundary_depth(float2 xy) {
    float z = -160.0f;
    [loop] for (uint step = 0; step <= 2 * editCount; ++step) {
        bool solid = false;
        float nextZ = asfloat(0x7f800000);
        [loop] for (uint i = 0; i < editCount; ++i) {
            Edit e = edits[i];
            float2 delta = xy - e.center.xy;
            float halfZ;
            if (e.shape == 0) {
                if (any(abs(delta) > e.size.xy)) continue;
                halfZ = e.size.z;
            } else {
                float radial2 = dot(delta, delta);
                float radius2 = e.size.x * e.size.x;
                if (radial2 > radius2) continue;
                halfZ = e.shape == 1 ? sqrt(max(0.0f, radius2 - radial2)) : e.size.y;
            }
            float enter = e.center.z - halfZ, leave = e.center.z + halfZ;
            bool inside = enter <= z && (z < leave || (enter == leave && z == enter));
            solid = e.op == 0 ? (solid || inside) : (solid && !inside);
            if (enter > z) nextZ = min(nextZ, enter);
            if (leave > z) nextZ = min(nextZ, leave);
        }
        if (solid) return z;
        if (nextZ > 160.0f) return asfloat(0x7f800000);
        z = nextZ;
    }
    return asfloat(0x7fc00000);
}

[numthreads(64, 1, 1)]
void CSMain(uint3 lane : SV_DispatchThreadID) {
    uint pixel = firstPixel + lane.x;
    if (pixel >= width * height) return;
    float mm = 200.0f / width;
    float2 xy = (float2(pixel % width, pixel / width) + 0.5f - 0.5f * float2(width, height)) * float2(mm, -mm);
    float z = -160.0f;
    float previous = z;
    depths[width * height + pixel] = 0.0f;
    [loop] for (uint i = 0; i < 96; ++i) {
        float d = scene_distance(float3(xy, z));
        // Продвигаемся минимум на несколько ULP, иначе луч может застрять на силуэте.
        if (d <= 0.0f) {
            [unroll] for (uint j = 0; j < 5; ++j) {
                float mid = 0.5f * (previous + z);
                if (scene_distance(float3(xy, mid)) <= 0.0f) z = mid;
                else previous = mid;
            }
            depths[pixel] = z;
            return;
        }
        previous = z;
        z += max(d, max(0.00001f, abs(z) * 0.0000005f));
        if (z > 160.0f) {
            depths[pixel] = asfloat(0x7f800000);
            return;
        }
    }
    depths[width * height + pixel] = 1.0f;
    depths[pixel] = boundary_depth(xy);
}
