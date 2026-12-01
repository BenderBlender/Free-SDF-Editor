// Ограниченный эксперимент S2: h=1, hard CSG, ортографические лучи +Z.
// Пределы погрешности относятся только к этой сцене и её координатам.
ByteAddressBuffer atlasInput : register(t0);
Texture3D<float> atlas : register(t1);
SamplerState linearClamp : register(s0);
RWStructuredBuffer<float> output : register(u1);
cbuffer Frame : register(b0) {
    uint editCount, jobOffset, jobCount, sampleOffset;
    uint sampleCount;
    float spacing, band, evaluationBand;
    uint width, height, mode, firstRay;
    float epsilon, normalStep;
    uint maxSteps;
    float nodeError, exactError, advanceError;
    uint2 reserved;
};
#include "../shaders/brick_atlas_access.hlsli"
#include "../shaders/brick_program.hlsli"
#include "s2_first_hit.hlsli"

static const float3 worldLow = float3(-91, -49, -14);
static const float3 worldHigh = float3(91, 49, 14);
static const float machineEpsilon = 1.1920928955078125e-7f;

float failure() { return asfloat(0x7fc00000u); }
float failure_code(uint code) { return asfloat(0x7fc00000u | code); }
float miss() { return asfloat(0x7f800000u); }

bool locate(float3 p, out BrickJob job) {
    job = (BrickJob)0;
    if (any(p < worldLow) || any(p > worldHigh)) return false;
    // Общая грань принадлежит следующему блоку, кроме последней грани bbox.
    int3 cell = min(int3(floor((p - worldLow) / 7.0f)), int3(25, 13, 3));
    // Деление рядом с гранью может округлиться в целое. Владение гранью
    // уточняем сравнением с точной целой мировой базой без толчка луча.
    float3 base = worldLow + float3(cell * 7);
    cell -= int3(p.x < base.x, p.y < base.y, p.z < base.z);
    base = worldLow + float3(cell * 7);
    cell += int3(p.x >= base.x + 7 && cell.x < 25,
                 p.y >= base.y + 7 && cell.y < 13,
                 p.z >= base.z + 7 && cell.z < 3);
    job = load_brick_job(uint(cell.x + 26 * (cell.y + 14 * cell.z)));
    return true;
}

float exact_field(float3 p) {
    BrickJob job;
    // Только для S2: внешняя грань атласа дальше всех Union-примитивов,
    // чем B. Неизвестные слоты произвольной сцены так заменять нельзя.
    if (!locate(p, job)) return band;
    return eval_brick_program(atlasInput, editCount, job.programOffset, job.programCount,
                              p, band, evaluationBand);
}

float cache_field(float3 p) {
    BrickJob job;
    if (!locate(p, job)) return band;
    return sample_sdf_brick(atlas, linearClamp, job.atlasBase,
                            p - float3(job.latticeBase), band);
}

float manual_cache(BrickJob job, float3 p, out float error) {
    precise float3 local = clamp(p - float3(job.latticeBase), 0.0f, 7.0f);
    int3 cell = min(int3(floor(local)), int3(6, 6, 6));
    precise float3 f = local - float3(cell);
    int3 q = int3(job.atlasBase) + cell;
    // local=7 использует последнюю ячейку собственного слота; соседний
    // физический слот может принадлежать совсем другому мировому блоку.
    precise float a = lerp(atlas.Load(int4(q, 0)), atlas.Load(int4(q + int3(1,0,0), 0)), f.x);
    precise float b = lerp(atlas.Load(int4(q + int3(0,1,0), 0)), atlas.Load(int4(q + int3(1,1,0), 0)), f.x);
    precise float c = lerp(atlas.Load(int4(q + int3(0,0,1), 0)), atlas.Load(int4(q + int3(1,0,1), 0)), f.x);
    precise float d = lerp(atlas.Load(int4(q + int3(0,1,1), 0)), atlas.Load(int4(q + int3(1,1,1), 0)), f.x);
    precise float value = lerp(lerp(a, b, f.y), lerp(c, d, f.y), f.z) * band;
    precise float variance = dot(f, 1.0f - f);
    error = spacing * sqrt(max(variance, 0.0f)) + nodeError +
            32.0f * machineEpsilon * (spacing + band);
    return value;
}

float trace_cache(float2 xy) {
    float previous = cache_field(float3(xy, -14.0f));
    if (!isfinite(previous) || previous <= 0) return failure();
    [loop] for (int iz = -13; iz <= 14; ++iz) {
        float current = cache_field(float3(xy, float(iz)));
        if (!isfinite(current)) return failure();
        if (current <= 0) {
            precise float root = float(iz - 1) + previous / (previous - current);
            return root;
        }
        previous = current;
    }
    return miss();
}

