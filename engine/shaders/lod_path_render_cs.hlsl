#include "brick_cache.hlsli"
#include "edit_bvh.hlsli"
#include "normals.hlsli"
#include "sdf_core.hlsli"
StructuredBuffer<float4> gContours : register(t22);
#define SDF_HAS_CONTOURS_BUFFER 1
#define SDF_CONTOUR_LOAD(idx) gContours[idx]
#include "sdf_transform.hlsli"
#include "sdf_dispatch.hlsli"
#include "sdf_operations.hlsli"
#include "soderlund_cell.hlsli"

ByteAddressBuffer gDiagIn : register(t0);
ByteAddressBuffer gEdits : register(t1);
ByteAddressBuffer gInstructions : register(t2);
ByteAddressBuffer gBvhData : register(t3);
StructuredBuffer<uint> gEditToSeq : register(t4);
ByteAddressBuffer gTailBvhData : register(t5);
StructuredBuffer<uint> gTailEditToSeq : register(t6);
StructuredBuffer<uint> gUnindexedSeqs : register(t7);
StructuredBuffer<LodGroupGPU> gGroups : register(t8);
StructuredBuffer<uint> gSeqToGroup : register(t9);
StructuredBuffer<uint2> gIntersectSeqs : register(t10);
Texture2D<float4> gMatcap : register(t11);
StructuredBuffer<PaintStampGPU> gPaintStamps : register(t12);
StructuredBuffer<PaintBvhNodeGPU> gPaintBvh : register(t13);
StructuredBuffer<uint> gPaintIdx : register(t14);
StructuredBuffer<MaterialGPU> gMaterials : register(t19);
Texture2D<float4> gHdrAccumPrev : register(t20);
Texture2D<float4> gEnvIbl : register(t21);

SamplerState gLinearClamp : register(s0);
SamplerState gLinearWrap : register(s1);

RWTexture2D<float4> gHdrAccumOut : register(u0);
RWTexture2D<float4> gAlbedoAuxOut : register(u1);
RWTexture2D<float4> gNormalAuxOut : register(u2);

ConstantBuffer<LodShadeConstants> gCfg : register(b0);
ConstantBuffer<RenderEnvGPU> gEnv : register(b1);

static const float kPi = 3.14159265359f;
static const uint kStackPerThread = 40u;
static const uint kTokPerThread = 72u;

groupshared uint sPixBvhStack[64u * kStackPerThread];
groupshared uint sPixTok[64u * kTokPerThread];

