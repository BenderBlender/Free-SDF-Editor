#include "brick_cache.hlsli"
#include "edit_bvh.hlsli"
#include "normals.hlsli"
#include "sdf_core.hlsli"
StructuredBuffer<float4> gContours : register(t20);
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
ByteAddressBuffer gCoarseLookup : register(t15);
StructuredBuffer<uint> gHashTable : register(t16);
StructuredBuffer<BrickMetaGPU> gBrickMeta : register(t17);
Texture3D<float> gAtlas : register(t18);
StructuredBuffer<MaterialGPU> gMaterials : register(t19);
SamplerState gLinearClamp : register(s0);

RWTexture2D<unorm float4> gFrameOut : register(u0);

ConstantBuffer<LodShadeConstants> gCfg : register(b0);

static const uint kTileTokenCap = 1024u;
static const uint kPixTokenCap = 68u;
static const uint kPixStackCap = 40u;

groupshared uint sAnyHit;
groupshared uint sLoX, sLoY, sLoZ, sHiX, sHiY, sHiZ;
groupshared uint sMaxHBits, sChainKBits;
groupshared uint sTileTokens[kTileTokenCap];
groupshared uint sTokenCount;
groupshared uint sEditCount;
groupshared uint sOverflow;
groupshared uint sPaintCount;
groupshared uint sPaintOverflow;
groupshared uint sPaintStack[64];
groupshared uint sBvhFlat[64u * kPixStackCap];
groupshared uint sPixTokens[64u][kPixTokenCap];

uint float_to_ordered(float f) {
    const uint u = asuint(f);
    return ((u & 0x80000000u) != 0u) ? ~u : (u | 0x80000000u);
}

float ordered_to_float(uint o) {
    const uint u = ((o & 0x80000000u) != 0u) ? (o & 0x7fffffffu) : ~o;
    return asfloat(u);
}

float3 srgb_to_linear(float3 c) {
    const float3 x = saturate(c);
    return x * (x * (x * 0.305306011f + 0.682171111f) + 0.012522878f);
}

float3 linear_to_srgb(float3 c) {
    const float3 x = saturate(c);
    const float3 s1 = sqrt(x);
    const float3 s2 = sqrt(s1);
    const float3 s3 = sqrt(s2);
    return saturate(0.585122381f * s1 + 0.783140355f * s2 - 0.368262736f * s3);
}

