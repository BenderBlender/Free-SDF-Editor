#ifndef SDF_BRICK_PROGRAM_HLSLI
#define SDF_BRICK_PROGRAM_HLSLI
#include "sdf_transform.hlsli"
#include "sdf_operations.hlsli"

// Раскладка исходной правки закреплена static_assert в sdf_types.h.
float brick_operand(ByteAddressBuffer data, uint offset, uint type, float3 position) {
    SdfTransform pose;
    pose.to_local_x = asfloat(data.Load4(offset + 16));
    pose.to_local_y = asfloat(data.Load4(offset + 32));
    pose.to_local_z = asfloat(data.Load4(offset + 48));
    pose.origin_scale = asfloat(data.Load4(offset + 64));
    float params[8];
    [unroll] for (uint i = 0; i < 8; ++i) params[i] = asfloat(data.Load(offset + 80 + 4 * i));
    const uint pad2 = data.Load(offset + 124);
    return sdf_eval_primitive_world_edit(type, position, pose, params, pad2);
}

// Рабочая полоса резервирует последующие сопряжения. Зажим накопителя сразу
// в полосу хранения меняет форму; сырой операнд также нельзя ограничивать.
float eval_brick_program(ByteAddressBuffer data, uint editCount, uint offset, uint count,
                         float3 position, float band, float evaluationBand) {
    float field[9];
    uint depth = 0;
    field[0] = evaluationBand;
    [loop] for (uint i = 0; i < count; ++i) {
        uint address = offset + 20 * i;
        uint4 command = data.Load4(address);
        if (command.x == 0) {
            if (depth == 8) return asfloat(0x7fc00000u);
            field[++depth] = evaluationBand;
        } else if (command.x == 3) {
            field[depth] = evaluationBand;
        } else {
            uint op, blend;
            float k, operand;
            if (command.x == 1) {
                if (command.y >= editCount) return asfloat(0x7fc00000u);
                uint base = 128 * command.y;
                uint4 edit = data.Load4(base);
                op = edit.y;
                blend = edit.z;
                k = asfloat(edit.w);
                operand = brick_operand(data, base, edit.x, position);
            } else if (command.x == 2 && depth > 0) {
                op = command.z;
                blend = command.w;
                k = asfloat(data.Load(address + 16));
                operand = field[depth--];
            } else {
                return asfloat(0x7fc00000u);
            }
            precise float d = sdf_apply_operation(op, blend, field[depth], operand, k);
            if (isnan(operand) || isnan(d)) return asfloat(0x7fc00000u);
            field[depth] = clamp(d, -evaluationBand, evaluationBand);
        }
    }
    return depth == 0 ? clamp(field[0], -band, band) : asfloat(0x7fc00000u);
}
#endif