// --- Hash & RNG (PCG) ---
uint pcg_hash(uint v) {
    uint state = v * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float rand01(inout uint rng) {
    rng = pcg_hash(rng);
    return float(rng & 0x00ffffffu) / 16777216.0f;
}

float2 rand02(inout uint rng) {
    return float2(rand01(rng), rand01(rng));
}

float3 srgb_to_linear(float3 c) {
    return float3(
        c.r <= 0.04045f ? c.r / 12.92f : pow((c.r + 0.055f) / 1.055f, 2.4f),
        c.g <= 0.04045f ? c.g / 12.92f : pow((c.g + 0.055f) / 1.055f, 2.4f),
        c.b <= 0.04045f ? c.b / 12.92f : pow((c.b + 0.055f) / 1.055f, 2.4f));
}

// --- Compact MatState (8 DWORDs) ---
struct MatState {
    float3 rgb;
    uint pbr0;
    uint pbr1;
    uint matIds;
    uint flagsAndBlend;
    uint domEditIdx;
};

uint pack_pbr2(float a, float b) {
    return (f32tof16(a) & 0xffffu) | ((f32tof16(b) & 0xffffu) << 16);
}
float mat_rough(MatState m) { return f16tof32(m.pbr0 & 0xffffu); }
float mat_metal(MatState m) { return f16tof32((m.pbr0 >> 16) & 0xffffu); }
float mat_ior(MatState m)   { return f16tof32(m.pbr1 & 0xffffu); }
float mat_emit(MatState m)  { return f16tof32((m.pbr1 >> 16) & 0xffffu); }
uint  mat_flags(MatState m) { return m.flagsAndBlend & 0xffu; }
uint  mat_id_a(MatState m)  { return m.matIds & 0xffffu; }
uint  mat_id_b(MatState m)  { return (m.matIds >> 16) & 0xffffu; }
float mat_blend(MatState m) { return float((m.flagsAndBlend >> 16) & 0xffffu) / 65535.0f; }
uint  pack_flags_blend(uint fl, float bw) {
    return (fl & 0xffu) | ((uint(round(saturate(bw) * 65535.0f)) & 0xffffu) << 16);
}

MatState default_mat_state() {
    MatState m;
    m.rgb = srgb_to_linear(float3(0.78f, 0.78f, 0.78f));
    m.pbr0 = pack_pbr2(0.35f, 0.0f);
    m.pbr1 = pack_pbr2(1.5f, 0.0f);
    m.matIds = 0u;
    m.flagsAndBlend = 0u;
    m.domEditIdx = 0xffffffffu;
    return m;
}

float eval_edit_world_p(uint editIdx, float3 position, bool needMat, out MatState outMat) {
    const uint offset = editIdx * 128u;
    const uint4 header = gEdits.Load4(offset);
    SdfTransform pose;
    pose.to_local_x = asfloat(gEdits.Load4(offset + 16u));
    pose.to_local_y = asfloat(gEdits.Load4(offset + 32u));
    pose.to_local_z = asfloat(gEdits.Load4(offset + 48u));
    pose.origin_scale = asfloat(gEdits.Load4(offset + 64u));
    float params[8];
    [unroll]
    for (uint i = 0u; i < 8u; ++i) {
        params[i] = asfloat(gEdits.Load(offset + 80u + 4u * i));
    }
    const uint pad2 = gEdits.Load(offset + 124u);
    if (needMat) {
        const uint2 matXY = gEdits.Load2(offset + 116u);
        const bool hasCol = (pad2 & lod_mat_has_color) != 0u;
        const bool hasPbr = (pad2 & lod_mat_has_pbr) != 0u;
        const bool affCol = (pad2 & lod_mat_affect_color) != 0u;
        outMat.rgb = hasCol
            ? srgb_to_linear(float3(
                  float(matXY.x & 0xffu) / 255.0f,
                  float((matXY.x >> 8) & 0xffu) / 255.0f,
                  float((matXY.x >> 16) & 0xffu) / 255.0f))
            : srgb_to_linear(float3(0.78f, 0.78f, 0.78f));
        const float rough = hasPbr ? max(0.01f, float(matXY.y & 0xffu) / 255.0f) : 0.35f;
        const float metal = hasPbr ? float((matXY.y >> 8) & 0xffu) / 255.0f : 0.0f;
        const float emit  = hasPbr ? (float((matXY.y >> 16) & 0xffu) / 255.0f) * 4.0f : 0.0f;
        const float ior   = hasPbr ? (1.0f + (float((matXY.y >> 24) & 0xffu) / 255.0f) * 2.0f) : 1.5f;
        outMat.pbr0 = pack_pbr2(rough, metal);
        outMat.pbr1 = pack_pbr2(ior, emit);
        const uint mid = pad2 & 0xffffu;
        outMat.matIds = mid | (mid << 16);
        outMat.flagsAndBlend = (hasCol ? 1u : 0u) | (affCol ? 2u : 0u) | (hasPbr ? 4u : 0u);
        outMat.domEditIdx = editIdx;
    } else {
        outMat = default_mat_state();
    }
    return sdf_eval_primitive_world_edit(header.x, position, pose, params, pad2);
}

float eval_mat_blend_weight(uint blend, float t) {
    const float tc = saturate(t);
    if (blend == sdf_blend_Smooth) {
        return tc * tc * (3.0f - 2.0f * tc);
    }
    if (blend == sdf_blend_InvertedRound) {
        const float u = clamp(2.0f * tc - 1.0f, -1.0f, 1.0f);
        if (abs(u) <= 1e-6f) return 0.5f;
        const float s = (u >= 0.0f) ? 1.0f : -1.0f;
        return saturate(0.5f + 0.5f * s * pow(abs(u), 0.65f));
    }
    return tc;
}

void blend_mat_pair_pt(inout MatState mA, MatState mB, float w) {
    const uint prevA = mat_id_a(mA);
    const uint idB = mat_id_a(mB);
    const bool aHasCol = (mat_flags(mA) & 1u) != 0u;
    const bool bHasCol = (mat_flags(mB) & 1u) != 0u;
    const bool bHasPbr = (mat_flags(mB) & 4u) != 0u;
    if (bHasCol) {
        mA.rgb = lerp(mA.rgb, mB.rgb, w);
    } else if (!aHasCol && bHasPbr) {
        mA.rgb = lerp(mA.rgb, srgb_to_linear(float3(0.78f, 0.78f, 0.78f)), w);
    }
    mA.pbr0 = pack_pbr2(lerp(mat_rough(mA), mat_rough(mB), w), lerp(mat_metal(mA), mat_metal(mB), w));
    mA.pbr1 = pack_pbr2(lerp(mat_ior(mA), mat_ior(mB), w), lerp(mat_emit(mA), mat_emit(mB), w));
    uint fl = mat_flags(mA);
    if ((bHasCol || bHasPbr) && w > 0.001f) fl |= 1u;
    if (bHasPbr && w > 0.001f) fl |= 4u;
    if (w >= 0.5f) {
        fl = (fl & 5u) | (mat_flags(mB) & 2u);
        mA.matIds = idB | (prevA << 16);
        mA.flagsAndBlend = pack_flags_blend(fl, 1.0f - w);
        mA.domEditIdx = mB.domEditIdx;
    } else {
        mA.matIds = prevA | (idB << 16);
        mA.flagsAndBlend = pack_flags_blend(fl, w);
    }
}

void combine_mat(uint op, uint blend, float k, float a, float b, MatState mB,
                 inout MatState mA, inout bool aValid, inout float outD) {
    if (op == sdf_op_Replace) {
        outD = a;
        if (!aValid) return;
        float wRep = 0.0f;
        if ((mat_flags(mB) & 2u) != 0u) {
            wRep = (k <= 1e-5f) ? ((b <= 0.0f) ? 1.0f : 0.0f) : eval_mat_blend_weight(blend, 0.5f - 0.5f * b / k);
        }
        if (wRep > 0.0f) {
            blend_mat_pair_pt(mA, mB, wRep);
        }
        return;
    }

    if (!aValid) {
        outD = sdf_apply_operation(op, blend, a, b, k);
        if (op == sdf_op_Union || outD == b) {
            mA = mB;
            aValid = true;
        }
        return;
    }

    const float dNew = sdf_apply_operation(op, blend, a, b, k);
    outD = dNew;

    float w = 0.0f;
    const bool affB = (mat_flags(mB) & 2u) != 0u;
    if (op == sdf_op_Union) {
        w = (blend == sdf_blend_None || k <= 1e-5f || abs(a - b) >= k) ? ((b <= a) ? 1.0f : 0.0f) : eval_mat_blend_weight(blend, 0.5f + 0.5f * (a - b) / k);
    } else if (op == sdf_op_Difference && affB) {
        w = (blend == sdf_blend_None || k <= 1e-5f || abs(a + b) >= k) ? ((-b > a) ? 1.0f : 0.0f) : eval_mat_blend_weight(blend, 0.5f - 0.5f * (a + b) / k);
    } else if (op == sdf_op_Intersect && affB) {
        w = (blend == sdf_blend_None || k <= 1e-5f || abs(a - b) >= k) ? ((b > a) ? 1.0f : 0.0f) : eval_mat_blend_weight(blend, 0.5f - 0.5f * (a - b) / k);
    } else if (op == sdf_op_Inset && affB && k > 0.0f && (a + k) > max(a, -b)) {
        w = (blend == sdf_blend_None || abs(a + b) >= k) ? ((-b > a) ? 1.0f : 0.0f) : eval_mat_blend_weight(blend, 0.5f - 0.5f * (a + b) / max(k, 1e-5f));
    }

    if (w > 0.0f) {
        blend_mat_pair_pt(mA, mB, w);
    }
}

// --- Procedural Pattern Noise & Material Fetch ---
float hash31_pt(float3 p) {
    float3 q = frac(p * 0.1031f);
    q += dot(q, q.yzx + 33.33f);
    return frac((q.x + q.y) * q.z);
}
float value_noise3_pt(float3 x) {
    const float3 i = floor(x);
    const float3 f = frac(x);
    const float3 u = f * f * (3.0f - 2.0f * f);
    const float n000 = hash31_pt(i + float3(0,0,0));
    const float n100 = hash31_pt(i + float3(1,0,0));
    const float n010 = hash31_pt(i + float3(0,1,0));
    const float n110 = hash31_pt(i + float3(1,1,0));
    const float n001 = hash31_pt(i + float3(0,0,1));
    const float n101 = hash31_pt(i + float3(1,0,1));
    const float n011 = hash31_pt(i + float3(0,1,1));
    const float n111 = hash31_pt(i + float3(1,1,1));
    return lerp(lerp(lerp(n000, n100, u.x), lerp(n010, n110, u.x), u.y),
                lerp(lerp(n001, n101, u.x), lerp(n011, n111, u.x), u.y), u.z);
}
float fbm3_pt(float3 p, uint oct) {
    float v = 0.0f, a = 0.5f, na = 0.0f;
    [loop]
    for (uint i = 0u; i < clamp(oct, 1u, 5u); ++i) {
        v += a * value_noise3_pt(p); na += a;
        p = p * 2.03f + float3(17.1f, 31.7f, 11.3f); a *= 0.5f;
    }
    return v / max(na, 1e-4f);
}
float voronoi3_pt(float3 x) {
    const float3 n = floor(x), f = frac(x);
    float md = 8.0f;
    [loop]
    for (int k = -1; k <= 1; ++k)
    for (int j = -1; j <= 1; ++j)
    for (int i = -1; i <= 1; ++i) {
        const float3 g = float3(float(i), float(j), float(k)), c = n + g;
        const float3 o = float3(hash31_pt(c), hash31_pt(c + float3(13.7f,5.1f,2.3f)), hash31_pt(c + float3(7.9f,29.3f,19.1f)));
        const float3 r = g + o - f;
        md = min(md, dot(r, r));
    }
    return saturate(sqrt(md));
}
float eval_proc_pt(uint mode, float3 p, float detail, float warp) {
    if (warp > 1e-4f) {
        p += warp * float3(value_noise3_pt(p * 1.1f), value_noise3_pt(p * 1.1f + 19.3f), value_noise3_pt(p * 1.1f + 41.7f));
    }
    if (mode == lod_proc_noise_fbm) return fbm3_pt(p, uint(clamp(round(detail), 1.0f, 5.0f)));
    if (mode == lod_proc_checker) {
        const float3 fl = floor(p);
        return (uint(abs(fl.x) + abs(fl.y) + abs(fl.z)) & 1u) != 0u ? 1.0f : 0.0f;
    }
    if (mode == lod_proc_stripes) return smoothstep(clamp(0.15f * detail, 0.08f, 0.85f) - 0.06f, clamp(0.15f * detail, 0.08f, 0.85f) + 0.06f, frac(p.x + p.y * 0.35f));
    if (mode == lod_proc_voronoi) return pow(voronoi3_pt(p), clamp(detail * 0.45f, 0.3f, 2.5f));
    if (mode == lod_proc_wood) return 0.5f + 0.5f * sin((length(p.xz) + 0.65f * fbm3_pt(float3(p.x * 0.5f, p.y * 0.15f, p.z * 0.5f), 3u)) * 6.2831853f * max(detail * 0.5f, 1.0f));
    if (mode == lod_proc_marble) return saturate(0.5f + 0.5f * sin((p.x + p.y * 0.6f + 4.0f * fbm3_pt(p, uint(clamp(round(detail), 1.0f, 5.0f)))) * kPi));
    return 0.0f;
}

float3 eval_dom_local_pt(uint editIdx, float3 hitWorld) {
    if (editIdx >= gCfg.editCount) return hitWorld;
    const uint off = editIdx * 128u;
    const float4 lx = asfloat(gEdits.Load4(off + 16u));
    const float4 ly = asfloat(gEdits.Load4(off + 32u));
    const float4 lz = asfloat(gEdits.Load4(off + 48u));
    const float4 org = asfloat(gEdits.Load4(off + 64u));
    const float3 rel = hitWorld - org.xyz;
    return float3(dot(rel, lx.xyz), dot(rel, ly.xyz), dot(rel, lz.xyz)) / max(org.w, 1e-6f);
}

MaterialGPU resolve_mat_gpu(MatState mat) {
    const uint matCount = (gCfg.shadeFlags >> 16) & 0xffffu;
    if (matCount > 0u) {
        const uint idA = mat_id_a(mat);
        const uint idB = mat_id_b(mat);
        MaterialGPU a = gMaterials[min(idA, matCount - 1u)];
        const float bw = saturate(mat_blend(mat));
        if (bw > 1e-3f && idB < matCount && idB != idA) {
            const MaterialGPU b = gMaterials[idB];
            a.ior = lerp(a.ior, b.ior, bw);
            a.roughness = lerp(a.roughness, b.roughness, bw);
            a.metallic = lerp(a.metallic, b.metallic, bw);
            a.emission = lerp(a.emission, b.emission, bw);
            a.coat_weight = lerp(a.coat_weight, b.coat_weight, bw);
            a.coat_roughness = lerp(a.coat_roughness, b.coat_roughness, bw);
            a.sss_radius = lerp(a.sss_radius, b.sss_radius, bw);
            a.proc_scale = lerp(a.proc_scale, b.proc_scale, bw);
            a.proc_strength = lerp(a.proc_strength, b.proc_strength, bw);
            a.edge_wear = lerp(a.edge_wear, b.edge_wear, bw);
            a.cavity_strength = lerp(a.cavity_strength, b.cavity_strength, bw);
            a.sec_r = lerp(a.sec_r, b.sec_r, bw); a.sec_g = lerp(a.sec_g, b.sec_g, bw); a.sec_b = lerp(a.sec_b, b.sec_b, bw);
            a.tint_r = lerp(a.tint_r, b.tint_r, bw); a.tint_g = lerp(a.tint_g, b.tint_g, bw); a.tint_b = lerp(a.tint_b, b.tint_b, bw);
        }
        return a;
    }
    MaterialGPU gm = (MaterialGPU)0;
    gm.shader_type = lod_shader_standard_pbr;
    gm.ior = mat_ior(mat);
    gm.roughness = mat_rough(mat);
    gm.metallic = mat_metal(mat);
    gm.emission = mat_emit(mat);
    gm.tint_r = 0.85f; gm.tint_g = 0.96f; gm.tint_b = 0.98f;
    return gm;
}

// --- Per-Thread Conservative BVH Evaluator (Exact CSG + Safe Empty Space Skip Distance) ---
float box_point_dist(float3 p, EditQueryBox box) {
    const float3 q = max(max(box.lo - p, p - box.hi), float3(0.0f, 0.0f, 0.0f));
    return length(q);
}

bool group_overlaps_pt(LodGroupGPU g, EditQueryBox q) {
    if ((g.flags & 2u) != 0u) return true;
    return (g.loX <= q.hi.x && q.lo.x <= g.hiX &&
            g.loY <= q.hi.y && q.lo.y <= g.hiY &&
            g.loZ <= q.hi.z && q.lo.z <= g.hiZ);
}

bool group_kept_pt(uint gIdx, EditQueryBox q) {
    uint cur = gIdx;
    [loop]
    for (uint up = 0u; up < 8u && cur < gCfg.structCount; ++up) {
        const LodGroupGPU g = gGroups[cur];
        if (!group_overlaps_pt(g, q)) return false;
        if ((g.flags & 1u) == 0u) return true;
        cur = g.parent_idx;
    }
    return true;
}

void pix_bvh_collect(uint gi, ByteAddressBuffer bvhData, uint nodeCount, uint editCount,
                     uint indicesOffset, uint boundsOffset, StructuredBuffer<uint> e2s,
                     EditQueryBox query, float3 p, inout uint tokCount, inout float minSkipDist) {
    if (nodeCount == 0u || tokCount >= kTokPerThread) return;
    const uint sb = gi * kStackPerThread;
    const uint tb = gi * kTokPerThread;
    uint sp = 0u;
    sPixBvhStack[sb + (sp++)] = 0u;

    [loop]
    for (uint iter = 0u; iter < 512u && sp > 0u; ++iter) {
        const uint ni = sPixBvhStack[sb + (--sp)];
        if (ni >= nodeCount) continue;
        const uint off = 32u * ni;
        const EditQueryBox nbox = load_edit_box(bvhData, off);
        if (!edit_boxes_overlap(query, nbox)) {
            minSkipDist = min(minSkipDist, box_point_dist(p, nbox));
            continue;
        }
        const uint2 link = bvhData.Load2(off + 24u);
        const uint first = link.x & 0x7fffffffu;
        if ((link.x & 0x80000000u) != 0u) {
            const uint cnt = link.y;
            for (uint k = 0u; k < cnt; ++k) {
                const uint eid = bvhData.Load(indicesOffset + 4u * (first + k));
                if (eid < editCount) {
                    const EditQueryBox eb = load_edit_box(bvhData, boundsOffset + 24u * eid);
                    if (edit_boxes_overlap(query, eb)) {
                        if (tokCount < kTokPerThread) {
                            sPixTok[tb + (tokCount++)] = (e2s[eid] << 2) | 1u;
                        }
                    } else {
                        minSkipDist = min(minSkipDist, box_point_dist(p, eb));
                    }
                }
            }
        } else if (sp + 2u <= kStackPerThread) {
            sPixBvhStack[sb + (sp++)] = first + 1u;
            sPixBvhStack[sb + (sp++)] = first;
        }
    }
}

uint collect_scene_tokens_at(uint gi, float3 p, float queryPad, out float outSafeStep) {
    outSafeStep = 1.0e20f;
    if (gCfg.instCount == 0u || gCfg.editCount == 0u) return 0u;

    const float pad = max(queryPad, gCfg.maxChainK + 0.15f);
    EditQueryBox q;
    q.lo = p - float3(pad, pad, pad);
    q.hi = p + float3(pad, pad, pad);

    const uint tb = gi * kTokPerThread;
    uint nEdits = 0u;
    pix_bvh_collect(gi, gBvhData, gCfg.bvhNodeCount, gCfg.editCount,
                    gCfg.bvhIndicesOffset, gCfg.bvhBoundsOffset, gEditToSeq, q, p, nEdits, outSafeStep);
    for (uint u = 0u; u < gCfg.unindexedCount && nEdits < kTokPerThread; ++u) {
        sPixTok[tb + (nEdits++)] = (gUnindexedSeqs[u] << 2) | 1u;
    }
    if (gCfg.tailBvhNodeCount > 0u) {
        pix_bvh_collect(gi, gTailBvhData, gCfg.tailBvhNodeCount, gCfg.tailBvhEditCount,
                        gCfg.tailBvhIndicesOffset, gCfg.tailBvhBoundsOffset, gTailEditToSeq, q, p, nEdits, outSafeStep);
    }

    if (nEdits == 0u && gCfg.intersectCount == 0u && gCfg.structCount == 0u) {
        return 0u;
    }

    uint tokCount = nEdits;
    for (uint gIdx = 0u; gIdx < gCfg.structCount && tokCount + 2u <= kTokPerThread; ++gIdx) {
        const LodGroupGPU g = gGroups[gIdx];
        if (group_overlaps_pt(g, q)) {
            sPixTok[tb + (tokCount++)] = (g.begin_seq << 2) | 0u;
            sPixTok[tb + (tokCount++)] = (g.end_seq << 2) | 2u;
        } else if ((g.flags & 1u) != 0u && group_kept_pt(g.parent_idx, q)) {
            sPixTok[tb + (tokCount++)] = (g.begin_seq << 2) | 3u;
        } else if ((g.flags & 4u) != 0u && group_kept_pt(g.parent_idx, q)) {
            sPixTok[tb + (tokCount++)] = (g.begin_seq << 2) | 0u;
            sPixTok[tb + (tokCount++)] = (g.end_seq << 2) | 2u;
        }
    }

    for (uint iIdx = 0u; iIdx < gCfg.intersectCount && tokCount < kTokPerThread; ++iIdx) {
        const uint2 iq = gIntersectSeqs[iIdx];
        const uint targetTok = (iq.x << 2) | 1u;
        bool has = false;
        for (uint e = 0u; e < nEdits; ++e) {
            if (sPixTok[tb + e] == targetTok) { has = true; break; }
        }
        if (!has && group_kept_pt(iq.y, q)) {
            sPixTok[tb + (tokCount++)] = (iq.x << 2) | 3u;
        }
    }

    [loop]
    for (uint s = 1u; s < tokCount; ++s) {
        const uint key = sPixTok[tb + s];
        uint j = s;
        while (j > 0u && sPixTok[tb + j - 1u] > key) {
            sPixTok[tb + j] = sPixTok[tb + j - 1u];
            --j;
        }
        sPixTok[tb + j] = key;
    }
    return tokCount;
}

float eval_collected_tokens(uint gi, uint tokCount, float3 p, bool needMat, out MatState outMat) {
    outMat = default_mat_state();
    if (tokCount == 0u) return 1.0e20f;

    const uint tb = gi * kTokPerThread;
    float field[16];
    bool valid[16];
    MatState mats[16];
    field[0] = 1.0e20f;
    valid[0] = false;
    mats[0] = default_mat_state();
    int depth = 0;

    [loop]
    for (uint ti = 0u; ti < tokCount; ++ti) {
        const uint tok = sPixTok[tb + ti];
        const uint kind = tok & 3u;
        const uint seq = tok >> 2;
        if (kind == 0u) {
            if (depth + 1 < 16) {
                ++depth;
                field[depth] = 1.0e20f;
                valid[depth] = false;
                mats[depth] = default_mat_state();
            }
        } else if (kind == 1u) {
            const uint editIdx = gInstructions.Load(seq * 20u + 4u);
            const uint4 hdr = gEdits.Load4(editIdx * 128u);
            MatState mB;
            const float dB = eval_edit_world_p(editIdx, p, needMat, mB);
            if (needMat) {
                float dOut = field[depth];
                combine_mat(hdr.y, hdr.z, asfloat(hdr.w), field[depth], dB, mB, mats[depth], valid[depth], dOut);
                field[depth] = dOut;
            } else {
                if (hdr.y != sdf_op_Replace) {
                    if (!valid[depth]) {
                        field[depth] = sdf_apply_operation(hdr.y, hdr.z, field[depth], dB, asfloat(hdr.w));
                        if (hdr.y == sdf_op_Union || field[depth] == dB) valid[depth] = true;
                    } else {
                        field[depth] = sdf_apply_operation(hdr.y, hdr.z, field[depth], dB, asfloat(hdr.w));
                    }
                }
            }
        } else if (kind == 3u) {
            const uint op = gInstructions.Load(seq * 20u + 8u);
            if (op == sdf_op_Intersect) {
                field[depth] = 1.0e20f;
                mats[depth] = default_mat_state();
                valid[depth] = false;
            }
        } else {
            if (depth > 0) {
                const uint instAddr = seq * 20u;
                const uint op = gInstructions.Load(instAddr + 8u);
                const uint blend = gInstructions.Load(instAddr + 12u);
                const float k = asfloat(gInstructions.Load(instAddr + 16u));
                const float dChild = field[depth];
                const bool chValid = valid[depth];
                const MatState mChild = mats[depth];
                --depth;
                if (chValid) {
                    if (needMat) {
                        float dOut = field[depth];
                        combine_mat(op, blend, k, field[depth], dChild, mChild, mats[depth], valid[depth], dOut);
                        field[depth] = dOut;
                    } else if (op != sdf_op_Replace) {
                        field[depth] = sdf_apply_operation(op, blend, field[depth], dChild, k);
                        if (!valid[depth] && (op == sdf_op_Union || field[depth] == dChild)) valid[depth] = true;
                    }
                }
            }
        }
    }

    if (needMat) outMat = mats[0];
    return valid[0] ? field[0] : 1.0e20f;
}

float3 compute_normal_from_tokens(uint gi, uint tokCount, float3 p, float eps) {
    MatState dm;
    const float2 k = float2(1.0f, -1.0f);
    const float3 d = normalize(
        k.xyy * eval_collected_tokens(gi, tokCount, p + k.xyy * eps, false, dm) +
        k.yyx * eval_collected_tokens(gi, tokCount, p + k.yyx * eps, false, dm) +
        k.yxy * eval_collected_tokens(gi, tokCount, p + k.yxy * eps, false, dm) +
        k.xxx * eval_collected_tokens(gi, tokCount, p + k.xxx * eps, false, dm));
    return d;
}

bool ray_box_intersect(float3 ro, float3 invD, EditQueryBox box, float minT, float maxT, out float t0, out float t1) {
    const float3 tmin = (box.lo - ro) * invD;
    const float3 tmax = (box.hi - ro) * invD;
    const float3 s0 = min(tmin, tmax);
    const float3 s1 = max(tmin, tmax);
    t0 = max(max(s0.x, s0.y), max(s0.z, minT));
    t1 = min(min(s1.x, s1.y), min(s1.z, maxT));
    return t1 >= t0;
}

bool trace_bvh_ray(uint gi, float3 ro, float3 rd, float minT, float maxT, float signMul, bool anyHitOnly,
                   out float outT, out float3 outP, out float3 outN, out MatState outMat, out uint outTokCount) {
    outT = maxT;
    outP = ro;
    outN = -rd;
    outMat = default_mat_state();
    outTokCount = 0u;
    if (gCfg.bvhNodeCount == 0u && gCfg.unindexedCount == 0u) return false;

    float tStart = minT;
    float tEnd = maxT;
    if (gCfg.bvhNodeCount > 0u && gCfg.unindexedCount == 0u && gCfg.tailBvhNodeCount == 0u) {
        EditQueryBox rootB = load_edit_box(gBvhData, 0u);
        const float padR = gCfg.maxChainK + 1.5f;
        rootB.lo -= float3(padR, padR, padR);
        rootB.hi += float3(padR, padR, padR);
        const float3 invD = 1.0f / select(abs(rd) > 1e-6f, rd, float3(1e-6f, 1e-6f, 1e-6f));
        if (!ray_box_intersect(ro, invD, rootB, minT, maxT, tStart, tEnd)) return false;
    }

    float t = tStart;
    [loop]
    for (uint st = 0u; st < 88u && t <= tEnd; ++st) {
        const float3 p = ro + rd * t;
        MatState dm;
        float safeSkip = 1.0e20f;
        const float qPad = clamp(max(0.45f, t * 0.015f), 0.45f, 3.0f);
        const uint tc = collect_scene_tokens_at(gi, p, qPad, safeSkip);
        const float dRaw = eval_collected_tokens(gi, tc, p, false, dm);
        const float d = dRaw * signMul;

        if (d < 0.006f) {
            if (anyHitOnly) {
                outT = t;
                return true;
            }
            float lo = max(tStart, t - max(qPad * 0.65f, 0.08f));
            float hi = t;
            [loop]
            for (uint bi = 0u; bi < 4u; ++bi) {
                const float mid = 0.5f * (lo + hi);
                const float dmB = eval_collected_tokens(gi, tc, ro + rd * mid, false, dm) * signMul;
                if (dmB < 0.0f) hi = mid;
                else lo = mid;
            }
            outT = 0.5f * (lo + hi);
            outP = ro + rd * outT;
            const float eps = max(0.005f, outT * 0.0008f);
            outN = compute_normal_from_tokens(gi, tc, outP, eps) * signMul;
            eval_collected_tokens(gi, tc, outP, true, outMat);
            outTokCount = tc;
            return true;
        }
        float stepD = min(d * 0.88f, max(safeSkip * 0.85f, qPad * 0.65f));
        t += max(stepD, 0.012f);
    }
    return false;
}

// --- Environment & Physical Sky / HDRI ---
float env_up_comp(float3 v) {
    return ((gEnv.flags & 32u) != 0u) ? v.y : v.z;
}

float3 env_up_axis() {
    return ((gEnv.flags & 32u) != 0u) ? float3(0.0f, 1.0f, 0.0f) : float3(0.0f, 0.0f, 1.0f);
}

float3 sample_env(float3 dir) {
    const float3 d = normalize(dir);
    const bool yUp = (gEnv.flags & 32u) != 0u;
    const float dUp = yUp ? d.y : d.z;
    if (gEnv.envMode == 1u && (gEnv.flags & 4u) != 0u) {
        const float phi = (yUp ? atan2(d.z, d.x) : atan2(d.y, d.x)) + gEnv.iblRotationRad;
        const float u = frac(phi * (0.5f / kPi));
        const float v = acos(clamp(dUp, -1.0f, 1.0f)) / kPi;
        return gEnvIbl.SampleLevel(gLinearWrap, float2(u, v), 0).rgb * gEnv.iblIntensity;
    }
    if (gEnv.envMode == 2u) {
        const float horiz = smoothstep(-0.05f, 0.05f, dUp);
        const float3 gnd = float3(0.05f, 0.055f, 0.07f);
        const float3 sky = lerp(float3(gEnv.skyHorizonR, gEnv.skyHorizonG, gEnv.skyHorizonB) * 0.55f,
                                float3(gEnv.skyZenithR, gEnv.skyZenithG, gEnv.skyZenithB) * 0.85f, saturate(dUp));
        float3 col = lerp(gnd, sky, horiz) * gEnv.skyIntensity;
        const float topBox = smoothstep(0.58f, 0.68f, dUp) * smoothstep(0.60f, 0.12f, abs(d.x));
        col += topBox * float3(1.8f, 1.9f, 2.1f) * gEnv.skyIntensity;
        return col;
    }
    // Procedural Sky + Solar Disc
    const float3 sunDir = normalize(float3(gEnv.sunDirX, gEnv.sunDirY, gEnv.sunDirZ));
    const float3 zenith = float3(gEnv.skyZenithR, gEnv.skyZenithG, gEnv.skyZenithB);
    const float3 horizon = float3(gEnv.skyHorizonR, gEnv.skyHorizonG, gEnv.skyHorizonB);
    const float upMix = pow(saturate(dUp), 0.55f);
    float3 sky = (dUp >= 0.0f) ? lerp(horizon, zenith, upMix) : lerp(horizon * 0.45f, float3(0.06f, 0.07f, 0.09f), saturate(-dUp * 2.0f));
    sky *= gEnv.skyIntensity;
    const float cosA = dot(d, sunDir);
    if (cosA >= gEnv.sunCosHalfAngle) {
        sky += float3(gEnv.sunColorR, gEnv.sunColorG, gEnv.sunColorB) * (gEnv.sunIntensity * 4.5f);
    } else if (cosA > 0.85f) {
        sky += float3(gEnv.sunColorR, gEnv.sunColorG, gEnv.sunColorB) * (pow(saturate((cosA - 0.85f) / 0.15f), 8.0f) * gEnv.sunIntensity * 0.8f);
    }
    return sky;
}

float3 sample_env_bg(float3 dir) {
    const float3 d = normalize(dir);
    float3 c = sample_env(d);
    if (gEnv.envMode == 1u && (gEnv.flags & 4u) != 0u) {
        // Compress blinding HDRI solar peaks on primary backdrop without dimming specular/GI
        const float peak = max(c.r, max(c.g, c.b));
        if (peak > 1.85f) {
            c *= (1.85f + log2(1.0f + (peak - 1.85f)) * 0.55f) / max(peak, 1e-4f);
        }
    }
    if ((gEnv.flags & 2u) != 0u) {
        const float dUp = env_up_comp(d);
        if (dUp < 0.06f) {
            const float3 gAlb = srgb_to_linear(float3(gEnv.groundAlbedoR, gEnv.groundAlbedoG, gEnv.groundAlbedoB));
            const float3 gStudio = gAlb * 0.45f + float3(0.04f, 0.045f, 0.055f);
            const float belowT = smoothstep(0.06f, -0.14f, dUp);
            c = lerp(c, gStudio, belowT * 0.88f);
        }
    }
    return c;
}

// --- Sampling helpers ---
void make_onb(float3 n, out float3 t, out float3 b) {
    const float3 up = (abs(n.z) < 0.999f) ? float3(0.0f, 0.0f, 1.0f) : float3(1.0f, 0.0f, 0.0f);
    t = normalize(cross(up, n));
    b = cross(n, t);
}

float3 sample_cosine_hemisphere(float2 u, float3 n) {
    const float r = sqrt(u.x);
    const float phi = 2.0f * kPi * u.y;
    const float x = r * cos(phi);
    const float y = r * sin(phi);
    const float z = sqrt(max(0.0f, 1.0f - u.x));
    float3 t, b;
    make_onb(n, t, b);
    return normalize(t * x + b * y + n * z);
}

float3 sample_ggx_half(float2 u, float3 n, float alpha) {
    const float a2 = alpha * alpha;
    const float phi = 2.0f * kPi * u.x;
    const float cosTheta = sqrt(max(0.0f, (1.0f - u.y) / (1.0f + (a2 - 1.0f) * u.y)));
    const float sinTheta = sqrt(max(0.0f, 1.0f - cosTheta * cosTheta));
    float3 t, b;
    make_onb(n, t, b);
    return normalize(t * (cos(phi) * sinTheta) + b * (sin(phi) * sinTheta) + n * cosTheta);
}

void resolve_surface_props(float3 p, inout float3 N, MatState mat, MaterialGPU gm,
                           out float3 baseCol, out float rough, out float metal, out float emit, out float ior) {
    const uint matCount = (gCfg.shadeFlags >> 16) & 0xffffu;
    const bool hasMatTable = (matCount > 0u);
    baseCol = mat.rgb;
    if (hasMatTable && ((gm.flags & lod_mflag_albedo_override) != 0u || gm.albedo_override > 0.001f)) {
        const float3 ov = srgb_to_linear(float3(gm.albedo_r, gm.albedo_g, gm.albedo_b));
        baseCol = lerp(baseCol, ov, saturate(gm.albedo_override > 0.001f ? gm.albedo_override : 1.0f));
    }
    rough = clamp(hasMatTable ? lerp(mat_rough(mat), gm.roughness, 0.85f) : mat_rough(mat), 0.01f, 1.0f);
    if (hasMatTable && gm.roughness <= 0.055f) rough = clamp(gm.roughness, 0.01f, 1.0f);
    metal = saturate(hasMatTable ? max(mat_metal(mat), gm.metallic) : mat_metal(mat));
    emit  = max(0.0f, hasMatTable ? max(mat_emit(mat), gm.emission) : mat_emit(mat));
    ior   = max(1.01f, hasMatTable ? gm.ior : mat_ior(mat));

    if (hasMatTable && gm.proc_mode != lod_proc_none && gm.proc_strength > 1e-4f) {
        const float3 srcP = ((gm.flags & lod_mflag_triplanar) != 0u) ? p : eval_dom_local_pt(mat.domEditIdx, p);
        const float3 pp = srcP * max(gm.proc_scale, 0.002f) + float3(gm.proc_offset_x, gm.proc_offset_y, gm.proc_offset_z);
        const float pat = eval_proc_pt(gm.proc_mode, pp, gm.proc_detail, gm.proc_warp);
        const float ps = saturate(gm.proc_strength);
        if ((gm.flags & lod_mflag_dual_color) != 0u) {
            baseCol = lerp(baseCol, srgb_to_linear(float3(gm.sec_r, gm.sec_g, gm.sec_b)), pat * ps);
        } else {
            baseCol *= lerp(1.0f - 0.55f * ps, 1.0f + 0.45f * ps, pat);
        }
        rough = clamp(rough + gm.sec_rough_delta * pat * ps, 0.01f, 1.0f);
        if ((gm.flags & lod_mflag_bump) != 0u && gm.bump_strength > 1e-3f) {
            const float epsB = 0.035f;
            float3 gB = float3(0, 0, 0);
            [loop]
            for (uint ax = 0u; ax < 3u; ++ax) {
                float3 dp = pp;
                if (ax == 0u) dp.x += epsB; else if (ax == 1u) dp.y += epsB; else dp.z += epsB;
                const float pv = eval_proc_pt(gm.proc_mode, dp, gm.proc_detail, gm.proc_warp) - pat;
                if (ax == 0u) gB.x = pv; else if (ax == 1u) gB.y = pv; else gB.z = pv;
            }
            const float3 tanP = (gB / epsB) - N * dot(gB / epsB, N);
            N = normalize(N - tanP * (gm.bump_strength * 0.22f));
        }
    }
}

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID, uint gi : SV_GroupIndex) {
    const uint px = dtid.x;
    const uint py = dtid.y;
    if (px >= gCfg.frame.width || py >= gCfg.frame.height) return;

    const float3 camEye = float3(gCfg.frame.eyeX, gCfg.frame.eyeY, gCfg.frame.eyeZ);
    const float3 camRight = float3(gCfg.frame.rightX, gCfg.frame.rightY, gCfg.frame.rightZ);
    const float3 camUp = float3(gCfg.frame.upX, gCfg.frame.upY, gCfg.frame.upZ);
    const float3 camForward = float3(gCfg.frame.forwardX, gCfg.frame.forwardY, gCfg.frame.forwardZ);

    uint rng = pcg_hash(px + 1973u * py + 9277u * (gEnv.sampleIndex + 1u));

    const float2 jit = (gEnv.sampleIndex > 0u || gEnv.apertureMm > 1e-4f) ? (rand02(rng) - 0.5f) : float2(0.0f, 0.0f);
    const float nx = 2.0f * (float(px) + 0.5f + jit.x) / float(gCfg.frame.width) - 1.0f;
    const float ny = 1.0f - 2.0f * (float(py) + 0.5f + jit.y) / float(gCfg.frame.height);

    float3 ro = camEye;
    float3 rd = camForward;
    if (gCfg.frame.orthoMode != 0u) {
        ro = mad(camRight, nx * gCfg.frame.projScaleX, mad(camUp, ny * gCfg.frame.projScaleY, camEye));
    } else {
        rd = normalize(mad(camRight, nx * gCfg.frame.projScaleX, mad(camUp, ny * gCfg.frame.projScaleY, camForward)));
        if (gEnv.apertureMm > 1e-4f) {
            const float2 r2 = rand02(rng);
            const float rLen = sqrt(r2.x) * gEnv.apertureMm;
            const float ang = 2.0f * kPi * r2.y;
            const float3 focusPt = ro + rd * max(gEnv.focusDistMm, 5.0f);
            ro += (camRight * cos(ang) + camUp * sin(ang)) * rLen;
            rd = normalize(focusPt - ro);
        }
    }

    float3 radiance = float3(0.0f, 0.0f, 0.0f);
    float3 throughput = float3(1.0f, 1.0f, 1.0f);
    float3 auxAlbedo = float3(0.0f, 0.0f, 0.0f);
    float3 auxNormal = float3(0.0f, 0.0f, 1.0f);
    bool auxWritten = false;

    const float3 sunDir = normalize(float3(gEnv.sunDirX, gEnv.sunDirY, gEnv.sunDirZ));
    const float3 sunCol = float3(gEnv.sunColorR, gEnv.sunColorG, gEnv.sunColorB) * gEnv.sunIntensity;
    const bool hasGround = (gEnv.flags & 2u) != 0u;
    const uint maxBounces = clamp(gEnv.maxBounces, 1u, 6u);

    // Unified single-call-site ray loop (handles primary, secondary, interior Glass & NEE sun shadow!)
    bool isShadow = false;
    bool inGlass = false;
    float glassIor = 1.5f;
    float3 glassSigma = float3(0.02f, 0.02f, 0.02f);
    float3 savedRo = ro;
    float3 savedRd = rd;
    float3 savedThroughput = throughput;
    float3 pendingDirect = float3(0.0f, 0.0f, 0.0f);
    uint bounceCount = 0u;

    [loop]
    for (uint step = 0u; step < 24u; ++step) {
        float tHit = 1.0e20f;
        float3 hitP = float3(0, 0, 0);
        float3 hitN = float3(0, 0, 1);
        MatState mat = default_mat_state();
        uint hitTokCount = 0u;

        const float maxDist = isShadow ? 800.0f : (inGlass ? 250.0f : 1200.0f);
        const float minDist = isShadow ? 0.02f : 0.0f;
        const float signMul = inGlass ? -1.0f : 1.0f;
        const bool hitGeom = trace_bvh_ray(gi, ro, rd, minDist, maxDist, signMul, isShadow,
                                           tHit, hitP, hitN, mat, hitTokCount);

        if (isShadow) {
            if (!hitGeom) {
                radiance += pendingDirect;
            }
            isShadow = false;
            ro = savedRo;
            rd = savedRd;
            throughput = savedThroughput;
            ++bounceCount;
            if (bounceCount >= maxBounces) break;
            continue;
        }

        if (inGlass) {
            if (hitGeom) {
                throughput *= exp(-glassSigma * tHit);
                const float3 outN = (dot(hitN, rd) < 0.0f) ? hitN : -hitN;
                const float3 refrOut = refract(rd, outN, glassIor);
                if (dot(refrOut, refrOut) > 1e-4f) {
                    inGlass = false;
                    ro = hitP - outN * 0.05f;
                    rd = normalize(refrOut);
                } else {
                    ro = hitP + outN * 0.05f;
                    rd = reflect(rd, outN);
                }
            } else {
                inGlass = false;
                radiance += throughput * sample_env(rd);
                break;
            }
            continue;
        }

        // Studio Infinite Ground Plane at worldUp == gEnv.groundZ (one-sided from above + soft horizon rolloff)
        bool hitGround = false;
        float groundEdgeFade = 1.0f;
        const float roUp = env_up_comp(ro);
        const float rdUp = env_up_comp(rd);
        const float kMaxGroundDist = 650.0f;
        if (hasGround && roUp > (gEnv.groundZ + 0.02f) && rdUp < -1e-4f) {
            const float tG = (gEnv.groundZ - roUp) / rdUp;
            if (tG > 0.02f && tG <= kMaxGroundDist && (!hitGeom || tG < tHit)) {
                hitGround = true;
                tHit = tG;
                hitP = ro + rd * tG;
                hitN = env_up_axis();
                if (bounceCount == 0u) {
                    groundEdgeFade = saturate(smoothstep(0.014f, 0.14f, -rdUp) * (1.0f - smoothstep(180.0f, kMaxGroundDist, tG)));
                }
            }
        }

        if (!hitGeom && !hitGround) {
            const float3 envC = (bounceCount == 0u) ? sample_env_bg(rd) : sample_env(rd);
            radiance += throughput * envC;
            if (!auxWritten) {
                auxAlbedo = saturate(envC);
                auxNormal = -rd;
                auxWritten = true;
            }
            break;
        }

        if (hitGround) {
            const float3 gAlb = srgb_to_linear(float3(gEnv.groundAlbedoR, gEnv.groundAlbedoG, gEnv.groundAlbedoB));
            const float gRough = clamp(gEnv.groundRough, 0.05f, 1.0f);
            if (groundEdgeFade < 1.0f) {
                radiance += throughput * (1.0f - groundEdgeFade) * sample_env_bg(rd);
                throughput *= groundEdgeFade;
            }
            if (!auxWritten) {
                auxAlbedo = gAlb;
                auxNormal = hitN;
                auxWritten = true;
            }

            float3 nextRd;
            if (gRough < 0.35f && rand01(rng) < (1.0f - gRough)) {
                const float3 H = sample_ggx_half(rand02(rng), hitN, max(0.02f, gRough * gRough));
                nextRd = reflect(rd, H);
                if (dot(nextRd, hitN) <= 0.0f) nextRd = sample_cosine_hemisphere(rand02(rng), hitN);
            } else {
                nextRd = sample_cosine_hemisphere(rand02(rng), hitN);
            }
            const float3 nextRo = hitP + hitN * 0.04f;
            const float3 nextTp = min(throughput * gAlb * gEnv.bounceGi, float3(10.0f, 10.0f, 10.0f));

            float3 sT, sB; make_onb(sunDir, sT, sB);
            const float2 rS = rand02(rng);
            const float rAng = sqrt(rS.x) * sqrt(max(0.0f, 1.0f - gEnv.sunCosHalfAngle * gEnv.sunCosHalfAngle));
            const float phiS = 2.0f * kPi * rS.y;
            const float3 lDir = normalize(sunDir + (sT * cos(phiS) + sB * sin(phiS)) * rAng);
            const float lDirUp = env_up_comp(lDir);
            if (lDirUp > 0.0f && gEnv.sunIntensity > 1e-3f) {
                pendingDirect = throughput * gAlb * sunCol * (lDirUp / kPi);
                savedRo = nextRo;
                savedRd = nextRd;
                savedThroughput = nextTp;
                isShadow = true;
                ro = nextRo;
                rd = lDir;
                continue;
            }
            ro = nextRo;
            rd = nextRd;
            throughput = nextTp;
            ++bounceCount;
            if (bounceCount >= maxBounces) break;
            continue;
        }

        // Geometric surface hit
        if (dot(hitN, rd) > 0.0f) hitN = -hitN;
        const MaterialGPU gm = resolve_mat_gpu(mat);
        float3 baseCol; float rough; float metal; float emit; float ior;
        resolve_surface_props(hitP, hitN, mat, gm, baseCol, rough, metal, emit, ior);

        if (!auxWritten) {
            auxAlbedo = saturate(baseCol);
            auxNormal = hitN;
            auxWritten = true;
        }

        if (emit > 1e-4f || gm.shader_type == lod_shader_emissive) {
            radiance += throughput * baseCol * max(emit, 0.0f) * (gm.shader_type == lod_shader_emissive ? 2.2f : 1.5f);
        }

        // Glass Fresnel + Interior Beer-Lambert on next iteration
        if (gm.shader_type == lod_shader_glass) {
            const float f0r = (ior - 1.0f) / (ior + 1.0f);
            const float f0 = f0r * f0r;
            const float cosI = saturate(dot(-rd, hitN));
            const float fres = f0 + (1.0f - f0) * pow(1.0f - cosI, 5.0f);
            const float3 tint = srgb_to_linear(float3(gm.tint_r, gm.tint_g, gm.tint_b));
            const float blurA = clamp(gm.coat_roughness, 0.0f, 0.45f);
            const float3 mN = (blurA > 0.02f) ? sample_ggx_half(rand02(rng), hitN, blurA * blurA) : hitN;

            if (rand01(rng) < fres) {
                ro = hitP + hitN * 0.04f;
                rd = reflect(rd, mN);
                if (dot(rd, hitN) <= 0.0f) rd = reflect(rd, hitN);
            } else {
                const float3 refrIn = refract(rd, mN, 1.0f / ior);
                const float3 rIn = (dot(refrIn, refrIn) > 1e-4f) ? normalize(refrIn) : reflect(rd, hitN);
                inGlass = true;
                glassIor = ior;
                glassSigma = max(float3(0.01f, 0.01f, 0.01f), (1.0f - lerp(baseCol, tint, 0.7f)) * 0.14f);
                ro = hitP - hitN * 0.05f;
                rd = rIn;
            }
            continue;
        }

        // Subsurface near-surface volumetric backscatter using collected tokens (0 extra BVH!)
        if (gm.shader_type == lod_shader_subsurface && gm.sss_radius > 0.05f && hitTokCount > 0u) {
            const float stepSSS = min(gm.sss_radius * (-log(max(0.05f, rand01(rng)))), 1.6f);
            const float3 scatterP = hitP - hitN * max(0.15f, stepSSS);
            MatState sm;
            const float dIn = eval_collected_tokens(gi, hitTokCount, scatterP, false, sm);
            const float3 sssTint = srgb_to_linear(float3(gm.tint_r, gm.tint_g, gm.tint_b));
            if (dIn < 0.0f) {
                const float3 envB = sample_env(sunDir) * (0.25f + 0.75f * saturate(dot(-sunDir, hitN)));
                const float trans = exp(-abs(dIn) / max(gm.sss_radius, 0.2f));
                radiance += throughput * (baseCol * sssTint) * envB * trans * 0.85f;
            }
        }

        // Choose next bounce direction & throughput
        const float f0r = (ior - 1.0f) / (ior + 1.0f);
        const float3 F0 = lerp(float3(f0r * f0r, f0r * f0r, f0r * f0r), baseCol, metal);
        const float NoV = saturate(dot(-rd, hitN));
        const float specProb = clamp(lerp(dot(F0, float3(0.33f, 0.33f, 0.34f)) +
                                           (1.0f - dot(F0, float3(0.33f, 0.33f, 0.34f))) * pow(1.0f - NoV, 5.0f),
                                           1.0f, metal), 0.08f, 0.96f);
        const float coatProb = (gm.shader_type == lod_shader_clearcoat) ? clamp(gm.coat_weight * 0.35f, 0.0f, 0.45f) : 0.0f;

        const float3 nextRo = hitP + hitN * 0.04f;
        float3 nextRd;
        float3 nextTp = throughput;
        const float uSel = rand01(rng);
        if (uSel < coatProb) {
            const float ca = clamp(gm.coat_roughness * gm.coat_roughness, 0.0004f, 0.36f);
            const float3 H = sample_ggx_half(rand02(rng), hitN, ca);
            nextRd = reflect(rd, H);
            if (dot(nextRd, hitN) <= 0.0f) nextRd = hitN;
            nextTp *= float3(0.95f, 0.95f, 0.95f) * gEnv.bounceGi;
        } else if (uSel < coatProb + specProb * (1.0f - coatProb)) {
            const float3 H = sample_ggx_half(rand02(rng), hitN, max(0.0008f, rough * rough));
            const float3 V = -rd;
            nextRd = reflect(rd, H);
            if (dot(nextRd, hitN) <= 0.0f) nextRd = hitN;
            const float3 F = F0 + (1.0f - F0) * pow(saturate(1.0f - max(dot(V, H), 0.0f)), 5.0f);
            nextTp *= (F / max(specProb, 0.08f)) * gEnv.bounceGi;
        } else {
            nextRd = sample_cosine_hemisphere(rand02(rng), hitN);
            nextTp *= ((baseCol * (1.0f - metal)) / max(1.0f - specProb, 0.08f)) * gEnv.bounceGi;
        }
        nextTp = min(nextTp, float3(10.0f, 10.0f, 10.0f));

        // Direct solar NEE shadow via unified ray loop
        float3 sT, sB; make_onb(sunDir, sT, sB);
        const float2 rS = rand02(rng);
        const float rAng = sqrt(rS.x) * sqrt(max(0.0f, 1.0f - gEnv.sunCosHalfAngle * gEnv.sunCosHalfAngle));
        const float phiS = 2.0f * kPi * rS.y;
        const float3 lDir = normalize(sunDir + (sT * cos(phiS) + sB * sin(phiS)) * rAng);
        const float NoL = max(dot(hitN, lDir), 0.0f);
        const float sunUpDir = env_up_comp(lDir);
        const float hitPUp = env_up_comp(hitP);
        const bool blockedByGroundPlane = hasGround && (hitPUp >= gEnv.groundZ - 0.02f && sunUpDir <= 0.0f);
        if (NoL > 0.0f && gEnv.sunIntensity > 1e-3f && !blockedByGroundPlane) {
            const float3 V = -rd;
            const float3 H = normalize(V + lDir);
            const float NoH = max(dot(hitN, H), 0.0f);
            const float VoH = max(dot(V, H), 0.0f);
            const float a = max(rough * rough, 0.0004f);
            const float a2 = a * a;
            const float den = NoH * NoH * (a2 - 1.0f) + 1.0f;
            const float D = a2 / max(kPi * den * den, 1e-6f);
            const float kG = ((rough + 1.0f) * (rough + 1.0f)) * 0.125f;
            const float NoV2 = max(NoV, 1e-3f);
            const float G = (NoV2 / (NoV2 * (1.0f - kG) + kG)) * (NoL / (NoL * (1.0f - kG) + kG));
            const float3 F = F0 + (1.0f - F0) * pow(saturate(1.0f - VoH), 5.0f);
            const float3 spec = (D * G * F) / max(4.0f * NoV2 * NoL, 1e-4f);
            const float3 diff = ((1.0f - F) * (1.0f - metal)) * baseCol / kPi;
            pendingDirect = throughput * (diff + spec) * sunCol * NoL;

            savedRo = nextRo;
            savedRd = nextRd;
            savedThroughput = nextTp;
            isShadow = true;
            ro = nextRo;
            rd = lDir;
            continue;
        }

        ro = nextRo;
        rd = nextRd;
        throughput = nextTp;
        ++bounceCount;
        if (bounceCount >= maxBounces) break;
    }

    radiance = min(radiance, float3(32.0f, 32.0f, 32.0f));

    float3 outAccum = radiance;
    if (gEnv.sampleIndex > 0u) {
        const float3 prev = gHdrAccumPrev.Load(int3(px, py, 0)).rgb;
        const float nPrev = float(gEnv.sampleIndex);
        outAccum = (prev * nPrev + radiance) / (nPrev + 1.0f);
    }
    gHdrAccumOut[uint2(px, py)] = float4(outAccum, 1.0f);
    if (gEnv.sampleIndex == 0u || (gEnv.flags & 16u) != 0u) {
        gAlbedoAuxOut[uint2(px, py)] = float4(auxAlbedo, 1.0f);
        gNormalAuxOut[uint2(px, py)] = float4(auxNormal, 1.0f);
    }
}