struct MatState {
    float3 rgb;
    uint pbr0;          // f32tof16(rough) | (f32tof16(metal) << 16)
    uint pbr1;          // f32tof16(ior)   | (f32tof16(emit)  << 16)
    uint matIds;        // (matIdA & 0xffffu) | ((matIdB & 0xffffu) << 16)
    uint flagsAndBlend; // (flags & 0xffu) | (uint(round(saturate(matBlend) * 65535.0f)) << 16)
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

float eval_edit_world_shade(uint editIdx, float3 position, out MatState outMat) {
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
    const uint3 matPad = gEdits.Load3(offset + 116u);
    const bool hasCol = (matPad.z & lod_mat_has_color) != 0u;
    const bool hasPbr = (matPad.z & lod_mat_has_pbr) != 0u;
    const bool affCol = (matPad.z & lod_mat_affect_color) != 0u;

    outMat.rgb = hasCol
        ? srgb_to_linear(float3(
              float(matPad.x & 0xffu) / 255.0f,
              float((matPad.x >> 8) & 0xffu) / 255.0f,
              float((matPad.x >> 16) & 0xffu) / 255.0f))
        : srgb_to_linear(float3(0.78f, 0.78f, 0.78f));
    const float rough = hasPbr ? max(0.01f, float(matPad.y & 0xffu) / 255.0f) : 0.35f;
    const float metal = hasPbr ? float((matPad.y >> 8) & 0xffu) / 255.0f : 0.0f;
    const float emit  = hasPbr ? (float((matPad.y >> 16) & 0xffu) / 255.0f) * 4.0f : 0.0f;
    const float ior   = hasPbr ? (1.0f + (float((matPad.y >> 24) & 0xffu) / 255.0f) * 2.0f) : 1.5f;
    outMat.pbr0 = pack_pbr2(rough, metal);
    outMat.pbr1 = pack_pbr2(ior, emit);
    const uint mid = matPad.z & 0xffffu;
    outMat.matIds = mid | (mid << 16);
    outMat.flagsAndBlend = (hasCol ? 1u : 0u) | (affCol ? 2u : 0u) | (hasPbr ? 4u : 0u);
    outMat.domEditIdx = editIdx;
    return sdf_eval_primitive_world_edit(header.x, position, pose, params, matPad.z);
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

void blend_mat_pair(inout MatState mA, MatState mB, float w) {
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
            wRep = (k <= 1e-5f) ? ((b <= 0.0f) ? 1.0f : 0.0f) : saturate(0.5f - 0.5f * b / k);
        }
        if (wRep > 0.0f) {
            blend_mat_pair(mA, mB, wRep);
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
        if (blend == sdf_blend_None || k <= 1e-5f || abs(a - b) >= k) {
            w = (b <= a) ? 1.0f : 0.0f;
        } else {
            w = eval_mat_blend_weight(blend, 0.5f + 0.5f * (a - b) / k);
        }
    } else if (op == sdf_op_Difference) {
        if (affB) {
            if (blend == sdf_blend_None || k <= 1e-5f || abs(a + b) >= k) {
                w = (-b > a) ? 1.0f : 0.0f;
            } else {
                w = eval_mat_blend_weight(blend, 0.5f - 0.5f * (a + b) / k);
            }
        }
    } else if (op == sdf_op_Intersect) {
        if (affB) {
            if (blend == sdf_blend_None || k <= 1e-5f || abs(a - b) >= k) {
                w = (b > a) ? 1.0f : 0.0f;
            } else {
                w = eval_mat_blend_weight(blend, 0.5f - 0.5f * (a - b) / k);
            }
        }
    } else if (op == sdf_op_Inset) {
        if (affB && k > 0.0f && (a + k) > max(a, -b)) {
            if (blend == sdf_blend_None || abs(a + b) >= k) {
                w = (-b > a) ? 1.0f : 0.0f;
            } else {
                w = eval_mat_blend_weight(blend, 0.5f - 0.5f * (a + b) / max(k, 1e-5f));
            }
        }
    }

    if (w > 0.0f) {
        blend_mat_pair(mA, mB, w);
    }
}

void bvh_collect_tile(ByteAddressBuffer data, uint nodeCount, uint editCount, uint indicesOffset,
                      uint boundsOffset, StructuredBuffer<uint> editToSeq, EditQueryBox query,
                      uint stackBase, uint stackCap) {
    if (nodeCount == 0u) return;
    uint sp = 0u;
    sBvhFlat[stackBase + sp++] = 0u;
    uint visited = 0u;
    [loop]
    while (sp > 0u) {
        const uint node = sBvhFlat[stackBase + (--sp)];
        if (node >= nodeCount || ++visited > nodeCount) {
            InterlockedOr(sOverflow, 1u);
            break;
        }
        const uint off = 32u * node;
        if (!edit_boxes_overlap(query, load_edit_box(data, off))) continue;
        const uint2 link = data.Load2(off + 24u);
        const uint first = link.x & 0x7fffffffu;
        if ((link.x & 0x80000000u) != 0u) {
            if (link.y == 0u || link.y > 8u || first > editCount || link.y > editCount - first) {
                InterlockedOr(sOverflow, 1u);
                break;
            }
            for (uint i = 0u; i < link.y; ++i) {
                const uint id = data.Load(indicesOffset + 4u * (first + i));
                if (id >= editCount) continue;
                if (edit_boxes_overlap(query, load_edit_box(data, boundsOffset + 24u * id))) {
                    uint pos = 0u;
                    InterlockedAdd(sTokenCount, 1u, pos);
                    if (pos < kTileTokenCap) {
                        sTileTokens[pos] = (editToSeq[id] << 2) | 1u;
                    } else {
                        InterlockedOr(sOverflow, 2u);
                    }
                }
            }
        } else {
            if (first + 1u >= nodeCount || sp + 2u > stackCap) {
                InterlockedOr(sOverflow, 1u);
                break;
            }
            sBvhFlat[stackBase + sp++] = first + 1u;
            sBvhFlat[stackBase + sp++] = first;
        }
    }
}

bool group_overlaps_shade_q(LodGroupGPU g, EditQueryBox q) {
    if ((g.flags & 2u) != 0u) return true;
    const float subK = max(0.0f, asfloat(g.pad0));
    const float pad = max(0.0f, g.end_k) + subK + 0.05f;
    return g.loX - pad <= q.hi.x && q.lo.x <= g.hiX + pad &&
           g.loY - pad <= q.hi.y && q.lo.y <= g.hiY + pad &&
           g.loZ - pad <= q.hi.z && q.lo.z <= g.hiZ + pad;
}

bool group_is_kept_shade(uint gIdx, EditQueryBox q) {
    uint cur = gIdx;
    [loop]
    for (uint s = 0u; s < 8u && cur != 0xffffffffu; ++s) {
        const LodGroupGPU g = gGroups[cur];
        if (!group_overlaps_shade_q(g, q)) return false;
        cur = g.parent_idx;
    }
    return true;
}

void append_tile_token(uint tok) {
    uint pos = 0u;
    InterlockedAdd(sTokenCount, 1u, pos);
    if (pos < kTileTokenCap) {
        sTileTokens[pos] = tok;
    } else {
        InterlockedOr(sOverflow, 2u);
    }
}

bool contains_tile_edit_seq(uint n, uint targetTok) {
    uint lo = 0u;
    uint hi = n;
    [loop]
    while (lo < hi) {
        const uint mid = (lo + hi) >> 1;
        const uint val = sTileTokens[mid] & 0x7fffffffu;
        if (val == targetTok) return true;
        if (val < targetTok) lo = mid + 1u;
        else hi = mid;
    }
    return false;
}

void sort_tile_tokens(uint gi, uint count) {
    if (count <= 1u) return;
    uint pow2 = 1u;
    while (pow2 < count && pow2 < kTileTokenCap) pow2 <<= 1u;
    const uint nSort = min(pow2, kTileTokenCap);
    for (uint p = count + gi; p < nSort; p += 64u) {
        sTileTokens[p] = 0xffffffffu;
    }
    GroupMemoryBarrierWithGroupSync();
    [loop]
    for (uint k = 2u; k <= nSort; k <<= 1u) {
        [loop]
        for (uint j = (k >> 1u); j > 0u; j >>= 1u) {
            [loop]
            for (uint i = gi; i < nSort; i += 64u) {
                const uint ixj = i ^ j;
                if (ixj > i && ixj < nSort) {
                    const uint va = sTileTokens[i] & 0x7fffffffu;
                    const uint vb = sTileTokens[ixj] & 0x7fffffffu;
                    const bool asc = ((i & k) == 0u);
                    if (va != vb && ((va > vb) == asc)) {
                        const uint tmp = sTileTokens[i];
                        sTileTokens[i] = sTileTokens[ixj];
                        sTileTokens[ixj] = tmp;
                    }
                }
            }
            GroupMemoryBarrierWithGroupSync();
        }
    }
}

void push_pix_tok_unique(uint gi, inout uint count, uint tok) {
    for (uint k = 0u; k < count; ++k) {
        if (sPixTokens[gi][k] == tok) return;
    }
    if (count < kPixTokenCap) {
        sPixTokens[gi][count++] = tok;
    }
}

void bvh_collect_pixel(uint gi, ByteAddressBuffer data, uint nodeCount, uint editCount,
                       uint indicesOffset, uint boundsOffset, StructuredBuffer<uint> editToSeq,
                       EditQueryBox query, inout uint pixCount) {
    if (nodeCount == 0u) return;
    const uint base = gi * kPixStackCap;
    uint sp = 0u;
    sBvhFlat[base + sp++] = 0u;
    uint visited = 0u;
    [loop]
    while (sp > 0u) {
        const uint node = sBvhFlat[base + (--sp)];
        if (node >= nodeCount || ++visited > nodeCount) break;
        const uint off = 32u * node;
        if (!edit_boxes_overlap(query, load_edit_box(data, off))) continue;
        const uint2 link = data.Load2(off + 24u);
        const uint first = link.x & 0x7fffffffu;
        if ((link.x & 0x80000000u) != 0u) {
            if (link.y == 0u || link.y > 8u || first > editCount || link.y > editCount - first) break;
            for (uint i = 0u; i < link.y; ++i) {
                const uint id = data.Load(indicesOffset + 4u * (first + i));
                if (id >= editCount) continue;
                if (edit_boxes_overlap(query, load_edit_box(data, boundsOffset + 24u * id))) {
                    const uint tok = (editToSeq[id] << 2) | 1u;
                    if (pixCount < kPixTokenCap) sPixTokens[gi][pixCount++] = tok;
                }
            }
        } else {
            if (first + 1u >= nodeCount || sp + 2u > kPixStackCap) break;
            sBvhFlat[base + sp++] = first + 1u;
            sBvhFlat[base + sp++] = first;
        }
    }
}

MatState eval_color_tile(float3 hitWorld, uint nTotal) {
    float field[9];
    MatState mats[9];
    bool valid[9];
    [unroll]
    for (uint s = 0u; s < 9u; ++s) {
        field[s] = 1.0e20f;
        mats[s] = default_mat_state();
        valid[s] = false;
    }
    uint depth = 0u;
    [loop]
    for (uint i = 0u; i < nTotal; ++i) {
        const uint tok = sTileTokens[i] & 0x7fffffffu;
        const uint kind = tok & 3u;
        const uint seq = tok >> 2;
        if (kind == 0u) {
            if (depth < 8u) {
                ++depth;
                field[depth] = 1.0e20f;
                mats[depth] = default_mat_state();
                valid[depth] = false;
            }
        } else if (kind == 3u) {
            if (depth > 0u) {
                field[depth] = 1.0e20f;
                mats[depth] = default_mat_state();
                valid[depth] = false;
            }
        } else if (kind == 1u) {
            const uint editIdx = gInstructions.Load(seq * 20u + 4u);
            const uint4 hdr = gEdits.Load4(editIdx * 128u);
            MatState mB = default_mat_state();
            const float dB = eval_edit_world_shade(editIdx, hitWorld, mB);
            float dOut = field[depth];
            combine_mat(hdr.y, hdr.z, asfloat(hdr.w), field[depth], dB, mB, mats[depth], valid[depth], dOut);
            field[depth] = dOut;
        } else {
            if (depth > 0u) {
                const uint instAddr = seq * 20u;
                const uint op = gInstructions.Load(instAddr + 8u);
                const uint blend = gInstructions.Load(instAddr + 12u);
                const float k = asfloat(gInstructions.Load(instAddr + 16u));
                const float dChild = field[depth];
                const MatState mChild = mats[depth];
                const bool vChild = valid[depth];
                --depth;
                if (vChild) {
                    float dOut = field[depth];
                    combine_mat(op, blend, k, field[depth], dChild, mChild, mats[depth], valid[depth], dOut);
                    field[depth] = dOut;
                } else {
                    field[depth] = sdf_apply_operation(op, blend, field[depth], dChild, k);
                }
            }
        }
    }
    return mats[0];
}

bool contains_top_tok(uint gi, uint topHead, uint tok) {
    for (uint k = topHead; k < kPixTokenCap; ++k) {
        if (sPixTokens[gi][k] == tok) return true;
    }
    return false;
}

void push_pix_top_single(uint gi, inout uint topHead, inout uint keptEdits, uint tok) {
    if (contains_top_tok(gi, topHead, tok)) return;
    if (topHead <= keptEdits) {
        if (keptEdits == 0u) return;
        --keptEdits;
    }
    if (topHead > keptEdits) {
        sPixTokens[gi][--topHead] = tok;
    }
}

void push_pix_top_pair(uint gi, inout uint topHead, inout uint keptEdits, uint begTok, uint endTok) {
    if (contains_top_tok(gi, topHead, begTok) && contains_top_tok(gi, topHead, endTok)) return;
    while (topHead - keptEdits < 2u && keptEdits > 0u) {
        --keptEdits;
    }
    if (topHead - keptEdits >= 2u) {
        sPixTokens[gi][--topHead] = begTok;
        sPixTokens[gi][--topHead] = endTok;
    }
}

MatState eval_color_pixel_fallback(uint gi, float3 hitWorld, float hitH) {
    float localChainK = 0.0f;
    const float halfCellPad = 0.5f * hitH + 0.05f;
    for (uint gIdxK = 0u; gIdxK < gCfg.structCount; ++gIdxK) {
        const LodGroupGPU gK = gGroups[gIdxK];
        if ((gK.flags & 2u) != 0u) {
            localChainK = max(localChainK, gCfg.maxChainK);
            continue;
        }
        const float subK = max(0.0f, asfloat(gK.pad0));
        const float grpK = max(0.0f, gK.end_k) + subK;
        if (grpK <= localChainK) continue;
        const float padG = grpK + halfCellPad;
        if (gK.loX - padG <= hitWorld.x && hitWorld.x <= gK.hiX + padG &&
            gK.loY - padG <= hitWorld.y && hitWorld.y <= gK.hiY + padG &&
            gK.loZ - padG <= hitWorld.z && hitWorld.z <= gK.hiZ + padG) {
            localChainK = max(localChainK, grpK);
        }
    }
    const float pad = max(0.5f * hitH, localChainK) + 0.05f;
    EditQueryBox q;
    q.lo = hitWorld - float3(pad, pad, pad);
    q.hi = hitWorld + float3(pad, pad, pad);

    uint pixCount = 0u;
    bvh_collect_pixel(gi, gBvhData, gCfg.bvhNodeCount, gCfg.editCount,
                      gCfg.bvhIndicesOffset, gCfg.bvhBoundsOffset, gEditToSeq, q, pixCount);
    bvh_collect_pixel(gi, gTailBvhData, gCfg.tailBvhNodeCount, gCfg.tailBvhEditCount,
                      gCfg.tailBvhIndicesOffset, gCfg.tailBvhBoundsOffset, gTailEditToSeq, q, pixCount);
    for (uint u = 0u; u < gCfg.unindexedCount && pixCount < kPixTokenCap; ++u) {
        sPixTokens[gi][pixCount++] = (gUnindexedSeqs[u] << 2) | 1u;
    }

    uint keptEdits = pixCount;
    uint topHead = kPixTokenCap;
    if (gCfg.intersectCount > 0u) {
        for (uint gIdx = 0u; gIdx < gCfg.structCount && topHead > 0u; ++gIdx) {
            const LodGroupGPU g = gGroups[gIdx];
            if (group_overlaps_shade_q(g, q)) {
                push_pix_top_pair(gi, topHead, keptEdits, (g.begin_seq << 2) | 0u, (g.end_seq << 2) | 2u);
            } else if ((g.flags & 1u) != 0u && group_is_kept_shade(g.parent_idx, q)) {
                push_pix_top_single(gi, topHead, keptEdits, (g.begin_seq << 2) | 3u);
            } else if ((g.flags & 4u) != 0u && group_is_kept_shade(g.parent_idx, q)) {
                push_pix_top_pair(gi, topHead, keptEdits, (g.begin_seq << 2) | 0u, (g.end_seq << 2) | 2u);
            }
        }
        for (uint iIdx = 0u; iIdx < gCfg.intersectCount && topHead > 0u; ++iIdx) {
            const uint2 iq = gIntersectSeqs[iIdx];
            const uint needle = (iq.x << 2) | 1u;
            bool found = false;
            for (uint e = 0u; e < keptEdits; ++e) {
                if (sPixTokens[gi][e] == needle) {
                    found = true;
                    break;
                }
            }
            if (!found && group_is_kept_shade(iq.y, q)) {
                push_pix_top_single(gi, topHead, keptEdits, (iq.x << 2) | 3u);
            }
        }
    } else {
        for (uint i = 0u; i < keptEdits; ++i) {
            const uint eSeq = sPixTokens[gi][i] >> 2;
            uint g = gSeqToGroup[eSeq];
            uint needSlots = 0u;
            [loop]
            for (uint step0 = 0u; step0 < 8u && g != 0xffffffffu; ++step0) {
                const LodGroupGPU grp0 = gGroups[g];
                const uint begTok0 = (grp0.begin_seq << 2) | 0u;
                const uint endTok0 = (grp0.end_seq << 2) | 2u;
                if (!contains_top_tok(gi, topHead, begTok0)) ++needSlots;
                if (!contains_top_tok(gi, topHead, endTok0)) ++needSlots;
                g = grp0.parent_idx;
            }
            if (i + 1u + needSlots > topHead) {
                keptEdits = i;
                break;
            }
            g = gSeqToGroup[eSeq];
            [loop]
            for (uint step = 0u; step < 8u && g != 0xffffffffu; ++step) {
                const LodGroupGPU grp = gGroups[g];
                const uint begTok = (grp.begin_seq << 2) | 0u;
                const uint endTok = (grp.end_seq << 2) | 2u;
                if (!contains_top_tok(gi, topHead, begTok)) sPixTokens[gi][--topHead] = begTok;
                if (!contains_top_tok(gi, topHead, endTok)) sPixTokens[gi][--topHead] = endTok;
                g = grp.parent_idx;
            }
        }
    }

    pixCount = keptEdits;
    for (uint t = topHead; t < kPixTokenCap; ++t) {
        sPixTokens[gi][pixCount++] = sPixTokens[gi][t];
    }

    // Insertion sort per pixel (<= 48 tokens)
    for (uint a = 1u; a < pixCount; ++a) {
        const uint key = sPixTokens[gi][a];
        uint b = a;
        while (b > 0u && sPixTokens[gi][b - 1u] > key) {
            sPixTokens[gi][b] = sPixTokens[gi][b - 1u];
            --b;
        }
        sPixTokens[gi][b] = key;
    }

    float field[9];
    MatState mats[9];
    bool valid[9];
    [unroll]
    for (uint s = 0u; s < 9u; ++s) {
        field[s] = 1.0e20f;
        mats[s] = default_mat_state();
        valid[s] = false;
    }
    uint depth = 0u;
    for (uint i = 0u; i < pixCount; ++i) {
        const uint tok = sPixTokens[gi][i];
        const uint kind = tok & 3u;
        const uint seq = tok >> 2;
        if (kind == 0u) {
            if (depth < 8u) {
                ++depth;
                field[depth] = 1.0e20f;
                mats[depth] = default_mat_state();
                valid[depth] = false;
            }
        } else if (kind == 1u) {
            const uint editIdx = gInstructions.Load(seq * 20u + 4u);
            const uint4 hdr = gEdits.Load4(editIdx * 128u);
            MatState mB = default_mat_state();
            const float dB = eval_edit_world_shade(editIdx, hitWorld, mB);
            float dOut = field[depth];
            combine_mat(hdr.y, hdr.z, asfloat(hdr.w), field[depth], dB, mB, mats[depth], valid[depth], dOut);
            field[depth] = dOut;
        } else if (kind == 3u) {
            if (depth > 0u) {
                field[depth] = 1.0e20f;
                mats[depth] = default_mat_state();
                valid[depth] = false;
            }
        } else if (kind == 2u) {
            if (depth > 0u) {
                const uint instAddr = seq * 20u;
                const uint op = gInstructions.Load(instAddr + 8u);
                const uint blend = gInstructions.Load(instAddr + 12u);
                const float k = asfloat(gInstructions.Load(instAddr + 16u));
                const float dChild = field[depth];
                const MatState mChild = mats[depth];
                const bool vChild = valid[depth];
                --depth;
                if (vChild) {
                    float dOut = field[depth];
                    combine_mat(op, blend, k, field[depth], dChild, mChild, mats[depth], valid[depth], dOut);
                    field[depth] = dOut;
                } else {
                    field[depth] = sdf_apply_operation(op, blend, field[depth], dChild, k);
                }
            }
        }
    }
    return mats[0];
}

void tile_collect_paint_bvh(float3 qLo, float3 qHi) {
    if (gCfg.paintBvhNodeCount == 0u || gCfg.paintStampCount == 0u) return;
    uint sp = 0u;
    sPaintStack[sp++] = 0u;
    [loop]
    for (uint iter = 0u; iter < 512u && sp > 0u; ++iter) {
        const uint ni = sPaintStack[--sp];
        const PaintBvhNodeGPU node = gPaintBvh[ni];
        if (node.hiX < qLo.x || node.loX > qHi.x ||
            node.hiY < qLo.y || node.loY > qHi.y ||
            node.hiZ < qLo.z || node.loZ > qHi.z) {
            continue;
        }
        if ((node.rightOrCount & 0x80000000u) != 0u) {
            const uint cnt = node.rightOrCount & 0x7fffffffu;
            const uint base = node.leftOrFirst;
            for (uint li = 0u; li < cnt; ++li) {
                const uint idx = gPaintIdx[base + li];
                if (sPaintCount < kTileTokenCap) {
                    sTileTokens[sPaintCount++] = idx;
                } else {
                    sPaintOverflow = 1u;
                    return;
                }
            }
        } else {
            if (sp + 2u <= 64u) {
                sPaintStack[sp++] = node.rightOrCount;
                sPaintStack[sp++] = node.leftOrFirst;
            } else {
                sPaintOverflow = 1u;
                return;
            }
        }
    }
}

void tile_bitonic_sort_paints(uint gi, uint nPaints) {
    if (nPaints <= 1u) return;
    uint p2 = 1u;
    while (p2 < nPaints && p2 < kTileTokenCap) p2 <<= 1u;
    for (uint f = nPaints + gi; f < p2; f += 64u) {
        sTileTokens[f] = 0xffffffffu;
    }
    GroupMemoryBarrierWithGroupSync();

    for (uint k = 2u; k <= p2; k <<= 1u) {
        for (uint j = k >> 1u; j > 0u; j >>= 1u) {
            for (uint idx = gi; idx < p2; idx += 64u) {
                const uint ixj = idx ^ j;
                if (ixj > idx) {
                    const uint a = sTileTokens[idx];
                    const uint b = sTileTokens[ixj];
                    const bool asc = ((idx & k) == 0u);
                    if ((asc && a > b) || (!asc && a < b)) {
                        sTileTokens[idx] = b;
                        sTileTokens[ixj] = a;
                    }
                }
            }
            GroupMemoryBarrierWithGroupSync();
        }
    }
}

float eval_paint_stamp_weight(PaintStampGPU st, float3 p, out float3 outLinRgb, out float outRough, out float outMetal, out bool outAffPbr) {
    const float3 a = float3(st.ax, st.ay, st.az);
    const float3 b = float3(st.bx, st.by, st.bz);
    const float3 ab = b - a;
    const float ab2 = dot(ab, ab);
    const float tSeg = (ab2 > 1e-8f) ? saturate(dot(p - a, ab) / ab2) : 0.0f;
    const float dist = length(p - (a + ab * tSeg));
    const float rad = max(st.radiusMm, 1e-4f);
    if (dist >= rad) {
        outLinRgb = float3(0.0f, 0.0f, 0.0f);
        outRough = 0.35f;
        outMetal = 0.0f;
        outAffPbr = false;
        return 0.0f;
    }
    const float edgeSoft = clamp(st.softness, 0.02f, 1.0f);
    const float falloff = 1.0f - smoothstep(1.0f - edgeSoft, 1.0f, dist / rad);
    const float opacity = float((st.rgbaPacked >> 24) & 0xffu) / 255.0f;
    const float3 srgb = float3(
        float((st.rgbaPacked >> 0) & 0xffu) / 255.0f,
        float((st.rgbaPacked >> 8) & 0xffu) / 255.0f,
        float((st.rgbaPacked >> 16) & 0xffu) / 255.0f);
    outLinRgb = srgb_to_linear(srgb);
    outRough = float((st.pbrPacked >> 0) & 0xffu) / 255.0f;
    outMetal = float((st.pbrPacked >> 8) & 0xffu) / 255.0f;
    outAffPbr = ((st.pbrPacked >> 16) & 1u) != 0u;
    return saturate(falloff * opacity);
}

void composite_paint_range(float3 hitWorld, uint count, bool fromTileTokens, uint gi,
                           inout MatState mat, out float outPaintAlpha, out float3 outPaintLinRgb) {
    float3 accumRgb = float3(0.0f, 0.0f, 0.0f);
    float accumAlpha = 0.0f;
    float accumRough = 0.0f;
    float accumMetal = 0.0f;
    float accumPbrW = 0.0f;

    [loop]
    for (int i = int(count) - 1; i >= 0; --i) {
        const uint stampIdx = fromTileTokens ? sTileTokens[uint(i)] : sPixTokens[gi][uint(i)];
        if (stampIdx >= gCfg.paintStampCount) continue;
        float3 sRgb;
        float sRough, sMetal;
        bool sPbr;
        const float w = eval_paint_stamp_weight(gPaintStamps[stampIdx], hitWorld, sRgb, sRough, sMetal, sPbr);
        if (w <= 1e-4f) continue;

        const float contrib = (1.0f - accumAlpha) * w;
        accumRgb += contrib * sRgb;
        accumAlpha += contrib;
        if (sPbr) {
            accumRough += contrib * sRough;
            accumMetal += contrib * sMetal;
            accumPbrW += contrib;
        }
        if (accumAlpha >= 0.992f) {
            accumAlpha = 1.0f;
            break;
        }
    }

    outPaintAlpha = saturate(accumAlpha);
    outPaintLinRgb = (outPaintAlpha > 1e-5f) ? (accumRgb / outPaintAlpha) : float3(0.0f, 0.0f, 0.0f);
    if (outPaintAlpha > 1e-5f) {
        mat.rgb = accumRgb + (1.0f - outPaintAlpha) * mat.rgb;
        if (accumPbrW > 1e-5f) {
            const float avgR = accumRough / accumPbrW;
            const float avgM = accumMetal / accumPbrW;
            mat.pbr0 = pack_pbr2(lerp(mat_rough(mat), avgR, outPaintAlpha),
                                 lerp(mat_metal(mat), avgM, outPaintAlpha));
        }
        mat.flagsAndBlend |= 1u;
    }
}

void eval_paint_bvh_pixel(uint gi, float3 hitWorld, inout MatState mat, out float outPaintAlpha, out float3 outPaintLinRgb) {
    outPaintAlpha = 0.0f;
    outPaintLinRgb = float3(0.0f, 0.0f, 0.0f);
    if (gCfg.paintBvhNodeCount == 0u || gCfg.paintStampCount == 0u) return;

    const uint sb = gi * kPixStackCap;
    uint sp = 0u;
    uint pixPaints = 0u;
    sBvhFlat[sb + (sp++)] = 0u;
    [loop]
    for (uint iter = 0u; iter < 512u && sp > 0u; ++iter) {
        const uint ni = sBvhFlat[sb + (--sp)];
        const PaintBvhNodeGPU node = gPaintBvh[ni];
        if (node.hiX < hitWorld.x || node.loX > hitWorld.x ||
            node.hiY < hitWorld.y || node.loY > hitWorld.y ||
            node.hiZ < hitWorld.z || node.loZ > hitWorld.z) {
            continue;
        }
        if ((node.rightOrCount & 0x80000000u) != 0u) {
            const uint cnt = node.rightOrCount & 0x7fffffffu;
            const uint base = node.leftOrFirst;
            for (uint li = 0u; li < cnt; ++li) {
                const uint sIdx = gPaintIdx[base + li];
                if (pixPaints < kPixTokenCap) {
                    sPixTokens[gi][pixPaints++] = sIdx;
                } else {
                    uint minSlot = 0u;
                    uint minVal = sPixTokens[gi][0];
                    for (uint t = 1u; t < kPixTokenCap; ++t) {
                        if (sPixTokens[gi][t] < minVal) {
                            minVal = sPixTokens[gi][t];
                            minSlot = t;
                        }
                    }
                    if (sIdx > minVal) {
                        sPixTokens[gi][minSlot] = sIdx;
                    }
                }
            }
        } else if (sp + 2u <= kPixStackCap) {
            sBvhFlat[sb + (sp++)] = node.rightOrCount;
            sBvhFlat[sb + (sp++)] = node.leftOrFirst;
        }
    }
    if (pixPaints == 0u) return;
    for (uint a = 1u; a < pixPaints; ++a) {
        const uint key = sPixTokens[gi][a];
        uint b = a;
        while (b > 0u && sPixTokens[gi][b - 1u] > key) {
            sPixTokens[gi][b] = sPixTokens[gi][b - 1u];
            --b;
        }
        sPixTokens[gi][b] = key;
    }
    composite_paint_range(hitWorld, pixPaints, false, gi, mat, outPaintAlpha, outPaintLinRgb);
}

float trace_hq_shadow_lod(float3 hitWorld, float3 N, float3 L1, uint hitLevel) {
    if (dot(N, L1) <= 0.002f) return 0.15f;
    const uint3 coarseGrid = uint3(gCfg.frame.coarseGridX, gCfg.frame.coarseGridY, gCfg.frame.coarseGridZ);
    if (coarseGrid.x == 0u || coarseGrid.y == 0u || coarseGrid.z == 0u) return 1.0f;

    const float hHit = lod_cell_spacing(hitLevel);
    const float3 rayO = hitWorld + N * max(0.25f, 3.0f * hHit) + L1 * 0.12f;
    const float3 rayD = L1;

    const float hTop = lod_cell_spacing(gCfg.frame.kTop);
    const float DTop = float(lod_brick_cells) * hTop;
    const int3 firstCoarse = int3(gCfg.frame.coarseFirstX, gCfg.frame.coarseFirstY, gCfg.frame.coarseFirstZ);
    const float3 domLo = float3(firstCoarse) * DTop;
    const float3 domHi = float3(firstCoarse + int3(coarseGrid)) * DTop;

    const int3 step = int3(
        rayD.x > 0.0f ? 1 : (rayD.x < 0.0f ? -1 : 0),
        rayD.y > 0.0f ? 1 : (rayD.y < 0.0f ? -1 : 0),
        rayD.z > 0.0f ? 1 : (rayD.z < 0.0f ? -1 : 0));
    const float3 invD = float3(
        step.x != 0 ? (1.0f / rayD.x) : 0.0f,
        step.y != 0 ? (1.0f / rayD.y) : 0.0f,
        step.z != 0 ? (1.0f / rayD.z) : 0.0f);

    float tMin[3] = {-1e30f, -1e30f, -1e30f};
    float tMax[3] = { 1e30f,  1e30f,  1e30f};
    [unroll]
    for (uint a = 0u; a < 3u; ++a) {
        if (step[a] == 0) {
            if (rayO[a] < domLo[a] || rayO[a] > domHi[a]) return 1.0f;
        } else {
            const float t0 = (domLo[a] - rayO[a]) * invD[a];
            const float t1 = (domHi[a] - rayO[a]) * invD[a];
            tMin[a] = min(t0, t1);
            tMax[a] = max(t0, t1);
        }
    }
    const float tBoxIn = max(tMin[0], max(tMin[1], tMin[2]));
    const float tEnter = max(0.0f, tBoxIn);
    const float tExit = min(2000.0f, min(tMax[0], min(tMax[1], tMax[2])));
    if (tEnter > tExit) return 1.0f;

    const uint slotShiftX = lod_unpack_slot_shift_x(gCfg.frame.minLodLevel);
    const uint slotShiftY = lod_unpack_slot_shift_y(gCfg.frame.minLodLevel);
    const uint slotMaskX = (1u << slotShiftX) - 1u;
    const uint slotMaskY = (1u << slotShiftY) - 1u;
    const uint minLevelShadow = max(lod_unpack_min_level(gCfg.frame.minLodLevel), min(gCfg.frame.kTop, hitLevel + 1u));

    const float3 pDom = mad(tEnter, rayD, rayO) - domLo;
    int3 coarseIdx = clamp(int3(floor(pDom / DTop)), int3(0, 0, 0), int3(coarseGrid) - 1);
    float3 tMaxCoarse;
    [unroll]
    for (uint a = 0u; a < 3u; ++a) {
        if (step[a] != 0) {
            const float boundary = float(firstCoarse[a] + coarseIdx[a] + (step[a] > 0 ? 1 : 0)) * DTop;
            tMaxCoarse[a] = max(tEnter, (boundary - rayO[a]) * invD[a]);
        } else {
            tMaxCoarse[a] = 1e30f;
        }
    }

    float tBrickIn = tEnter;
    bool seenAir = false;
    [loop]
    for (uint cstepCoarse = 0u; cstepCoarse < 48u; ++cstepCoarse) {
        uint nextCoarseAxis = 0u;
        float tNextCoarse = tMaxCoarse.x;
        if (tMaxCoarse.y < tNextCoarse) { tNextCoarse = tMaxCoarse.y; nextCoarseAxis = 1u; }
        if (tMaxCoarse.z < tNextCoarse) { tNextCoarse = tMaxCoarse.z; nextCoarseAxis = 2u; }
        const float tBrickOut = min(tExit, max(tBrickIn, tNextCoarse));

        const uint flatCoarse = (uint(coarseIdx.z) * coarseGrid.y + uint(coarseIdx.y)) * coarseGrid.x + uint(coarseIdx.x);
        const uint coarseMetaIdx = gCoarseLookup.Load(flatCoarse * 4u);
        if (coarseMetaIdx != 0xffffffffu) {
            const BrickMetaGPU coarseMeta = gBrickMeta[coarseMetaIdx];
            if (!unpack_brick_in_band(coarseMeta.slot_state_sign)) {
                const uint cSign = unpack_brick_sign(coarseMeta.slot_state_sign);
                if (cSign == lod_sign_positive) {
                    seenAir = true;
                } else if (cSign == lod_sign_negative && seenAir) {
                    return 0.15f;
                }
            } else {
                const int3 coarseGlobal = firstCoarse + coarseIdx;
                const float3 coarseOriginWorld = float3(coarseGlobal) * DTop;
                float tSub = tBrickIn;
                [loop]
                for (uint subIter = 0u; subIter < 64u && tSub < tBrickOut; ++subIter) {
                    const float tSample = tSub + min(1e-5f * DTop + 1e-6f, 0.5f * (tBrickOut - tSub));
                    const float3 pSample = mad(tSample, rayD, rayO);

                    uint useLevel = gCfg.frame.kTop;
                    int3 useBrick = coarseGlobal;
                    BrickMetaGPU useMeta = coarseMeta;
                    [loop]
                    for (int lev = int(gCfg.frame.kTop) - 1; lev >= int(minLevelShadow); --lev) {
                        const uint ulev = uint(lev);
                        const uint diff = gCfg.frame.kTop - ulev;
                        const float invD_lev = 1.0f / (float(lod_brick_cells) * lod_cell_spacing(ulev));
                        const int maxLocalIdx = int((1u << diff) - 1u);
                        const int3 relLocal = clamp(
                            int3(floor((pSample - coarseOriginWorld) * invD_lev)),
                            int3(0, 0, 0), int3(maxLocalIdx, maxLocalIdx, maxLocalIdx));
                        const int3 candBrick = (coarseGlobal << int(diff)) + relLocal;
                        BrickMetaGPU candMeta;
                        const uint candMetaIdx = lod_hash_lookup_srv(
                            gHashTable, gBrickMeta, gCfg.frame.hashMask,
                            pack_brick_key(candBrick, ulev), candMeta);
                        if (candMetaIdx == 0xffffffffu) break;
                        useLevel = ulev;
                        useBrick = candBrick;
                        useMeta = candMeta;
                        if (!unpack_brick_in_band(candMeta.slot_state_sign)) break;
                    }

                    const float hUse = lod_cell_spacing(useLevel);
                    const float DUse = float(lod_brick_cells) * hUse;
                    const float3 useOriginWorld = float3(useBrick) * DUse;
                    float tFaceExit = tBrickOut;
                    [unroll]
                    for (uint a = 0u; a < 3u; ++a) {
                        if (step[a] != 0) {
                            const float bCoord = useOriginWorld[a] + (step[a] > 0 ? DUse : 0.0f);
                            tFaceExit = min(tFaceExit, (bCoord - rayO[a]) * invD[a]);
                        }
                    }
                    const float tSubOut = clamp(tFaceExit, tSub, tBrickOut);
                    const uint uSlotState = useMeta.slot_state_sign;
                    const uint uSign = unpack_brick_sign(uSlotState);
                    const uint uSlot = unpack_atlas_slot(uSlotState);

                    if (uSign == lod_sign_positive) {
                        seenAir = true;
                    } else if (uSign == lod_sign_negative) {
                        if (seenAir) return 0.15f;
                    } else if (uSlot != lod_no_slot) {
                        const uint3 atlasBase = unpack_atlas_base(uSlot, slotShiftX, slotMaskX, slotShiftY, slotMaskY);
                        const float invH = 1.0f / hUse;
                        int3 cellIdx = clamp(int3(floor((pSample - useOriginWorld) * invH)), int3(0, 0, 0), int3(6, 6, 6));
                        float3 tMaxCell;
                        [unroll]
                        for (uint a = 0u; a < 3u; ++a) {
                            if (step[a] != 0) {
                                const float cCoord = mad(float(cellIdx[a] + (step[a] > 0 ? 1 : 0)), hUse, useOriginWorld[a]);
                                tMaxCell[a] = max(tSub, (cCoord - rayO[a]) * invD[a]);
                            } else {
                                tMaxCell[a] = 1e30f;
                            }
                        }
                        float tCellIn = tSub;
                        [loop]
                        for (uint cstep = 0u; cstep < 24u; ++cstep) {
                            uint nextCellAxis = 0u;
                            float tNextCell = tMaxCell.x;
                            if (tMaxCell.y < tNextCell) { tNextCell = tMaxCell.y; nextCellAxis = 1u; }
                            if (tMaxCell.z < tNextCell) { tNextCell = tMaxCell.z; nextCellAxis = 2u; }
                            const float tCellOut = min(tSubOut, max(tCellIn, tNextCell));
                            const int3 q = int3(atlasBase) + cellIdx;
                            float c[8];
                            c[0] = gAtlas.Load(int4(q + int3(0, 0, 0), 0));
                            c[1] = gAtlas.Load(int4(q + int3(1, 0, 0), 0));
                            c[2] = gAtlas.Load(int4(q + int3(0, 1, 0), 0));
                            c[3] = gAtlas.Load(int4(q + int3(1, 1, 0), 0));
                            c[4] = gAtlas.Load(int4(q + int3(0, 0, 1), 0));
                            c[5] = gAtlas.Load(int4(q + int3(1, 0, 1), 0));
                            c[6] = gAtlas.Load(int4(q + int3(0, 1, 1), 0));
                            c[7] = gAtlas.Load(int4(q + int3(1, 1, 1), 0));
                            const float cMin = min(min(min(c[0], c[1]), min(c[2], c[3])),
                                                   min(min(c[4], c[5]), min(c[6], c[7])));
                            const float cMax = max(max(max(c[0], c[1]), max(c[2], c[3])),
                                                   max(max(c[4], c[5]), max(c[6], c[7])));
                            if (cMin > 0.0f) {
                                seenAir = true;
                            } else if (cMax < 0.0f) {
                                if (seenAir) return 0.15f;
                            } else {
                                const float3 cellBase = useOriginWorld + float3(cellIdx) * hUse;
                                const float3 aLocal = clamp((mad(tCellIn, rayD, rayO) - cellBase) * invH, 0.0f, 1.0f);
                                const float3 bLocal = clamp((mad(tCellOut, rayD, rayO) - cellBase) * invH, 0.0f, 1.0f);
                                const CellResult hit = intersect_cell_fp32_lod(c, aLocal, bLocal, false, seenAir, false);
                                if (hit.hit) return 0.15f;
                                seenAir = true;
                            }
                            if (tCellOut >= tSubOut || step[nextCellAxis] == 0) break;
                            tCellIn = tCellOut;
                            cellIdx[nextCellAxis] += step[nextCellAxis];
                            if (cellIdx[nextCellAxis] < 0 || cellIdx[nextCellAxis] >= 7) break;
                            const float nextC = mad(float(cellIdx[nextCellAxis] + (step[nextCellAxis] > 0 ? 1 : 0)),
                                                    hUse, useOriginWorld[nextCellAxis]);
                            tMaxCell[nextCellAxis] = max(tCellIn, (nextC - rayO[nextCellAxis]) * invD[nextCellAxis]);
                        }
                    }
                    tSub = tSubOut;
                }
            }
        }
        if (tBrickOut >= tExit || step[nextCoarseAxis] == 0) break;
        tBrickIn = tBrickOut;
        coarseIdx[nextCoarseAxis] += step[nextCoarseAxis];
        if (coarseIdx[nextCoarseAxis] < 0 || coarseIdx[nextCoarseAxis] >= int(coarseGrid[nextCoarseAxis])) break;
        const float nextCoarseC = float(firstCoarse[nextCoarseAxis] + coarseIdx[nextCoarseAxis] + (step[nextCoarseAxis] > 0 ? 1 : 0)) * DTop;
        tMaxCoarse[nextCoarseAxis] = max(tBrickIn, (nextCoarseC - rayO[nextCoarseAxis]) * invD[nextCoarseAxis]);
    }
    return 1.0f;
}

float hash31_p(float3 p) {
    float3 q = frac(p * 0.1031f);
    q += dot(q, q.yzx + 33.33f);
    return frac((q.x + q.y) * q.z);
}

float value_noise3_p(float3 x) {
    const float3 i = floor(x);
    const float3 f = frac(x);
    const float3 u = f * f * (3.0f - 2.0f * f);
    const float n000 = hash31_p(i + float3(0, 0, 0));
    const float n100 = hash31_p(i + float3(1, 0, 0));
    const float n010 = hash31_p(i + float3(0, 1, 0));
    const float n110 = hash31_p(i + float3(1, 1, 0));
    const float n001 = hash31_p(i + float3(0, 0, 1));
    const float n101 = hash31_p(i + float3(1, 0, 1));
    const float n011 = hash31_p(i + float3(0, 1, 1));
    const float n111 = hash31_p(i + float3(1, 1, 1));
    const float nx0 = lerp(lerp(n000, n100, u.x), lerp(n010, n110, u.x), u.y);
    const float nx1 = lerp(lerp(n001, n101, u.x), lerp(n011, n111, u.x), u.y);
    return lerp(nx0, nx1, u.z);
}

float fbm3_p(float3 p, uint octaves) {
    float v = 0.0f;
    float a = 0.5f;
    float normA = 0.0f;
    const uint nOct = clamp(octaves, 1u, 6u);
    [loop]
    for (uint i = 0u; i < nOct; ++i) {
        v += a * value_noise3_p(p);
        normA += a;
        p = p * 2.03f + float3(17.1f, 31.7f, 11.3f);
        a *= 0.5f;
    }
    return v / max(normA, 1e-4f);
}

float voronoi3_p(float3 x) {
    const float3 n = floor(x);
    const float3 f = frac(x);
    float md = 8.0f;
    [loop]
    for (int k = -1; k <= 1; ++k) {
        for (int j = -1; j <= 1; ++j) {
            for (int i = -1; i <= 1; ++i) {
                const float3 g = float3(float(i), float(j), float(k));
                const float3 cell = n + g;
                const float3 o = float3(hash31_p(cell), hash31_p(cell + float3(13.7f, 5.1f, 2.3f)), hash31_p(cell + float3(7.9f, 29.3f, 19.1f)));
                const float3 r = g + o - f;
                md = min(md, dot(r, r));
            }
        }
    }
    return saturate(sqrt(md));
}

float eval_proc_pattern(uint mode, float3 p, float detail, float warp) {
    if (warp > 1e-4f) {
        p += warp * float3(value_noise3_p(p * 1.1f), value_noise3_p(p * 1.1f + 19.3f), value_noise3_p(p * 1.1f + 41.7f));
    }
    if (mode == lod_proc_noise_fbm) {
        return fbm3_p(p, uint(clamp(round(detail), 1.0f, 6.0f)));
    }
    if (mode == lod_proc_checker) {
        const float3 fl = floor(p);
        return (uint(abs(fl.x) + abs(fl.y) + abs(fl.z)) & 1u) != 0u ? 1.0f : 0.0f;
    }
    if (mode == lod_proc_stripes) {
        const float s = frac(p.x + p.y * 0.35f);
        const float width = clamp(0.15f * detail, 0.08f, 0.85f);
        return smoothstep(width - 0.06f, width + 0.06f, s);
    }
    if (mode == lod_proc_voronoi) {
        return pow(voronoi3_p(p), clamp(detail * 0.45f, 0.3f, 2.5f));
    }
    if (mode == lod_proc_wood) {
        const float r = length(p.xz) + 0.65f * fbm3_p(float3(p.x * 0.5f, p.y * 0.15f, p.z * 0.5f), 3u);
        return 0.5f + 0.5f * sin(r * 6.2831853f * max(detail * 0.5f, 1.0f));
    }
    if (mode == lod_proc_marble) {
        const float n = fbm3_p(p, uint(clamp(round(detail), 1.0f, 6.0f)));
        return saturate(0.5f + 0.5f * sin((p.x + p.y * 0.6f + 4.0f * n) * 3.14159265f));
    }
    return 0.0f;
}

float3 eval_dom_local_pos(uint editIdx, float3 hitWorld) {
    if (editIdx >= gCfg.editCount) return hitWorld;
    const uint off = editIdx * 128u;
    const float4 lx = asfloat(gEdits.Load4(off + 16u));
    const float4 ly = asfloat(gEdits.Load4(off + 32u));
    const float4 lz = asfloat(gEdits.Load4(off + 48u));
    const float4 org = asfloat(gEdits.Load4(off + 64u));
    const float3 rel = hitWorld - org.xyz;
    return float3(dot(rel, lx.xyz), dot(rel, ly.xyz), dot(rel, lz.xyz)) / max(org.w, 1e-6f);
}

float eval_screen_curvature(uint px, uint py, float3 N, float3 camRight, float3 camUp) {
    const uint w = gCfg.frame.width;
    const uint h = gCfg.frame.height;
    const uint4 d0 = gDiagIn.Load4((py * w + px) * 16u);
    const uint4 dx = gDiagIn.Load4((py * w + min(px + 1u, w - 1u)) * 16u);
    const uint4 dy = gDiagIn.Load4((min(py + 1u, h - 1u) * w + px) * 16u);
    float curv = 0.0f;
    const float depth0 = asfloat(d0.x);
    const float tol = max(0.35f, depth0 * 0.025f);
    if (((dx.z >> 28) & 0xfu) != 0u && abs(asfloat(dx.x) - depth0) < tol) {
        const float3 Nx = unpack_oct16_normal(dx.w);
        curv += dot(Nx - N, camRight);
    }
    if (((dy.z >> 28) & 0xfu) != 0u && abs(asfloat(dy.x) - depth0) < tol) {
        const float3 Ny = unpack_oct16_normal(dy.w);
        curv += dot(Ny - N, -camUp);
    }
    return clamp(curv * 4.5f, -1.0f, 1.0f);
}

MaterialGPU fetch_blended_material(MatState mat) {
    const uint matCount = (gCfg.shadeFlags >> 16) & 0xffffu;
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
        a.sec_r = lerp(a.sec_r, b.sec_r, bw);
        a.sec_g = lerp(a.sec_g, b.sec_g, bw);
        a.sec_b = lerp(a.sec_b, b.sec_b, bw);
        a.tint_r = lerp(a.tint_r, b.tint_r, bw);
        a.tint_g = lerp(a.tint_g, b.tint_g, bw);
        a.tint_b = lerp(a.tint_b, b.tint_b, bw);
        a.spec_tint = lerp(a.spec_tint, b.spec_tint, bw);
    }
    return a;
}

