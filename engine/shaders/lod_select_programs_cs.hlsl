#include "brick_cache.hlsli"
#include "edit_bvh.hlsli"
#include "sdf_core.hlsli"
#ifndef SDF_BAKE_BASIC_ONLY
StructuredBuffer<float4> gContours : register(t11);
#define SDF_HAS_CONTOURS_BUFFER 1
#define SDF_CONTOUR_LOAD(idx) gContours[idx]
#endif
#include "sdf_transform.hlsli"
#include "sdf_dispatch.hlsli"
#include "sdf_operations.hlsli"

// Bindings:
// t0: gBvhData (EditBVH nodes + leaf edit_indices + leaf bounds built with W=0, including edit blend k)
// t1: gInstructions (BrickInstruction, 20 B each)
// t2: gEditToSeq (uint32 seq index per indexed BVH entry)
// t3: gUnindexedSeqs (uint32 seq indices that have no finite/orthonormal BVH bounds)
// t4: gGroups (LodGroupGPU, 48 B each, with local geometry bounds and parent link)
// t5: gIntersectSeqs (uint2(edit_seq, parent_group_idx) for BVH-indexed Intersect edits)
// t6: gEdits (Edit records, 128 B each -> k at +12 B)
// t7: gTailBvhData (Incremental Tail EditBVH nodes + leaf indices + leaf bounds)
// t8: gTailEditToSeq (uint32 seq index per indexed Tail BVH entry)
// t9: gAllBounds (Bounds3 per editIdx, 24 B each, conservative local W=0 with blend k)
// t10: gSeqToGroup (uint32 group index per instruction seq, 0xffffffff if none)
// u0: gBakeJobs (RWStructuredBuffer<LodBakeJobGPU>)
// u1: gTokenArena (RWStructuredBuffer<uint>)
// u2: gCounters (RWByteAddressBuffer)

ByteAddressBuffer gBvhData : register(t0);
ByteAddressBuffer gInstructions : register(t1);
StructuredBuffer<uint> gEditToSeq : register(t2);
StructuredBuffer<uint> gUnindexedSeqs : register(t3);
StructuredBuffer<LodGroupGPU> gGroups : register(t4);
StructuredBuffer<uint2> gIntersectSeqs : register(t5);
ByteAddressBuffer gEdits : register(t6);
ByteAddressBuffer gTailBvhData : register(t7);
StructuredBuffer<uint> gTailEditToSeq : register(t8);
ByteAddressBuffer gAllBounds : register(t9);
StructuredBuffer<uint> gSeqToGroup : register(t10);

RWStructuredBuffer<LodBakeJobGPU> gBakeJobs : register(u0);
RWStructuredBuffer<uint> gTokenArena : register(u1);
RWByteAddressBuffer gCounters : register(u2);

ConstantBuffer<LodBakeConstants> gCfg : register(b0);

groupshared uint sTokens[4096];
groupshared uint sGlobalAlive[128];
groupshared uint sGlobalReset[128];
groupshared float sRedPos[512];
groupshared float sRedNeg[512];
groupshared uint sRedQueryBits;
groupshared uint sEditCount;
groupshared uint sTotalCount;
groupshared uint sProgOffset;
groupshared uint sValidJob;
groupshared uint sOverflow;
groupshared float sWPosCur;
groupshared float sWNegCur;
groupshared float sWQueryCur;
groupshared uint sConverged;

float next_up1_ftz(float x) {
    if (abs(x) < 1.17549435e-38f) return 1.17549435e-38f;
    if (!isfinite(x)) return x;
    uint u = asuint(x);
    return asfloat(x > 0.0f ? (u + 1u) : (u - 1u));
}

float next_up2(float x) {
    return next_up1_ftz(next_up1_ftz(x));
}

float next_dn2(float x) {
    return -next_up2(-x);
}

void apply_interval_op(uint op, uint blend, inout float a_lo, inout float a_hi,
                       float b_lo, float b_hi, float k) {
    if (op == sdf_op_Replace) return;
    float nlo = a_lo;
    float nhi = a_hi;
    if (op == sdf_op_Union || op == sdf_op_Intersect) {
        nlo = sdf_apply_operation(op, blend, a_lo, b_lo, k);
        nhi = sdf_apply_operation(op, blend, a_hi, b_hi, k);
    } else {
        nlo = sdf_apply_operation(op, blend, a_lo, b_hi, k);
        nhi = sdf_apply_operation(op, blend, a_hi, b_lo, k);
    }
    a_lo = clamp(next_dn2(min(nlo, nhi)), -1.0e20f, 1.0e20f);
    a_hi = clamp(next_up2(max(nlo, nhi)), -1.0e20f, 1.0e20f);
}

