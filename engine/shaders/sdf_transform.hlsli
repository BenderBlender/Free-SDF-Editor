#ifndef SDF_TRANSFORM_HLSLI
#define SDF_TRANSFORM_HLSLI
#include "sdf_dispatch.hlsli"

// Четыре 16-байтовых блока совпадают с sdf_engine::Transform.
struct SdfTransform {
    float4 to_local_x;
    float4 to_local_y;
    float4 to_local_z;
    float4 origin_scale;
};

inline float3 sdf_apply_transform(float3 world, SdfTransform pose) {
    float3 offset = (world - pose.origin_scale.xyz) * float(pose.to_local_x.w);
    return float3(dot(pose.to_local_x.xyz, offset), dot(pose.to_local_y.xyz, offset),
                  dot(pose.to_local_z.xyz, offset));
}

inline float sdf_eval_primitive_world(unsigned int type, float3 world, SdfTransform pose, const float params[8]) {
    // Для неизвестной формы маркер пустоты сохраняется при любом масштабе.
    if (type > sdf_type_Gear) return 3.402823466e38f;
    float local_distance = sdf_eval_primitive(type, sdf_apply_transform(world, pose), params);
    return local_distance * float(pose.origin_scale.w);
}

inline float sdf_unpack_shell_half_u12(unsigned int pad2) {
    unsigned int u = (pad2 >> 20u) & 0x0FFFu;
    return (u != 0u) ? asfloat((u + 0x3800u) << 16u) : 0.0f;
}

inline float sdf_apply_shell(float world_d, unsigned int pad2) {
    float h = sdf_unpack_shell_half_u12(pad2);
    return (h > 0.0f) ? (abs(world_d + h) - h) : world_d;
}

inline float sdf_eval_primitive_world_edit(unsigned int type, float3 world, SdfTransform pose,
                                           const float params[8], unsigned int pad2) {
    float d = sdf_eval_primitive_world(type, world, pose, params);
    return sdf_apply_shell(d, pad2);
}
#endif