float3 eval_studio_hdr_refl(float3 R, float3 L1, float3 L2) {
    const float horiz = smoothstep(-0.04f, 0.04f, R.z);
    const float3 ground = lerp(float3(0.035f, 0.040f, 0.055f), float3(0.14f, 0.16f, 0.20f), saturate(1.0f + R.z));
    const float3 sky = lerp(float3(0.22f, 0.28f, 0.36f), float3(0.55f, 0.68f, 0.88f), saturate(R.z));
    float3 env = lerp(ground, sky, horiz);
    const float boxTop = smoothstep(0.60f, 0.68f, R.z) * smoothstep(0.55f, 0.10f, abs(R.x));
    const float boxKey = pow(max(dot(R, L1), 0.0f), 28.0f) * 2.4f + smoothstep(0.86f, 0.92f, dot(R, L1)) * 1.4f;
    const float boxRim = smoothstep(0.82f, 0.90f, dot(R, L2)) * 1.15f;
    env += boxTop * float3(1.15f, 1.22f, 1.32f) + boxKey * float3(1.45f, 1.38f, 1.26f) + boxRim * float3(0.55f, 0.72f, 1.05f);
    return env;
}

float3 shade_basic_pbr(float3 N, float3 V, float3 camRight, float3 camUp, float3 camForward,
                       float3 baseCol, float rough, float metal, float emit, float ior,
                       float3 matcapLin, float keyShadow) {
    const float alpha = max(rough * rough, 0.0004f);
    const float alpha2 = alpha * alpha;
    const float f0Ratio = (ior - 1.0f) / (ior + 1.0f);
    const float f0d = f0Ratio * f0Ratio;
    const float3 F0 = lerp(float3(f0d, f0d, f0d), baseCol, metal);
    const float NoV = max(dot(N, V), 1e-3f);
    const float kGGX = ((rough + 1.0f) * (rough + 1.0f)) * 0.125f;
    const float3 L1 = normalize(camRight * 0.45f + camUp * 0.72f - camForward * 0.52f);
    const float3 L2 = normalize(-camRight * 0.72f + camUp * 0.30f + camForward * 0.62f);

    float3 envRefl = matcapLin * lerp(0.10f, 0.88f, 1.0f - rough);
    if (rough < 0.28f) {
        const float3 studioEnv = eval_studio_hdr_refl(reflect(-V, N), L1, L2);
        envRefl = lerp(studioEnv, envRefl, rough / 0.28f);
    }

    float3 radiance = ((1.0f - metal) * baseCol * (0.58f * matcapLin + 0.08f) + F0 * envRefl) * lerp(0.60f, 1.0f, keyShadow);
    const float3 C1 = float3(1.55f, 1.48f, 1.38f) * keyShadow;
    const float3 C2 = float3(0.55f, 0.68f, 0.90f);

    [unroll]
    for (int li = 0; li < 2; ++li) {
        const float3 L = (li == 0) ? L1 : L2;
        const float3 Cl = (li == 0) ? C1 : C2;
        const float NoL = max(dot(N, L), 0.0f);
        if (NoL > 0.0f) {
            const float3 H = normalize(V + L);
            const float NoH = max(dot(N, H), 0.0f);
            const float VoH = max(dot(V, H), 0.0f);
            const float denom = NoH * NoH * (alpha2 - 1.0f) + 1.0f;
            const float D = alpha2 / max(3.14159265f * denom * denom, 1e-6f);
            const float Gv = NoV / (NoV * (1.0f - kGGX) + kGGX);
            const float Gl = NoL / (NoL * (1.0f - kGGX) + kGGX);
            const float omv = saturate(1.0f - VoH);
            const float omv2 = omv * omv;
            const float3 F = F0 + (1.0f - F0) * (omv2 * omv2 * omv);
            const float3 spec = (D * Gv * Gl * F) / max(4.0f * NoV * NoL, 1e-4f);
            const float3 diff = ((1.0f - F) * (1.0f - metal)) * baseCol * 0.31830989f;
            radiance += (diff + spec) * Cl * NoL;
        }
    }
    radiance += emit * baseCol * 1.6f;
    const float3 mapped = radiance / (radiance + float3(0.75f, 0.75f, 0.75f)) * 1.42f;
    return linear_to_srgb(saturate(mapped));
}