float eval_edit_world_sel(uint primType, uint editIdx, float3 position) {
    const uint offset = editIdx * 128u;
    SdfTransform pose;
    pose.to_local_x = asfloat(gEdits.Load4(offset + 16u));
    pose.to_local_y = asfloat(gEdits.Load4(offset + 32u));
    pose.to_local_z = asfloat(gEdits.Load4(offset + 48u));
    pose.origin_scale = asfloat(gEdits.Load4(offset + 64u));
    const float4 pv0 = asfloat(gEdits.Load4(offset + 80u));
    const float4 pv1 = asfloat(gEdits.Load4(offset + 96u));
    const uint4 tail = gEdits.Load4(offset + 112u);
    float params[8] = {
        pv0.x, pv0.y, pv0.z, pv0.w,
        pv1.x, pv1.y, pv1.z, pv1.w
    };
    return sdf_eval_primitive_world_edit(primType, position, pose, params, tail.w);
}

bool contains_edit_seq(uint count, uint targetEditToken) {
    uint lo = 0u;
    uint hi = count;
    while (lo < hi) {
        const uint mid = (lo + hi) >> 1u;
        const uint val = sTokens[mid] & 0x7fffffffu;
        if (val == targetEditToken) return true;
        if (val < targetEditToken) lo = mid + 1u;
        else hi = mid;
    }
    return false;
}

uint find_group_end_seq(uint beginSeq) {
    uint lo = 0u;
    uint hi = gCfg.structCount;
    while (lo < hi) {
        const uint mid = (lo + hi) >> 1u;
        const uint bs = gGroups[mid].begin_seq;
        if (bs == beginSeq) return gGroups[mid].end_seq;
        if (bs < beginSeq) lo = mid + 1u;
        else hi = mid;
    }
    return beginSeq;
}

bool group_overlaps_q(LodGroupGPU g, EditQueryBox q) {
    if ((g.flags & 2u) != 0u) return true;
    if ((g.flags & 8u) != 0u) return false;
    const float ek = (g.end_k > 0.0f) ? (g.end_k * 1.0032f + 1e-4f) : 0.0f;
    return all(q.hi >= float3(g.loX - ek, g.loY - ek, g.loZ - ek)) &&
           all(q.lo <= float3(g.hiX + ek, g.hiY + ek, g.hiZ + ek));
}

bool group_is_kept(uint groupIdx, EditQueryBox q) {
    uint cur = groupIdx;
    [loop]
    for (uint d = 0u; d < 8u && cur != 0xffffffffu; ++d) {
        const LodGroupGPU g = gGroups[cur];
        if (group_overlaps_q(g, q)) return true;
        if ((g.flags & 4u) == 0u) return false;
        cur = g.parent_idx;
    }
    return (cur == 0xffffffffu);
}

void append_token_atomic(uint tok) {
    uint dst = 0u;
    InterlockedAdd(sTotalCount, 1u, dst);
    if (dst < 4096u) {
        sTokens[dst] = tok;
    } else {
        InterlockedOr(sOverflow, 4u);
    }
}

void sort_tokens_in_lds(uint gi, uint totalCount) {
    uint pow2 = 1u;
    while (pow2 < totalCount && pow2 < 4096u) pow2 <<= 1u;
    for (uint i = totalCount + gi; i < pow2; i += 512u) {
        sTokens[i] = 0x7fffffffu;
    }
    GroupMemoryBarrierWithGroupSync();

    for (uint k = 2u; k <= pow2; k <<= 1u) {
        for (uint j = k >> 1u; j > 0u; j >>= 1u) {
            for (uint i = gi; i < pow2; i += 512u) {
                const uint ixj = i ^ j;
                if (ixj > i) {
                    const bool asc = (i & k) == 0u;
                    const uint a = sTokens[i];
                    const uint b = sTokens[ixj];
                    const uint ka = a & 0x7fffffffu;
                    const uint kb = b & 0x7fffffffu;
                    if ((asc && ka > kb) || (!asc && ka < kb)) {
                        sTokens[i] = b;
                        sTokens[ixj] = a;
                    }
                }
            }
            GroupMemoryBarrierWithGroupSync();
        }
    }
}

float group_b_lo(uint seq, float3 pos, float kg, float guardPos, float orthoScale, out bool isEmpty) {
    isEmpty = false;
    const uint gIdx = gSeqToGroup[seq];
    if (gIdx == 0xffffffffu) return -1.0e20f;
    const LodGroupGPU g = gGroups[gIdx];
    if ((g.flags & 8u) != 0u) {
        isEmpty = true;
        return 1.0e20f;
    }
    if ((g.flags & 2u) != 0u) return -1.0e20f;
    const float3 gLo = float3(g.loX, g.loY, g.loZ);
    const float3 gHi = float3(g.hiX, g.hiY, g.hiZ);
    const float3 d3 = max(max(gLo - pos, pos - gHi), float3(0.0f, 0.0f, 0.0f));
    const float L2 = length(d3);
    const float subK = max(0.0f, asfloat(g.pad0));
    if (L2 <= guardPos + subK) return -1.0e20f;
    return next_dn2(max(0.0f, (L2 - subK - guardPos) / orthoScale));
}

void mark_bit(inout uint words[16], uint idx) {
    if (idx < 512u) {
        words[idx >> 5] |= (1u << (idx & 31u));
    }
}

