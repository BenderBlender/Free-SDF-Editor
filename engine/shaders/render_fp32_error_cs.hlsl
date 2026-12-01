#include "brick_cache.hlsli"
#include "sdf_core.hlsli"
StructuredBuffer<float4> gContours : register(t4);
#define SDF_HAS_CONTOURS_BUFFER 1
#define SDF_CONTOUR_LOAD(idx) gContours[idx]
#include "sdf_transform.hlsli"
#include "sdf_dispatch.hlsli"
#include "sdf_operations.hlsli"

// Evaluates exact CSG distance at hitWorld = rayO + hitT * rayD on a 1/16 Bayer
// sample (or full-frame when lod_flag_error_full is set) and compares residual
// |f(hitWorld)| against pixel footprint pxWorld.
// Never mixed into render_fp32_lod.hlsl to keep primary VGPR count low.

ByteAddressBuffer gDiagIn : register(t0);
ByteAddressBuffer gEdits : register(t1);
ByteAddressBuffer gBvhData : register(t2);
ByteAddressBuffer gInstructions : register(t3);

RWTexture2D<unorm float4> gFrameOut : register(u0);
RWByteAddressBuffer gCounters : register(u1);

cbuffer ErrorConstants : register(b0) {
    LodRenderConstants gFrame;
    uint gEditCount;
    uint gInstCount;
    uint gBvhBoundsOffset;
    float gEvalBand;
};

float eval_edit_world_err(uint editIdx, float3 position) {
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
    return sdf_eval_primitive_world_edit(header.x, position, pose, params, pad2);
}

bool point_in_edit_dist(uint editIdx, float3 p, float currentField, uint op) {
    if (op == sdf_op_Replace) return false;
    const uint off = gBvhBoundsOffset + editIdx * 24u;
    const float3 lo = asfloat(gBvhData.Load3(off));
    const float3 hi = asfloat(gBvhData.Load3(off + 12u));
    if (lo.x <= -1.0e19f || hi.x >= 1.0e19f) return true;
    const float maxAbsP = max(max(abs(p.x), abs(p.y)), abs(p.z));
    const float guard = max(1e-4f, 64.0f * 1.1920929e-7f * maxAbsP);
    const float fBound = (op == sdf_op_Union)
                             ? (currentField + guard)
                             : ((op == sdf_op_Difference || op == sdf_op_Inset) ? (-currentField + guard) : 1.0e20f);
    if (fBound >= 1.0e19f) return true;
    const float thr = guard + 1.0032f * max(0.0f, fBound);
    const float3 d3 = max(max(lo - p, p - hi), float3(0.0f, 0.0f, 0.0f));
    const float maxD = max(d3.x, max(d3.y, d3.z));
    if (maxD > thr) return false;
    const float d2 = dot(d3, d3);
    return (fBound > 0.0f) ? (d2 < thr * thr) : (d2 <= thr * thr);
}

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID) {
    const bool fullFrame = (gFrame.flags & lod_flag_error_full) != 0u;
    uint px = dtid.x;
    uint py = dtid.y;
    if (!fullFrame) {
        const uint bx = gFrame.frameIndex & 3u;
        const uint by = (gFrame.frameIndex >> 2) & 3u;
        px = dtid.x * 4u + bx;
        py = dtid.y * 4u + by;
    }
    if (px >= gFrame.width || py >= gFrame.height) return;

    const uint flatPixel = py * gFrame.width + px;
    const uint4 diag = gDiagIn.Load4(flatPixel * 16u);
    const uint hitStatus = diag.z >> 28;
    if (hitStatus == 0u) return;

    const float hitT = asfloat(diag.y);
    const uint hitLevel = (diag.z >> 24) & 0xfu;
    const float3 camEye = float3(gFrame.eyeX, gFrame.eyeY, gFrame.eyeZ);
    const float3 camRight = float3(gFrame.rightX, gFrame.rightY, gFrame.rightZ);
    const float3 camUp = float3(gFrame.upX, gFrame.upY, gFrame.upZ);
    const float3 camForward = float3(gFrame.forwardX, gFrame.forwardY, gFrame.forwardZ);

    const float nx = 2.0f * (float(px) + 0.5f) / float(gFrame.width) - 1.0f;
    const float ny = 1.0f - 2.0f * (float(py) + 0.5f) / float(gFrame.height);
    float3 rayO = camEye;
    float3 rayD = camForward;
    if (gFrame.orthoMode != 0u) {
        rayO = mad(camRight, nx * gFrame.projScaleX, mad(camUp, ny * gFrame.projScaleY, camEye));
    } else {
        rayD = mad(camRight, nx * gFrame.projScaleX, mad(camUp, ny * gFrame.projScaleY, camForward));
    }

    const float3 hitWorld = mad(hitT, rayD, rayO);
    const float h = lod_cell_spacing(hitLevel);
    const float W = max(gEvalBand, max(16.0f * h, 4.0f));
    const float seed = max(1.0e20f, W);

    float stack[8];
    uint depth = 0u;
    float curField = seed;

    [loop]
    for (uint seq = 0u; seq < gInstCount; ++seq) {
        const uint instAddr = seq * 20u;
        const uint4 inst = gInstructions.Load4(instAddr);
        const uint kind = inst.x;
        if (kind == 0u) { // Begin
            if (depth < 8u) {
                stack[depth++] = curField;
                curField = seed;
            }
        } else if (kind == 3u) { // Reset
            curField = seed;
        } else if (kind == 1u) { // Edit
            const uint editIdx = inst.y;
            if (editIdx < gEditCount) {
                const uint4 hdr = gEdits.Load4(editIdx * 128u);
                if (point_in_edit_dist(editIdx, hitWorld, curField, hdr.y)) {
                    const float operand = eval_edit_world_err(editIdx, hitWorld);
                    curField = sdf_apply_operation(hdr.y, hdr.z, curField, operand, asfloat(hdr.w));
                } else if (hdr.y == sdf_op_Intersect) {
                    curField = seed;
                }
            }
        } else if (kind == 2u) { // End
            if (depth > 0u) {
                const float k = asfloat(gInstructions.Load(instAddr + 16u));
                const float operand = curField;
                curField = sdf_apply_operation(inst.z, inst.w, stack[--depth], operand, k);
            }
        }
    }

    const float errWorld = abs(curField);
    const float dCam = (gFrame.orthoMode != 0u) ? 1.0f : max(dot(hitWorld - camEye, camForward), 0.01f);
    const float pxWorld = max((2.0f * dCam * gFrame.projScaleX) / float(gFrame.width), 1e-6f);
    const float errPx = errWorld / pxWorld;

    gCounters.InterlockedAdd(lod_ctr_error_checked, 1u);
    if (errPx <= 0.5f) {
        gCounters.InterlockedAdd(lod_ctr_error_within_half, 1u);
    }

    if ((gFrame.flags & lod_debug_mask) == lod_debug_error) {
        float3 ecol = float3(0.12f, 0.85f, 0.25f);
        if (errPx > 0.5f) {
            ecol = float3(0.96f, 0.16f, 0.16f);
        } else if (errPx > 0.2f) {
            const float t = saturate((errPx - 0.2f) / 0.3f);
            ecol = lerp(float3(0.12f, 0.85f, 0.25f), float3(0.98f, 0.82f, 0.12f), t);
        }
        gFrameOut[uint2(px, py)] = float4(ecol, 1.0f);
    }
}