float3 shade_pbr_pixel(uint px, uint py, float3 hitWorld, float3 N_in, float3 V,
                       float3 camRight, float3 camUp, float3 camForward, MatState mat, float keyShadow) {
    float3 N = N_in;
    const float3 viewN0 = float3(dot(N, camRight), dot(N, camUp), dot(N, camForward));
    const float vLen0 = length(viewN0);
    const float3 nrmV0 = (vLen0 > 1e-12f) ? (viewN0 / vLen0) : float3(0.0f, 0.0f, 1.0f);
    const float3 matcapSrgb0 = saturate(gMatcap.SampleLevel(gLinearClamp, float2(0.5f * nrmV0.x + 0.5f, 0.5f - 0.5f * nrmV0.y), 0).rgb);

    if ((mat_flags(mat) & 1u) == 0u) {
        return matcapSrgb0 * lerp(0.38f, 1.0f, keyShadow);
    }

    const float baseRough = clamp(mat_rough(mat), 0.01f, 1.0f);
    const float baseMetal = saturate(mat_metal(mat));
    const float baseEmit  = max(0.0f, mat_emit(mat));
    const float baseIor   = max(1.0f, mat_ior(mat));
    const uint matCount = (gCfg.shadeFlags >> 16) & 0xffffu;
    const bool useRich = ((gCfg.shadeFlags & 8u) != 0u) && (matCount > 0u);

    [branch]
    if (!useRich) {
        return shade_basic_pbr(N, V, camRight, camUp, camForward,
                               mat.rgb, baseRough, baseMetal, baseEmit, baseIor,
                               srgb_to_linear(matcapSrgb0), keyShadow);
    }

    const MaterialGPU gm = fetch_blended_material(mat);
    float3 baseCol = mat.rgb;
    if ((gm.flags & lod_mflag_albedo_override) != 0u || gm.albedo_override > 0.001f) {
        const float3 ov = srgb_to_linear(float3(gm.albedo_r, gm.albedo_g, gm.albedo_b));
        baseCol = lerp(baseCol, ov, saturate(gm.albedo_override > 0.001f ? gm.albedo_override : 1.0f));
    }

    float rough = clamp(lerp(baseRough, gm.roughness, 0.85f), 0.01f, 1.0f);
    if (gm.roughness <= 0.055f) rough = clamp(gm.roughness, 0.01f, 1.0f);
    float metal = saturate(max(baseMetal, gm.metallic));
    const float emit = max(0.0f, max(baseEmit, gm.emission));
    const float ior = max(1.0f, gm.ior);
    bool bumpApplied = false;

    // Post-CSG 3D procedural textures & optional gradient bump (O(1) per pixel, loop prevents 4x inline expansion)
    if (gm.proc_mode != lod_proc_none && gm.proc_strength > 1e-4f) {
        const float3 srcP = ((gm.flags & lod_mflag_triplanar) != 0u) ? hitWorld : eval_dom_local_pos(mat.domEditIdx, hitWorld);
        const float3 pp = srcP * max(gm.proc_scale, 0.002f) + float3(gm.proc_offset_x, gm.proc_offset_y, gm.proc_offset_z);
        const float pat = eval_proc_pattern(gm.proc_mode, pp, gm.proc_detail, gm.proc_warp);
        const float ps = saturate(gm.proc_strength);
        if ((gm.flags & lod_mflag_dual_color) != 0u) {
            const float3 secLin = srgb_to_linear(float3(gm.sec_r, gm.sec_g, gm.sec_b));
            baseCol = lerp(baseCol, secLin, pat * ps);
        } else {
            baseCol *= lerp(1.0f - 0.55f * ps, 1.0f + 0.45f * ps, pat);
        }
        rough = clamp(rough + gm.sec_rough_delta * pat * ps, 0.01f, 1.0f);

        if ((gm.flags & lod_mflag_bump) != 0u && gm.bump_strength > 1e-3f) {
            const float epsB = 0.035f;
            float3 gB = float3(0.0f, 0.0f, 0.0f);
            [loop]
            for (uint ax = 0u; ax < 3u; ++ax) {
                float3 dp = pp;
                if (ax == 0u) dp.x += epsB;
                else if (ax == 1u) dp.y += epsB;
                else dp.z += epsB;
                const float pv = eval_proc_pattern(gm.proc_mode, dp, gm.proc_detail, gm.proc_warp) - pat;
                if (ax == 0u) gB.x = pv;
                else if (ax == 1u) gB.y = pv;
                else gB.z = pv;
            }
            gB /= epsB;
            const float3 tanPert = gB - N * dot(gB, N);
            N = normalize(N - tanPert * (gm.bump_strength * 0.22f));
            bumpApplied = true;
        }
    }

    // Screen-space curvature Edge Wear & Cavity Darkening (0 extra SDF atlas lookups)
    if ((gm.flags & (lod_mflag_edge_wear | lod_mflag_cavity)) != 0u) {
        const float curv = eval_screen_curvature(px, py, N, camRight, camUp);
        if ((gm.flags & lod_mflag_edge_wear) != 0u && gm.edge_wear > 1e-3f && curv > 0.04f) {
            const float wearMask = saturate((curv - 0.04f) * 2.2f) * saturate(gm.edge_wear);
            baseCol = lerp(baseCol, float3(0.82f, 0.85f, 0.89f), wearMask * 0.75f);
            metal = lerp(metal, 0.92f, wearMask * 0.65f);
            rough = lerp(rough, 0.14f, wearMask * 0.5f);
        }
        if ((gm.flags & lod_mflag_cavity) != 0u && gm.cavity_strength > 1e-3f && curv < -0.04f) {
            const float cavMask = saturate((-curv - 0.04f) * 2.4f) * saturate(gm.cavity_strength);
            baseCol *= (1.0f - cavMask * 0.72f);
            rough = clamp(rough + cavMask * 0.25f, 0.01f, 1.0f);
        }
    }

    float3 matcapSrgb = matcapSrgb0;
    if (bumpApplied) {
        const float3 viewN = float3(dot(N, camRight), dot(N, camUp), dot(N, camForward));
        const float vLen = length(viewN);
        const float3 nrmV = (vLen > 1e-12f) ? (viewN / vLen) : float3(0.0f, 0.0f, 1.0f);
        matcapSrgb = saturate(gMatcap.SampleLevel(gLinearClamp, float2(0.5f * nrmV.x + 0.5f, 0.5f - 0.5f * nrmV.y), 0).rgb);
    }
    const float3 matcapLin = srgb_to_linear(matcapSrgb);

    const float alpha = max(rough * rough, 0.0004f);
    const float alpha2 = alpha * alpha;
    const float f0Ratio = (ior - 1.0f) / (ior + 1.0f);
    const float f0d = f0Ratio * f0Ratio;
    const float3 tintLin = srgb_to_linear(float3(gm.tint_r, gm.tint_g, gm.tint_b));
    const float3 F0 = lerp(float3(f0d, f0d, f0d), baseCol, metal);

    const float NoV = max(dot(N, V), 1e-3f);
    const float kGGX = ((rough + 1.0f) * (rough + 1.0f)) * 0.125f;

    const float3 L1 = normalize(camRight * 0.45f + camUp * 0.72f - camForward * 0.52f);
    const float3 L2 = normalize(-camRight * 0.72f + camUp * 0.30f + camForward * 0.62f);
    const float3 C1 = float3(1.55f, 1.48f, 1.38f) * keyShadow;
    const float3 C2 = float3(0.55f, 0.68f, 0.90f);

    if (gm.shader_type == lod_shader_toon_matcap) {
        const float n1 = dot(N, L1);
        const float band1 = smoothstep(-0.08f, 0.02f, n1) * 0.65f + smoothstep(0.45f, 0.55f, n1) * 0.35f;
        const float rim = smoothstep(0.52f, 0.75f, 1.0f - NoV);
        const float3 toon = baseCol * (0.28f + 0.92f * band1 * keyShadow) + (0.25f * matcapLin * baseCol) + rim * tintLin * 0.45f;
        return linear_to_srgb(saturate((toon + emit * baseCol) / (toon + emit * baseCol + 0.85f) * 1.45f));
    }

    float3 envRefl = matcapLin * lerp(0.10f, 0.88f, 1.0f - rough);
    if (rough < 0.28f) {
        const float3 studioEnv = eval_studio_hdr_refl(reflect(-V, N), L1, L2);
        envRefl = lerp(studioEnv, envRefl, rough / 0.28f);
    }

    float3 radiance = ((1.0f - metal) * baseCol * (0.58f * matcapLin + 0.08f) + F0 * envRefl) * lerp(0.60f, 1.0f, keyShadow);

    float3 T_aniso = normalize(abs(N.y) < 0.92f ? cross(N, float3(0, 1, 0)) : cross(N, float3(1, 0, 0)));
    float3 B_aniso = cross(N, T_aniso);
    const float ax = max(0.002f, alpha * (gm.shader_type == lod_shader_aniso_metal ? clamp(1.0f + gm.coat_weight * 0.85f, 0.15f, 2.5f) : 1.0f));
    const float ay = max(0.002f, alpha * (gm.shader_type == lod_shader_aniso_metal ? clamp(1.0f - gm.coat_weight * 0.75f, 0.15f, 2.5f) : 1.0f));

    [unroll]
    for (int li = 0; li < 2; ++li) {
        const float3 L = (li == 0) ? L1 : L2;
        const float3 Cl = (li == 0) ? C1 : C2;
        const float NoL = max(dot(N, L), 0.0f);
        const float3 H = normalize(V + L);
        const float NoH = max(dot(N, H), 0.0f);
        const float VoH = max(dot(V, H), 0.0f);

        if (NoL > 0.0f) {
            float D = 0.0f;
            if (gm.shader_type == lod_shader_aniso_metal) {
                const float ToH = dot(T_aniso, H);
                const float BoH = dot(B_aniso, H);
                const float denomA = (ToH * ToH) / (ax * ax) + (BoH * BoH) / (ay * ay) + NoH * NoH;
                D = 1.0f / max(3.14159265f * ax * ay * denomA * denomA, 1e-6f);
            } else {
                const float denom = NoH * NoH * (alpha2 - 1.0f) + 1.0f;
                D = alpha2 / max(3.14159265f * denom * denom, 1e-6f);
            }
            const float Gv = NoV / (NoV * (1.0f - kGGX) + kGGX);
            const float Gl = NoL / (NoL * (1.0f - kGGX) + kGGX);
            const float omv = saturate(1.0f - VoH);
            const float omv2 = omv * omv;
            const float f5 = omv2 * omv2 * omv;
            const float3 F = F0 + (1.0f - F0) * f5;
            const float3 spec = (D * Gv * Gl * F) / max(4.0f * NoV * NoL, 1e-4f);
            const float3 kD = (1.0f - F) * (1.0f - metal);
            const float3 diff = kD * baseCol * 0.31830989f;
            radiance += (diff + spec) * Cl * NoL;
        }

        if (gm.shader_type == lod_shader_clearcoat && gm.coat_weight > 0.01f && NoL > 0.0f) {
            const float cRough = clamp(gm.coat_roughness, 0.01f, 0.6f);
            const float ca2 = cRough * cRough * cRough * cRough;
            const float cDenom = NoH * NoH * (ca2 - 1.0f) + 1.0f;
            const float cD = ca2 / max(3.14159265f * cDenom * cDenom, 1e-6f);
            const float cK = ((cRough + 1.0f) * (cRough + 1.0f)) * 0.125f;
            const float cG = (NoV / (NoV * (1.0f - cK) + cK)) * (NoL / (NoL * (1.0f - cK) + cK));
            const float cOmv = saturate(1.0f - VoH);
            const float cF = 0.04f + 0.96f * (cOmv * cOmv * cOmv * cOmv * cOmv);
            radiance += (cD * cG * cF / max(4.0f * NoV * NoL, 1e-4f)) * Cl * NoL * gm.coat_weight;
        }

        if (gm.shader_type == lod_shader_subsurface) {
            const float wrap = saturate((dot(N, L) + 0.55f) / 1.55f);
            const float fwdScatter = pow(saturate(dot(V, -L)), 2.5f);
            const float sssAmt = clamp(gm.sss_radius * 0.12f, 0.1f, 1.0f);
            radiance += (tintLin * baseCol) * Cl * (0.35f * wrap + 0.65f * fwdScatter) * sssAmt;
        }
    }

    if (gm.shader_type == lod_shader_glass) {
        const float fres = f0d + (1.0f - f0d) * pow(saturate(1.0f - NoV), 5.0f);
        const float3 refractDir = refract(-V, N, 1.0f / max(ior, 1.01f));
        const float skyR = saturate(0.5f + 0.5f * refractDir.y);
        const float3 transEnv = lerp(float3(0.08f, 0.10f, 0.13f), float3(0.60f, 0.66f, 0.72f), skyR);
        const float3 refracted = transEnv * lerp(baseCol, tintLin, 0.65f) * exp(-clamp(gm.coat_roughness, 0.02f, 1.0f) * 0.65f);
        radiance = lerp(refracted, envRefl + radiance * 0.35f, saturate(fres + 0.18f));
    } else if (gm.shader_type == lod_shader_cloud_matte) {
        const float rimVelvet = pow(saturate(1.0f - NoV), 2.2f);
        radiance = radiance * 0.82f + baseCol * tintLin * rimVelvet * 0.42f;
    }

    radiance += emit * baseCol * (gm.shader_type == lod_shader_emissive ? (2.2f + 0.8f * pow(saturate(1.0f - NoV), 2.0f)) : 1.6f);

    const float3 mapped = radiance / (radiance + float3(0.75f, 0.75f, 0.75f)) * 1.42f;
    return linear_to_srgb(saturate(mapped));
}

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID, uint gi : SV_GroupIndex) {
    if (gi == 0u) {
        sAnyHit = 0u;
        sLoX = 0xffffffffu; sLoY = 0xffffffffu; sLoZ = 0xffffffffu;
        sHiX = 0u; sHiY = 0u; sHiZ = 0u;
        sMaxHBits = 0u;
        sChainKBits = 0u;
        sTokenCount = 0u;
        sEditCount = 0u;
        sOverflow = 0u;
        sPaintCount = 0u;
        sPaintOverflow = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    const uint px = dtid.x;
    const uint py = dtid.y;
    const bool inBounds = (px < gCfg.frame.width && py < gCfg.frame.height);

    uint hitStatus = 0u;
    uint hitLevel = gCfg.frame.kTop;
    float3 hitWorld = float3(0.0f, 0.0f, 0.0f);
    float3 worldNormal = float3(0.0f, 0.0f, 1.0f);

    const float3 camEye = float3(gCfg.frame.eyeX, gCfg.frame.eyeY, gCfg.frame.eyeZ);
    const float3 camRight = float3(gCfg.frame.rightX, gCfg.frame.rightY, gCfg.frame.rightZ);
    const float3 camUp = float3(gCfg.frame.upX, gCfg.frame.upY, gCfg.frame.upZ);
    const float3 camForward = float3(gCfg.frame.forwardX, gCfg.frame.forwardY, gCfg.frame.forwardZ);

    float3 rayO = camEye;
    float3 rayD = camForward;
    if (inBounds) {
        const uint flatPixel = py * gCfg.frame.width + px;
        const uint4 diag = gDiagIn.Load4(flatPixel * 16u);
        hitStatus = (diag.z >> 28) & 0xfu;
        if (hitStatus != 0u) {
            hitLevel = (diag.z >> 24) & 0xfu;
            const float hitT = asfloat(diag.y);
            worldNormal = unpack_oct16_normal(diag.w);

            const float nx = 2.0f * (float(px) + 0.5f) / float(gCfg.frame.width) - 1.0f;
            const float ny = 1.0f - 2.0f * (float(py) + 0.5f) / float(gCfg.frame.height);
            if (gCfg.frame.orthoMode != 0u) {
                rayO = mad(camRight, nx * gCfg.frame.projScaleX, mad(camUp, ny * gCfg.frame.projScaleY, camEye));
            } else {
                rayD = mad(camRight, nx * gCfg.frame.projScaleX, mad(camUp, ny * gCfg.frame.projScaleY, camForward));
            }
            hitWorld = mad(hitT, rayD, rayO);

            sAnyHit = 1u;
            InterlockedMin(sLoX, float_to_ordered(hitWorld.x));
            InterlockedMin(sLoY, float_to_ordered(hitWorld.y));
            InterlockedMin(sLoZ, float_to_ordered(hitWorld.z));
            InterlockedMax(sHiX, float_to_ordered(hitWorld.x));
            InterlockedMax(sHiY, float_to_ordered(hitWorld.y));
            InterlockedMax(sHiZ, float_to_ordered(hitWorld.z));
            InterlockedMax(sMaxHBits, asuint(lod_cell_spacing(hitLevel)));
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if (sAnyHit == 0u) return;

    const float3 tileLo = float3(ordered_to_float(sLoX), ordered_to_float(sLoY), ordered_to_float(sLoZ));
    const float3 tileHi = float3(ordered_to_float(sHiX), ordered_to_float(sHiY), ordered_to_float(sHiZ));
    const float tileMaxH = asfloat(sMaxHBits);
    const float3 span3 = tileHi - tileLo;
    const float maxSpan = max(span3.x, max(span3.y, span3.z));

    MatState pixMat = default_mat_state();
    bool hasTileMat = false;
    const bool wantPbr = (gCfg.shadeFlags & 1u) != 0u;
    const bool wantPaint = ((gCfg.shadeFlags & 2u) != 0u) && (gCfg.paintStampCount > 0u);
    const bool wantShadows = wantPbr && ((gCfg.shadeFlags & 4u) != 0u);

    if (wantPbr) {
    // Estimate group chain slack overlapping tile bounds across all 64 lanes
    for (uint gIdx = gi; gIdx < gCfg.structCount; gIdx += 64u) {
        const LodGroupGPU g = gGroups[gIdx];
        if ((g.flags & 2u) != 0u) {
            InterlockedMax(sChainKBits, asuint(gCfg.maxChainK));
            continue;
        }
        const float subK = max(0.0f, asfloat(g.pad0));
        const float grpK = max(0.0f, g.end_k) + subK;
        if (grpK <= 0.0f) continue;
        const float padG = grpK + 0.5f * tileMaxH + 0.05f;
        if (g.loX - padG <= tileHi.x && tileLo.x <= g.hiX + padG &&
            g.loY - padG <= tileHi.y && tileLo.y <= g.hiY + padG &&
            g.loZ - padG <= tileHi.z && tileLo.z <= g.hiZ + padG) {
            InterlockedMax(sChainKBits, asuint(grpK));
        }
    }
    GroupMemoryBarrierWithGroupSync();

    const bool useTilePath = (maxSpan <= 40.0f);
    const float tilePad = max(asfloat(sChainKBits), 0.5f * tileMaxH) + 0.05f;
    EditQueryBox qTile;
    qTile.lo = tileLo - float3(tilePad, tilePad, tilePad);
    qTile.hi = tileHi + float3(tilePad, tilePad, tilePad);

    if (useTilePath) {
        if (gi == 0u) {
            bvh_collect_tile(gBvhData, gCfg.bvhNodeCount, gCfg.editCount,
                             gCfg.bvhIndicesOffset, gCfg.bvhBoundsOffset, gEditToSeq, qTile,
                             0u, 96u);
            for (uint u = 0u; u < gCfg.unindexedCount; ++u) {
                append_tile_token((gUnindexedSeqs[u] << 2) | 1u);
            }
        } else if (gi == 1u && gCfg.tailBvhNodeCount > 0u) {
            bvh_collect_tile(gTailBvhData, gCfg.tailBvhNodeCount, gCfg.tailBvhEditCount,
                             gCfg.tailBvhIndicesOffset, gCfg.tailBvhBoundsOffset, gTailEditToSeq, qTile,
                             96u, 96u);
        }
        GroupMemoryBarrierWithGroupSync();

        if (sOverflow == 0u) {
            const uint nEdits = min(sTokenCount, kTileTokenCap);
            if (gi == 0u) sEditCount = nEdits;
            if (gCfg.intersectCount > 0u && nEdits > 1u) {
                sort_tile_tokens(gi, nEdits);
            }
            GroupMemoryBarrierWithGroupSync();

            for (uint gIdx = gi; gIdx < gCfg.structCount; gIdx += 64u) {
                const LodGroupGPU g = gGroups[gIdx];
                const bool overlaps = group_overlaps_shade_q(g, qTile);
                if (overlaps) {
                    append_tile_token((g.begin_seq << 2) | 0u);
                    append_tile_token((g.end_seq << 2) | 2u);
                } else if ((g.flags & 1u) != 0u && group_is_kept_shade(g.parent_idx, qTile)) {
                    append_tile_token((g.begin_seq << 2) | 3u);
                } else if ((g.flags & 4u) != 0u && group_is_kept_shade(g.parent_idx, qTile)) {
                    append_tile_token((g.begin_seq << 2) | 0u);
                    append_tile_token((g.end_seq << 2) | 2u);
                }
            }
            GroupMemoryBarrierWithGroupSync();

            for (uint iIdx = gi; iIdx < gCfg.intersectCount; iIdx += 64u) {
                const uint2 iq = gIntersectSeqs[iIdx];
                if (!contains_tile_edit_seq(sEditCount, (iq.x << 2) | 1u)) {
                    if (group_is_kept_shade(iq.y, qTile)) {
                        append_tile_token((iq.x << 2) | 3u);
                    }
                }
            }
            GroupMemoryBarrierWithGroupSync();

            if (sOverflow == 0u) {
                const uint nTotal = min(sTokenCount, kTileTokenCap);
                sort_tile_tokens(gi, nTotal);
                if (inBounds && hitStatus != 0u) {
                    pixMat = eval_color_tile(hitWorld, nTotal);
                    hasTileMat = true;
                }
            }
        }
    }

    if (!hasTileMat && inBounds && hitStatus != 0u) {
        pixMat = eval_color_pixel_fallback(gi, hitWorld, lod_cell_spacing(hitLevel));
    }
    GroupMemoryBarrierWithGroupSync();
    } else if (inBounds && hitStatus != 0u) {
        pixMat.rgb = srgb_to_linear(gFrameOut[uint2(px, py)].rgb);
        pixMat.flagsAndBlend = 1u;
    }

    float paintAlpha = 0.0f;
    float3 paintLinRgb = float3(0.0f, 0.0f, 0.0f);
    if (wantPaint) {
        if (maxSpan <= 64.0f && gCfg.paintBvhNodeCount > 0u) {
            if (gi == 0u) {
                tile_collect_paint_bvh(tileLo - float3(0.05f, 0.05f, 0.05f),
                                       tileHi + float3(0.05f, 0.05f, 0.05f));
            }
            GroupMemoryBarrierWithGroupSync();

            if (sPaintOverflow == 0u && sPaintCount > 0u) {
                const uint nPaints = min(sPaintCount, kTileTokenCap);
                tile_bitonic_sort_paints(gi, nPaints);
                if (inBounds && hitStatus != 0u) {
                    composite_paint_range(hitWorld, nPaints, true, gi, pixMat, paintAlpha, paintLinRgb);
                }
            } else if (sPaintOverflow != 0u && inBounds && hitStatus != 0u) {
                eval_paint_bvh_pixel(gi, hitWorld, pixMat, paintAlpha, paintLinRgb);
            }
        } else if (inBounds && hitStatus != 0u) {
            eval_paint_bvh_pixel(gi, hitWorld, pixMat, paintAlpha, paintLinRgb);
        }
    }

    if (inBounds && hitStatus != 0u) {
        if (wantPbr) {
            const float3 V = normalize(camEye - hitWorld);
            const float3 N = normalize(worldNormal);
            const float3 L1 = normalize(camRight * 0.45f + camUp * 0.72f - camForward * 0.52f);
            const float keyShadow = wantShadows ? trace_hq_shadow_lod(hitWorld, N, L1, hitLevel) : 1.0f;
            gFrameOut[uint2(px, py)] = float4(shade_pbr_pixel(px, py, hitWorld, N, V, camRight, camUp, camForward, pixMat, keyShadow), 1.0f);
        } else if (paintAlpha > 1e-4f) {
            const float3 claySrgb = gFrameOut[uint2(px, py)].rgb;
            const float3 tintedPaint = saturate(linear_to_srgb(paintLinRgb) * clamp(claySrgb * 1.18f, 0.15f, 1.35f));
            gFrameOut[uint2(px, py)] = float4(lerp(claySrgb, tintedPaint, paintAlpha), 1.0f);
        }
    }
}
