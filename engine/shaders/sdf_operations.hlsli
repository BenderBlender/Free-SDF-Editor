#ifndef SDF_OPERATIONS_HLSLI
#define SDF_OPERATIONS_HLSLI
#include "sdf_core.hlsli"

#define SDF_OPERATION_ID(name, value) static const unsigned int sdf_op_##name = value;
#define SDF_BLEND_ID(name, value) static const unsigned int sdf_blend_##name = value;
#include "../include/sdf_operation_ids.inc"
#undef SDF_OPERATION_ID
#undef SDF_BLEND_ID

inline float sdf_apply_operation(unsigned int op, unsigned int blend, float a, float b, float k) {
    if (op > sdf_op_Replace || blend > sdf_blend_InvertedRound) return a;
    if (op == sdf_op_Replace) return a;
    if (op == sdf_op_Inset && k <= 0.0f) return a;

    bool cut = op == sdf_op_Difference || op == sdf_op_Inset;
    float operand = cut ? -b : b;
    bool join = op == sdf_op_Union;
    if (blend == sdf_blend_Smooth && op != sdf_op_Inset) {
        return join ? sdf_smooth_union(a, operand, k) : sdf_smooth_intersect(a, operand, k);
    }

    float result = join ? sdf_union(a, operand) : sdf_intersect(a, operand);
    float gap = abs(a - operand);
    if (blend != sdf_blend_None && gap < k) {
        float remaining = k - gap;
        float offset = 0.5f * remaining;
        if (blend != sdf_blend_Chamfer) {
            // Диагональный сдвиг обоих полей до круговой границы сохраняет L ≤ 1.
            // Эти формы дробей удерживают малую поправку у края области сопряжения.
            float t = gap / k;
            float root = sqrt(2.0f - t * t);
            if (blend == sdf_blend_InvertedRound) offset = remaining * (1.0f + t) / (root + t);
            else offset = remaining * (1.0f - t) / (2.0f - t + root);
        }
        result += join ? -offset : offset;
    }
    // Врезка снимает с исходного тела слой не глубже k, в том числе при жёсткой кромке.
    return op == sdf_op_Inset ? min(a + k, result) : result;
}
#endif