bool test_bit(const uint words[16], uint idx) {
    if (idx < 512u) {
        return (words[idx >> 5] & (1u << (idx & 31u))) != 0u;
    }
    return true;
}

[numthreads(512, 1, 1)]
void CSMain(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex) {
    if (gi == 0u) {
        const LodBakeJobGPU job = gBakeJobs[gid.x];
        sValidJob = (job.meta_idx != 0xffffffffu) ? 1u : 0u;
        sEditCount = 0u;
        sTotalCount = 0u;
        sProgOffset = 0u;
        sOverflow = 0u;
        const float B0 = lod_band_width(job.level);
        sWPosCur = B0;
        sWNegCur = B0;
        sWQueryCur = B0;
        sConverged = 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    if (sValidJob == 0u) return;

    const LodBakeJobGPU job = gBakeJobs[gid.x];
    const float h = lod_cell_spacing(job.level);
    const float B = lod_band_width(job.level);
    const float3 bMin = float3(job.brick_x, job.brick_y, job.brick_z) * (float(lod_brick_cells) * h);
    const float3 bMax = float3(job.brick_x + 1, job.brick_y + 1, job.brick_z + 1) * (float(lod_brick_cells) * h);
    const float maxAbs = max(max(abs(bMin.x), abs(bMax.x)),
                             max(max(abs(bMin.y), abs(bMax.y)), max(abs(bMin.z), abs(bMax.z))));

    // Exact 8x8x8 brick voxel grid assignment for thread gi (0..511), matching lod_bake_bricks_cs
    const uint lx = gi & 7u;
    const uint ly = (gi >> 3) & 7u;
    const uint lz = gi >> 6;
    const float3 pos = (float3(job.brick_x, job.brick_y, job.brick_z) * float(lod_brick_cells) +
                        float3(float(lx), float(ly), float(lz))) * h;
    const float maxAbsPos = max(abs(pos.x), max(abs(pos.y), abs(pos.z)));
    const float guardPos = max(1e-4f, 64.0f * 1.1920929e-7f * maxAbsPos);
    const float orthoScale = 1.0032f;

    [loop]
    for (uint iter = 0u; iter < 16u; ++iter) {
        const float W_pos_cur = sWPosCur;
        const float W_neg_cur = sWNegCur;
        const float W_query_cur = sWQueryCur;
        const float W_query = max(max(W_pos_cur, W_neg_cur), W_query_cur);
        const float pad = W_query * orthoScale + max(1e-4f, 64.0f * 1.1920929e-7f * (maxAbs + W_query)) + 1e-4f;

        EditQueryBox q;
        q.lo = bMin - float3(pad, pad, pad);
        q.hi = bMax + float3(pad, pad, pad);

        if (gi == 0u) {
            sOverflow = 0u;
            sRedQueryBits = asuint(W_query_cur);
            uint count = 0u;
            EditBVHCursor cursor;
            edit_bvh_begin(cursor, gCfg.bvhNodeCount);
            uint editIdx = 0u;
            [loop]
            while (edit_bvh_next(gBvhData, gCfg.bvhNodeCount, gCfg.editCount,
                                 gCfg.bvhIndicesOffset, gCfg.bvhBoundsOffset, q, cursor, editIdx)) {
                if (count < 4096u) {
                    const uint seq = gEditToSeq[editIdx];
                    sTokens[count] = (seq << 2) | 1u;
                } else {
                    sOverflow |= 2u;
                }
                ++count;
            }
            if (cursor.status != 0u) sOverflow |= 1u;

            if (gCfg.tailBvhNodeCount > 0u) {
                EditBVHCursor tailCursor;
                edit_bvh_begin(tailCursor, gCfg.tailBvhNodeCount);
                uint tailIdx = 0u;
                [loop]
                while (edit_bvh_next(gTailBvhData, gCfg.tailBvhNodeCount, gCfg.tailBvhEditCount,
                                     gCfg.tailBvhIndicesOffset, gCfg.tailBvhBoundsOffset, q, tailCursor, tailIdx)) {
                    if (count < 4096u) {
                        const uint seq = gTailEditToSeq[tailIdx];
                        sTokens[count] = (seq << 2) | 1u;
                    } else {
                        sOverflow |= 2u;
                    }
                    ++count;
                }
                if (tailCursor.status != 0u) sOverflow |= 1u;
            }

            for (uint u = 0u; u < gCfg.unindexedCount; ++u) {
                if (count < 4096u) {
                    sTokens[count] = (gUnindexedSeqs[u] << 2) | 1u;
                } else {
                    sOverflow |= 2u;
                }
                ++count;
            }
            sEditCount = min(count, 4096u);
            sTotalCount = sEditCount;
        }
        if (gi < 128u) {
            sGlobalAlive[gi] = 0u;
            sGlobalReset[gi] = 0u;
        }
        GroupMemoryBarrierWithGroupSync();

        if (gCfg.intersectCount > 0u && sEditCount > 1u) {
            sort_tokens_in_lds(gi, sEditCount);
        }

        // Prune structural groups across 512 threads
        for (uint gIdx = gi; gIdx < gCfg.structCount; gIdx += 512u) {
            const LodGroupGPU g = gGroups[gIdx];
            const bool overlaps = group_overlaps_q(g, q);
            bool emitPair = overlaps;
            bool emitReset = false;
            if (!overlaps) {
                const bool parentKept = group_is_kept(g.parent_idx, q);
                if ((g.flags & 1u) != 0u && parentKept) {
                    emitReset = true;
                } else if ((g.flags & 4u) != 0u && parentKept) {
                    emitPair = true;
                }
            }
            if (emitPair) {
                append_token_atomic((g.begin_seq << 2) | 0u);
                const uint eFlag = (overlaps && g.end_k > 0.0f) ? 0x80000000u : 0u;
                append_token_atomic((g.end_seq << 2) | 2u | eFlag);
            } else if (emitReset) {
                append_token_atomic((g.begin_seq << 2) | 3u);
            }
        }
        GroupMemoryBarrierWithGroupSync();

        // Check BVH-indexed Intersect edits
        for (uint iIdx = gi; iIdx < gCfg.intersectCount; iIdx += 512u) {
            const uint2 iq = gIntersectSeqs[iIdx];
            if (!contains_edit_seq(sEditCount, (iq.x << 2) | 1u)) {
                if (group_is_kept(iq.y, q)) {
                    append_token_atomic((iq.x << 2) | 3u);
                }
            }
        }
        GroupMemoryBarrierWithGroupSync();

        const uint clampedTotal = min(sTotalCount, 4096u);
        if (clampedTotal > 1u) {
            sort_tokens_in_lds(gi, clampedTotal);
        }

        // Per-thread pointwise forward & backward pass at exact brick voxel pos
        uint localAlive[16];
        uint localGrow[16];
        [unroll]
        for (uint wi = 0u; wi < 16u; ++wi) {
            localAlive[wi] = 0u;
            localGrow[wi] = 0u;
        }

        {
            float a_lo[9];
            float a_hi[9];
            float wpos_d[9];
            float wneg_d[9];
            uint beginTok[9];
            bool grpLive[9];
            bool grpReset[9];

            uint d = 0u;
            a_lo[0] = 1.0e20f;
            a_hi[0] = 1.0e20f;
            wpos_d[0] = W_pos_cur;
            wneg_d[0] = W_neg_cur;
            grpLive[0] = false;
            grpReset[0] = false;
            beginTok[0] = 0u;

            [loop]
            for (uint i = 0u; i < clampedTotal; ++i) {
            const uint rawTok = sTokens[i];
            const bool tokOverlapsQ = (rawTok & 0x80000000u) != 0u;
            const uint tok = rawTok & 0x7fffffffu;
            const uint kind = tok & 3u;
            const uint seq = tok >> 2;

            if (kind == 0u) { // Begin
                if (d < 8u) {
                    ++d;
                    a_lo[d] = 1.0e20f;
                    a_hi[d] = 1.0e20f;
                    beginTok[d] = i;
                    grpLive[d] = false;
                    grpReset[d] = false;
                    const uint gIdx = gSeqToGroup[seq];
                    const uint endSeq = (gIdx != 0xffffffffu) ? gGroups[gIdx].end_seq : find_group_end_seq(seq);
                    const uint4 endInst = gInstructions.Load4(endSeq * 20u);
                    const uint op_g = endInst.z;
                    const float kg = asfloat(gInstructions.Load(endSeq * 20u + 16u));
                    if (op_g == sdf_op_Difference || op_g == sdf_op_Inset) {
                        wpos_d[d] = next_up2(wneg_d[d - 1u] + kg);
                        wneg_d[d] = next_up2(wpos_d[d - 1u] + kg);
                    } else {
                        wpos_d[d] = next_up2(wpos_d[d - 1u] + kg);
                        wneg_d[d] = next_up2(wneg_d[d - 1u] + kg);
                    }
                }
            } else if (kind == 3u) { // ResetToPositiveBand
                a_lo[d] = 1.0e20f;
                a_hi[d] = 1.0e20f;
                grpReset[d] = true;
                InterlockedOr(sGlobalReset[i >> 5], 1u << (i & 31u));
            } else if (kind == 1u) { // Edit
                const uint editIdx = gInstructions.Load(seq * 20u + 4u);
                const uint4 hdr = gEdits.Load4(editIdx * 128u);
                const uint op = hdr.y;
                const uint blend = hdr.z;
                const float ek = asfloat(hdr.w);

                const float3 eLo = asfloat(gAllBounds.Load3(editIdx * 24u));
                const float3 eHi = asfloat(gAllBounds.Load3(editIdx * 24u + 12u));
                const bool isBounded = (eLo.x > -1.0e19f) && (eHi.x < 1.0e19f);

                float b_lo = -1.0e20f;
                if (isBounded) {
                    const float3 d3 = max(max(eLo - pos, pos - eHi), float3(0.0f, 0.0f, 0.0f));
                    const float L2 = length(d3);
                    if (L2 > guardPos) {
                        b_lo = next_dn2(ek + max(0.0f, (L2 - guardPos) / orthoScale));
                    }
                }

                bool dead = false;
                bool resetMe = false;
                if (op == sdf_op_Union) {
                    dead = (b_lo >= next_up2(min(a_hi[d], wpos_d[d]) + ek));
                } else if (op == sdf_op_Difference) {
                    dead = (b_lo >= next_up2(min(-a_lo[d], wneg_d[d]) + ek));
                } else if (op == sdf_op_Inset) {
                    dead = (ek <= 0.0f) || (b_lo >= next_up2(min(-a_lo[d], wneg_d[d]) + ek));
                } else if (op == sdf_op_Replace) {
                    dead = true;
                } else { // Intersect
                    if (b_lo >= next_up2(max(a_hi[d], wpos_d[d]) + ek)) {
                        resetMe = true;
                    }
                }

                if (resetMe) {
                    a_lo[d] = 1.0e20f;
                    a_hi[d] = 1.0e20f;
                    grpReset[d] = true;
                    InterlockedOr(sGlobalReset[i >> 5], 1u << (i & 31u));
                    continue;
                }
                if (dead) continue;

                const float d_val = eval_edit_world_sel(hdr.x, editIdx, pos);
                const float b_lo_eval = max(b_lo, next_dn2(d_val));
                const float b_hi = min(1.0e20f, next_up2(d_val));
                if (op == sdf_op_Intersect && b_hi <= next_dn2(a_lo[d] - ek)) {
                    continue;
                }

                if (i < 512u) {
                    mark_bit(localAlive, i);
                } else {
                    InterlockedOr(sGlobalAlive[i >> 5], 1u << (i & 31u));
                }
                grpLive[d] = true;

                if (ek > 0.0f && i < 512u) {
                    if (op == sdf_op_Union) {
                        if (d == 0u ? (a_hi[0] > -B) : true) mark_bit(localGrow, i);
                    } else {
                        if (d == 0u ? (a_lo[0] < B) : true) mark_bit(localGrow, i);
                    }
                }
                apply_interval_op(op, blend, a_lo[d], a_hi[d], b_lo_eval, b_hi, ek);
            } else if (kind == 2u) { // End
                if (d == 0u) continue;
                const float op_lo = a_lo[d];
                const float op_hi = a_hi[d];
                const bool hasContent = grpLive[d] || grpReset[d];
                const uint btok = beginTok[d];
                --d;

                const uint4 endInst = gInstructions.Load4(seq * 20u);
                const uint op_g = endInst.z;
                const uint blend_g = endInst.w;
                const float kg = asfloat(gInstructions.Load(seq * 20u + 16u));

                if (!hasContent) {
                    if (op_g == sdf_op_Intersect) {
                        a_lo[d] = 1.0e20f;
                        a_hi[d] = 1.0e20f;
                        grpReset[d] = true;
                        InterlockedOr(sGlobalReset[i >> 5], 1u << (i & 31u));
                    } else if (tokOverlapsQ && kg > 0.0f && i < 512u && op_g != sdf_op_Replace) {
                        if (op_g == sdf_op_Union) {
                            if (d == 0u ? (a_hi[0] > -B) : true) mark_bit(localGrow, i);
                        } else {
                            if (d == 0u ? (a_lo[0] < B) : true) mark_bit(localGrow, i);
                        }
                    }
                    continue;
                }

                bool deadG = false;
                bool resetG = false;
                if (op_g == sdf_op_Union) {
                    deadG = (op_lo >= next_up2(min(a_hi[d], wpos_d[d]) + kg));
                } else if (op_g == sdf_op_Difference) {
                    deadG = (op_lo >= next_up2(min(-a_lo[d], wneg_d[d]) + kg));
                } else if (op_g == sdf_op_Inset) {
                    deadG = (kg <= 0.0f) || (op_lo >= next_up2(min(-a_lo[d], wneg_d[d]) + kg));
                } else if (op_g == sdf_op_Replace) {
                    deadG = true;
                } else {
                    if (op_lo >= next_up2(max(a_hi[d], wpos_d[d]) + kg)) {
                        resetG = true;
                    } else if (op_hi <= next_dn2(a_lo[d] - kg)) {
                        deadG = true;
                    }
                }
                if (resetG) {
                    a_lo[d] = 1.0e20f;
                    a_hi[d] = 1.0e20f;
                    grpReset[d] = true;
                    InterlockedOr(sGlobalReset[i >> 5], 1u << (i & 31u));
                    continue;
                }
                if (deadG) continue;

                if (btok < 512u) mark_bit(localAlive, btok);
                else InterlockedOr(sGlobalAlive[btok >> 5], 1u << (btok & 31u));
                if (i < 512u) mark_bit(localAlive, i);
                else InterlockedOr(sGlobalAlive[i >> 5], 1u << (i & 31u));
                grpLive[d] = true;

                if (kg > 0.0f && i < 512u) {
                    if (op_g == sdf_op_Union) {
                        if (d == 0u ? (a_hi[0] > -B) : true) mark_bit(localGrow, i);
                    } else {
                        if (d == 0u ? (a_lo[0] < B) : true) mark_bit(localGrow, i);
                    }
                }
                apply_interval_op(op_g, blend_g, a_lo[d], a_hi[d], op_lo, op_hi, kg);
            }
        }
        }

        const uint wordCount = min((clampedTotal + 31u) >> 5, 16u);
        for (uint wi = 0u; wi < wordCount; ++wi) {
            if (localAlive[wi] != 0u) InterlockedOr(sGlobalAlive[wi], localAlive[wi]);
        }
        GroupMemoryBarrierWithGroupSync();

        // Backward sensitivity pass at voxel pos (scalar group stack avoids register spill)
        float wp[9];
        float wn[9];
        wp[0] = B;
        wn[0] = B;
        float wpPeak = B;
        float wnPeak = B;
        float qPeak = B;
        float stackK = 0.0f;
        uint swapBits = 0u;
        uint swapParity = 0u;
        uint bd = 0u;

        for (int ri = int(clampedTotal) - 1; ri >= 0; --ri) {
            const uint ui = uint(ri);
            const uint rawTok = sTokens[ui];
            const bool tokOverlapsQ = (rawTok & 0x80000000u) != 0u;
            const uint tok = rawTok & 0x7fffffffu;
            const uint kind = tok & 3u;
            const uint seq = tok >> 2;
            const bool isAlive = (ui < 512u)
                ? test_bit(localAlive, ui)
                : ((sGlobalAlive[ui >> 5] & (1u << (ui & 31u))) != 0u);

            if (kind == 2u) { // End
                const uint4 endInst = gInstructions.Load4(seq * 20u);
                const uint op_g = endInst.z;
                const float kg = asfloat(gInstructions.Load(seq * 20u + 16u));
                if (bd < 8u) {
                    const float wp_p = wp[bd];
                    const float wn_p = wn[bd];
                    const bool growBit = (ui >= 512u || test_bit(localGrow, ui));
                    const bool canGrowG = isAlive
                        ? (op_g == sdf_op_Union ? growBit : (growBit || op_g == sdf_op_Inset))
                        : (tokOverlapsQ && growBit);
                    if (kg > 0.0f && canGrowG) {
                        bool grpEmpty = false;
                        const float b_lo_g = group_b_lo(seq, pos, kg, guardPos, orthoScale, grpEmpty);
                        if (!grpEmpty) {
                            if (op_g == sdf_op_Union) {
                                const float lim = next_up2(wp[bd] + kg);
                                if (b_lo_g < lim && lim > wp[bd]) {
                                    if (bd > 0u) {
                                        qPeak = max(qPeak, lim);
                                        const float pNeed = next_up2(max(B, lim - stackK) + max(0.0f, lim) * 1e-6f);
                                        if (swapParity != 0u) wnPeak = max(wnPeak, pNeed);
                                        else wpPeak = max(wpPeak, pNeed);
                                    }
                                    wp[bd] = lim;
                                }
                            } else if (op_g != sdf_op_Replace) {
                                const float lim = next_up2(wn[bd] + kg);
                                if ((op_g == sdf_op_Inset || b_lo_g < lim) && lim > wn[bd]) {
                                    if (bd > 0u) {
                                        qPeak = max(qPeak, lim);
                                        const float pNeed = next_up2(max(B, lim - stackK) + max(0.0f, lim) * 1e-6f);
                                        if (swapParity != 0u) wpPeak = max(wpPeak, pNeed);
                                        else wnPeak = max(wnPeak, pNeed);
                                    }
                                    wn[bd] = lim;
                                }
                            }
                        }
                    }
                    // Always descend in the backward sensitivity pass so inner edits with ek > 0
                    // (e.g. SmoothUnion inside a Union group whose End exceeded B on iter 0) still
                    // expand sWPosCur / sWQueryCur and wake up earlier siblings on the next iteration.
                    ++bd;
                    stackK += max(0.0f, kg);
                    if (op_g == sdf_op_Difference || op_g == sdf_op_Inset) {
                        wp[bd] = next_up2(wn_p + kg);
                        wn[bd] = next_up2(wp_p + kg);
                        swapBits |= (1u << bd);
                        swapParity ^= 1u;
                    } else {
                        wp[bd] = next_up2(wp_p + kg);
                        wn[bd] = next_up2(wn_p + kg);
                        swapBits &= ~(1u << bd);
                    }
                }
            } else if (kind == 0u) { // Begin
                if (bd > 0u) {
                    const uint gIdx = gSeqToGroup[seq];
                    const float kg = (gIdx != 0xffffffffu)
                        ? max(0.0f, gGroups[gIdx].end_k)
                        : max(0.0f, asfloat(gInstructions.Load(find_group_end_seq(seq) * 20u + 16u)));
                    stackK = max(0.0f, stackK - kg);
                    if ((swapBits & (1u << bd)) != 0u) {
                        swapBits &= ~(1u << bd);
                        swapParity ^= 1u;
                    }
                    --bd;
                }
            } else if (kind == 1u) { // Edit
                if (!isAlive) continue;
                const uint editIdx = gInstructions.Load(seq * 20u + 4u);
                const uint4 hdr = gEdits.Load4(editIdx * 128u);
                const uint op = hdr.y;
                const uint blend = hdr.z;
                const float ek = asfloat(hdr.w);
                if (ek > 0.0f) {
                    const bool wantGrow = (ui >= 512u || test_bit(localGrow, ui));
                    if (op == sdf_op_Union) {
                        if (wantGrow) {
                            const float lim = next_up2(wp[bd] + ek);
                            const float3 eLo = asfloat(gAllBounds.Load3(editIdx * 24u));
                            const float3 eHi = asfloat(gAllBounds.Load3(editIdx * 24u + 12u));
                            const bool bounded = (eLo.x > -1.0e19f && eHi.x < 1.0e19f);
                            float b_lo_box = -1.0e20f;
                            if (bounded) {
                                const float3 d3 = max(max(eLo - pos, pos - eHi), float3(0.0f, 0.0f, 0.0f));
                                const float L2 = length(d3);
                                if (L2 > guardPos) {
                                    b_lo_box = next_dn2(ek + max(0.0f, (L2 - guardPos) / orthoScale));
                                }
                            }
                            if (b_lo_box < lim) {
                                float b_hi = 1.0e20f;
                                float b_lo_eval = b_lo_box;
                                if (blend != sdf_blend_InvertedRound) {
                                    const float d_val = eval_edit_world_sel(hdr.x, editIdx, pos);
                                    b_lo_eval = max(b_lo_box, next_dn2(d_val));
                                    b_hi = min(1.0e20f, next_up2(d_val));
                                }
                                if (b_lo_eval < lim) {
                                    const float cap = (b_hi < 1.0e19f) ? min(lim, next_up2(b_hi + ek)) : lim;
                                    if (cap > wp[bd]) {
                                        if (bd > 0u) {
                                            qPeak = max(qPeak, cap);
                                            const float pNeed = next_up2(max(B, cap - stackK) + max(0.0f, cap) * 1e-6f);
                                            if (swapParity != 0u) wnPeak = max(wnPeak, pNeed);
                                            else wpPeak = max(wpPeak, pNeed);
                                        }
                                        wp[bd] = cap;
                                    }
                                }
                            }
                        }
                    } else if (op != sdf_op_Replace) {
                        if (wantGrow || op == sdf_op_Inset) {
                            const float lim = next_up2(wn[bd] + ek);
                            const float3 eLo = asfloat(gAllBounds.Load3(editIdx * 24u));
                            const float3 eHi = asfloat(gAllBounds.Load3(editIdx * 24u + 12u));
                            const bool bounded = (eLo.x > -1.0e19f && eHi.x < 1.0e19f);
                            float b_lo_box = -1.0e20f;
                            if (bounded) {
                                const float3 d3 = max(max(eLo - pos, pos - eHi), float3(0.0f, 0.0f, 0.0f));
                                const float L2 = length(d3);
                                if (L2 > guardPos) {
                                    b_lo_box = next_dn2(ek + max(0.0f, (L2 - guardPos) / orthoScale));
                                }
                            }
                            if (op == sdf_op_Inset || b_lo_box < lim) {
                                float b_hi = 1.0e20f;
                                float b_lo_eval = b_lo_box;
                                if (op != sdf_op_Inset && op != sdf_op_Intersect && blend != sdf_blend_InvertedRound) {
                                    const float d_val = eval_edit_world_sel(hdr.x, editIdx, pos);
                                    b_lo_eval = max(b_lo_box, next_dn2(d_val));
                                    b_hi = min(1.0e20f, next_up2(d_val));
                                }
                                if (op == sdf_op_Inset || b_lo_eval < lim) {
                                    const float cap = (op != sdf_op_Inset && op != sdf_op_Intersect &&
                                                       blend != sdf_blend_InvertedRound && b_hi < 1.0e19f)
                                        ? min(lim, next_up2(b_hi + ek)) : lim;
                                    if (cap > wn[bd]) {
                                        if (bd > 0u) {
                                            qPeak = max(qPeak, cap);
                                            const float pNeed = next_up2(max(B, cap - stackK) + max(0.0f, cap) * 1e-6f);
                                            if (swapParity != 0u) wpPeak = max(wpPeak, pNeed);
                                            else wnPeak = max(wnPeak, pNeed);
                                        }
                                        wn[bd] = cap;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        wpPeak = max(wpPeak, wp[0]);
        wnPeak = max(wnPeak, wn[0]);
        if (qPeak > W_query_cur) {
            InterlockedMax(sRedQueryBits, asuint(qPeak));
        }
        sRedPos[gi] = wpPeak;
        sRedNeg[gi] = wnPeak;
        GroupMemoryBarrierWithGroupSync();

        [unroll]
        for (uint stride = 256u; stride >= 1u; stride >>= 1u) {
            if (gi < stride) {
                sRedPos[gi] = max(sRedPos[gi], sRedPos[gi + stride]);
                sRedNeg[gi] = max(sRedNeg[gi], sRedNeg[gi + stride]);
            }
            GroupMemoryBarrierWithGroupSync();
        }

        if (gi == 0u) {
            const float wpNext = sRedPos[0];
            const float wnNext = sRedNeg[0];
            const float wqNext = max(asfloat(sRedQueryBits), max(wpNext, wnNext));
            if (wpNext <= W_pos_cur && wnNext <= W_neg_cur && wqNext <= W_query_cur) {
                sConverged = 1u;
            } else if (iter == 15u) {
                sOverflow |= 16u;
                sWPosCur = max(W_pos_cur, wpNext);
                sWNegCur = max(W_neg_cur, wnNext);
                sWQueryCur = max(W_query_cur, wqNext);
                sConverged = 1u;
            } else {
                sWPosCur = max(W_pos_cur, wpNext);
                sWNegCur = max(W_neg_cur, wnNext);
                sWQueryCur = max(W_query_cur, wqNext);
            }

            if (sConverged != 0u && sOverflow == 0u) {
                uint outCount = 0u;
                uint grpKeptMask = 0u;
                uint sd = 0u;
                for (uint i = 0u; i < clampedTotal; ++i) {
                    const uint tok = sTokens[i] & 0x7fffffffu;
                    const uint kind = tok & 3u;
                    const uint seq = tok >> 2;
                    const uint w = i >> 5;
                    const uint m = 1u << (i & 31u);
                    const bool gAlive = (sGlobalAlive[w] & m) != 0u;
                    const bool gReset = (sGlobalReset[w] & m) != 0u;

                    if (kind == 0u) { // Begin
                        const bool pOk = (sd == 0u) || ((grpKeptMask & (1u << (sd - 1u))) != 0u);
                        const bool keep = gAlive && pOk;
                        if (sd < 8u) {
                            if (keep) grpKeptMask |= (1u << sd);
                            else grpKeptMask &= ~(1u << sd);
                            ++sd;
                        }
                        if (keep) sTokens[outCount++] = tok;
                    } else if (kind == 2u) { // End
                        if (sd > 0u) --sd;
                        const bool pOk = (sd == 0u) || ((grpKeptMask & (1u << (sd - 1u))) != 0u);
                        if (pOk) {
                            if (gAlive) {
                                sTokens[outCount++] = tok;
                            } else if (gReset && sd > 0u) {
                                sTokens[outCount++] = (seq << 2) | 3u;
                            }
                        }
                    } else if (kind == 1u) { // Edit
                        const bool pOk = (sd == 0u) || ((grpKeptMask & (1u << (sd - 1u))) != 0u);
                        if (pOk) {
                            if (gAlive) {
                                sTokens[outCount++] = tok;
                            } else if (gReset && sd > 0u) {
                                sTokens[outCount++] = (seq << 2) | 3u;
                            }
                        }
                    } else if (kind == 3u) { // ResetToPositiveBand
                        const bool pOk = (sd > 0u) && ((grpKeptMask & (1u << (sd - 1u))) != 0u);
                        if (pOk && gReset) {
                            sTokens[outCount++] = tok;
                        }
                    }
                }
                sTotalCount = outCount;
            }
        }
        GroupMemoryBarrierWithGroupSync();
        if (sConverged != 0u) break;
    }

    if (gi == 0u) {
        uint total = sTotalCount;
        uint overflowed = 0u;
        if (sOverflow != 0u || total > 4096u) {
            gCounters.InterlockedOr(lod_ctr_select_overflow, sOverflow | 4u);
            total = 0u;
            overflowed = 1u;
        }
        sTotalCount = total;
        uint off = 0u;
        if (total > 0u) {
            gCounters.InterlockedAdd(lod_ctr_arena_head, total, off);
        }
        if (off + total <= gCfg.maxProgramArena) {
            sProgOffset = off;
            gBakeJobs[gid.x].prog_offset = off;
            gBakeJobs[gid.x].prog_count = total;
            gBakeJobs[gid.x].eval_band = max(max(sWPosCur, sWNegCur), sWQueryCur);
            gBakeJobs[gid.x].pad1 = overflowed;
        } else {
            gCounters.InterlockedOr(lod_ctr_select_overflow, 8u);
            sProgOffset = 0u;
            gBakeJobs[gid.x].prog_offset = 0u;
            gBakeJobs[gid.x].prog_count = 0u;
            gBakeJobs[gid.x].eval_band = B;
            gBakeJobs[gid.x].pad1 = 1u;
            sTotalCount = 0u;
        }
    }
    GroupMemoryBarrierWithGroupSync();

    for (uint i = gi; i < sTotalCount; i += 512u) {
        gTokenArena[sProgOffset + i] = sTokens[i];
    }
}
