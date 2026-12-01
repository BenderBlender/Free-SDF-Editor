#include "brick_cache.hlsli"
#include "sdf_core.hlsli"
#ifndef SDF_BAKE_BASIC_ONLY
StructuredBuffer<float4> gContours : register(t4);
#define SDF_HAS_CONTOURS_BUFFER 1
#define SDF_CONTOUR_LOAD(idx) gContours[idx]
#endif
#include "sdf_transform.hlsli"
#include "sdf_dispatch.hlsli"
#include "sdf_operations.hlsli"

ByteAddressBuffer gEdits : register(t0);
ByteAddressBuffer gInstructions : register(t1);
StructuredBuffer<LodBakeJobGPU> gBakeJobs : register(t2);
StructuredBuffer<uint> gTokenArena : register(t3);

RWTexture3D<float> gAtlasOut : register(u0);
globallycoherent RWStructuredBuffer<BrickMetaGPU> gBrickMeta : register(u1);
RWStructuredBuffer<uint> gBrickLRU : register(u2);
RWStructuredBuffer<uint> gFreeSlotStack : register(u3);
RWByteAddressBuffer gCounters : register(u4);
RWStructuredBuffer<uint> gBrickBakeFrame : register(u5);
RWStructuredBuffer<float> gBrickEvalBand : register(u6);

ConstantBuffer<LodBakeConstants> gCfg : register(b0);

float eval_band_for_level(uint level) {
    switch (level) {
    case 0u:  return gCfg.evalBand0;
    case 1u:  return gCfg.evalBand1;
    case 2u:  return gCfg.evalBand2;
    case 3u:  return gCfg.evalBand3;
    case 4u:  return gCfg.evalBand4;
    case 5u:  return gCfg.evalBand5;
    case 6u:  return gCfg.evalBand6;
    case 7u:  return gCfg.evalBand7;
    case 8u:  return gCfg.evalBand8;
    case 9u:  return gCfg.evalBand9;
    default:  return gCfg.evalBand10;
    }
}