float3 inspect_cache(float2 xy) {
    float root = miss(), minBias = 0, maxBias = 0, previous = band;
    [loop] for (int iz = -14; iz <= 14; ++iz) {
        float3 p = float3(xy, float(iz));
        BrickJob job;
        if (!locate(p, job)) continue;
        float unusedError;
        float manual = manual_cache(job, p, unusedError);
        float hardware = cache_field(p);
        if (!isfinite(manual) || !isfinite(hardware)) return failure_code(8).xxx;
        float bias = hardware - manual;
        minBias = min(minBias, bias);
        maxBias = max(maxBias, bias);
        if (iz == -14 && manual <= 0) return failure_code(8).xxx;
        if (iz > -14 && !isfinite(root) && previous > 0 && manual <= 0)
            root = float(iz - 1) + previous / (previous - manual);
        previous = manual;
    }
    return float3(root, minBias, maxBias);
}

float trace_exact(float2 xy, bool hybrid, out uint3 stats) {
    stats = 0;
    float z = -14.0f;
    [loop] for (uint stepIndex = 0; stepIndex < maxSteps; ++stepIndex) {
        stats.x = stepIndex + 1;
        if (z >= 14.0f) return miss();
        float3 p = float3(xy, z);
        BrickJob job;
        if (!locate(p, job)) return failure_code(1);
        float entryZ = float(job.latticeBase.z), exitZ = entryZ + 7;
        if (job.programCount == 0) { z = exitZ; continue; }
        if (hybrid) {
            float error;
            float cached = manual_cache(job, p, error);
            if (!isfinite(cached) || !isfinite(error)) return failure_code(2);
            precise float lowerBound = cached - error;
            if (lowerBound > spacing * 0.25f) {
                precise float nextZ = min(z + lowerBound - advanceError, exitZ);
                if (nextZ <= z) return failure_code(4);
                z = nextZ;
                continue;
            }
        }
        // Весь блок рассматривается с его исходной грани: малая SDF у стенки
        // не подменяет первое пересечение и не разрешает остановиться раньше.
        ++stats.y;
        S2Hit hit = s2_first_hit(atlasInput, editCount, job.programOffset, job.programCount, xy, entryZ, exitZ);
        if (hit.status > 1) return failure_code(32 + hit.status * 16 + hit.reason);
        if (hit.status == 1) {
            if (double(hit.depth) + double(hit.error) + double(advanceError) < double(z)) return failure_code(9);
            return hit.depth;
        }
        ++stats.z;
        z = exitZ;
    }
    return failure_code(5);
}

float normal_field(float3 p) { return mode == 0 ? cache_field(p) : exact_field(p); }

float3 shade(float3 p) {
    float3 dx = float3(normalStep, 0, 0), dy = float3(0, normalStep, 0), dz = float3(0, 0, normalStep);
    float3 gradient = float3(normal_field(p + dx) - normal_field(p - dx),
                             normal_field(p + dy) - normal_field(p - dy),
                             normal_field(p + dz) - normal_field(p - dz));
    float square = dot(gradient, gradient);
    if (!all(isfinite(gradient)) || !isfinite(square) || square <= 0) return failure_code(6).xxx;
    float3 n = gradient / sqrt(square);
    float key = saturate(dot(n, normalize(float3(-0.4f, 0.65f, -1.0f))));
    float fill = saturate(dot(n, normalize(float3(0.8f, -0.2f, -0.6f))));
    return saturate(float3(0.56f, 0.68f, 0.78f) * (0.18f + 0.65f * key + 0.17f * fill));
}

[numthreads(64, 1, 1)]
void CSMain(uint3 thread : SV_DispatchThreadID) {
    uint ray = firstRay + thread.x;
    uint pixels = width * height;
    if (ray >= pixels) return;
    uint ix = ray % width, iy = ray / width;
    precise float pixel = 200.0f / float(width);
    precise float2 xy = float2(float(ix) + 0.5f - 0.5f * float(width),
                               0.5f * float(height) - float(iy) - 0.5f) * pixel;
    float depth = miss();
    uint3 stats = 0;
    bool diagnostic = mode == 3 || mode == 4;
    bool cacheDiagnostic = mode == 5;
    uint renderMode = cacheDiagnostic ? 0 : (diagnostic ? mode - 2 : mode);
    if (all(xy >= worldLow.xy) && all(xy <= worldHigh.xy))
        depth = renderMode == 0 ? trace_cache(xy) : trace_exact(xy, renderMode == 1, stats);
    float3 rgb = float3(0.035f, 0.045f, 0.06f);
    if (isfinite(depth) && !cacheDiagnostic) rgb = shade(float3(xy, depth));
    if (isnan(depth) || !all(isfinite(rgb))) {
        if (!isnan(depth)) depth = rgb.x;
        rgb = failure().xxx;
    }
    if (diagnostic && !isnan(depth)) rgb = float3(stats);
    if (cacheDiagnostic && !isnan(depth)) rgb = inspect_cache(xy);
    output[ray] = depth;
    output[pixels + ray] = rgb.x;
    output[2 * pixels + ray] = rgb.y;
    output[3 * pixels + ray] = rgb.z;
}