float eval_edit_world(uint primType, uint editIdx, float3 position) {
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

groupshared int sMin[512];
groupshared int sMax[512];
groupshared uint sReclaimSlot;

[numthreads(8, 8, 8)]
void CSMain(uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID, uint gi : SV_GroupIndex) {
    const LodBakeJobGPU job = gBakeJobs[gid.x];
    if (job.meta_idx == 0xffffffffu) return;
    if (job.pad1 != 0u) {
        if (gi == 0u) {
            const uint prevS = gBrickMeta[job.meta_idx].slot_state_sign;
            const bool pinned = unpack_brick_pinned(prevS);
            if (job.atlas_slot != lod_no_slot) {
                uint pushPos = 0u;
                gCounters.InterlockedAdd(lod_ctr_free_slot_top, 1u, pushPos);
                gFreeSlotStack[pushPos] = job.atlas_slot;
            }
            if (pinned) {
                gCounters.InterlockedOr(lod_ctr_select_overflow, 16u);
            }
            gBrickMeta[job.meta_idx].slot_state_sign =
                pack_brick_slot_state(lod_no_slot, lod_sign_may_contain, true, lod_state_locked, pinned) |
                (prevS & lod_meta_has_child_hint_bit);
            gBrickLRU[job.meta_idx] = gCfg.frameIndex;
        }
        return;
    }

    const float h = lod_cell_spacing(job.level);
    const float B = lod_band_width(job.level);
    const float W = max(B, job.eval_band);
    const float seed = max(1.0e20f, W);

    const int3 latticeBase = int3(job.brick_x, job.brick_y, job.brick_z) * int(lod_brick_cells);
    const float3 pos = float3(latticeBase + int3(gtid)) * h;

    float field[9];
    uint depth = 0u;
    field[0] = seed;
    bool validEval = true;

    for (uint i = 0u; i < job.prog_count; ++i) {
        const uint tok = gTokenArena[job.prog_offset + i];
        const uint kind = tok & 3u;
        const uint seq = tok >> 2;
        if (kind == 0u) { // Begin
            if (depth == 8u) { validEval = false; break; }
            field[++depth] = seed;
        } else if (kind == 3u) { // ResetToPositiveBand
            if (depth == 0u) { validEval = false; break; }
            field[depth] = seed;
        } else {
            const uint instAddr = seq * 20u;
            const uint editIdx = gInstructions.Load(instAddr + 4u);
            uint op = 0u;
            uint blend = 0u;
            float k = 0.0f;
            float operand = seed;
            if (kind == 1u) { // Edit
                const uint4 hdr = gEdits.Load4(editIdx * 128u);
                op = hdr.y;
                blend = hdr.z;
                k = asfloat(hdr.w);
                operand = eval_edit_world(hdr.x, editIdx, pos);
            } else { // End (kind == 2)
                if (depth == 0u) { validEval = false; break; }
                op = gInstructions.Load(instAddr + 8u);
                blend = gInstructions.Load(instAddr + 12u);
                k = asfloat(gInstructions.Load(instAddr + 16u));
                operand = field[depth--];
            }
            precise float d = sdf_apply_operation(op, blend, field[depth], operand, k);
            if (isnan(operand) || isnan(d)) { validEval = false; break; }
            field[depth] = d;
        }
    }

    const float dist = (validEval && depth == 0u) ? clamp(field[0], -B, B) : W;
    const float normVal = (validEval && depth == 0u && isfinite(dist)) ? clamp(dist / B, -1.0f, 1.0f) : 1.0f;
    const int code = (validEval && depth == 0u && isfinite(dist)) ? int(round(normVal * 32767.0f)) : 32767;

    sMin[gi] = code;
    sMax[gi] = code;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 256u; stride >= 1u; stride >>= 1u) {
        if (gi < stride) {
            sMin[gi] = min(sMin[gi], sMin[gi + stride]);
            sMax[gi] = max(sMax[gi], sMax[gi + stride]);
        }
        GroupMemoryBarrierWithGroupSync();
    }

    const int mn = sMin[0];
    const int mx = sMax[0];
    const uint sign = (mn > 0) ? lod_sign_positive : ((mx < 0) ? lod_sign_negative : lod_sign_may_contain);
    const bool inBand = (mn < 32767) && (mx > -32767);

    // Only surface-crossing bricks keep a physical Texture3D 8^3 slot.
    if (sign == lod_sign_may_contain && job.atlas_slot != lod_no_slot) {
        const uint3 atlasBase = unpack_atlas_base(job.atlas_slot, gCfg.slotShiftX, gCfg.slotMaskX,
                                                  gCfg.slotShiftY, gCfg.slotMaskY);
        gAtlasOut[atlasBase + gtid] = normVal;
    }

    if (gi == 0u) {
        uint finalSlot = job.atlas_slot;
        if (sign != lod_sign_may_contain && job.atlas_slot != lod_no_slot) {
            uint pushPos = 0u;
            gCounters.InterlockedAdd(lod_ctr_free_slot_top, 1u, pushPos);
            gFreeSlotStack[pushPos] = job.atlas_slot;
            finalSlot = lod_no_slot;
        }
        const uint prevS = gBrickMeta[job.meta_idx].slot_state_sign;
        const bool pinned = unpack_brick_pinned(prevS);
        const uint hintBit = ((prevS & lod_meta_has_child_hint_bit) != 0u || (job.pad0 & 1u) != 0u)
                             ? lod_meta_has_child_hint_bit : 0u;
        gBrickMeta[job.meta_idx].minmax_packed = pack_minmax_i16(mn, mx);
        gBrickLRU[job.meta_idx] = gCfg.frameIndex;
        gBrickBakeFrame[job.meta_idx] = gCfg.frameIndex;
        gBrickEvalBand[job.meta_idx] = W;
        gCounters.InterlockedMax(lod_ctr_last_bake_frame, gCfg.frameIndex);
        DeviceMemoryBarrier();
        gBrickMeta[job.meta_idx].slot_state_sign =
            pack_brick_slot_state(finalSlot, sign, inBand, lod_state_valid, pinned) | hintBit;
    }
}
