#include "sdf_primitives_cpu.h"
#include "sdf_core_cpu.h"

// Публичные функции лепки используют те же формулы, что и заполнение кирпичей на GPU.
float sd_box_cpu(hlslpp::float3 p, hlslpp::float3 b) {
    return sdf_box(p, b);
}

float sd_cylinder_cpu(hlslpp::float3 p, float r, float h) {
    return sdf_capped_cylinder_y(p, r, h);
}

float sd_torus_cpu(hlslpp::float3 p, float R, float r) {
    return sdf_torus_xz(p, R, r);
}

float op_union_smooth_cpu(float d1, float d2, float k) {
    return sdf_smooth_union(d1, d2, k);
}

float op_intersect_smooth_cpu(float d1, float d2, float k) {
    return sdf_smooth_intersect(d1, d2, k);
}

float op_difference_smooth_cpu(float d1, float d2, float k) {
    return sdf_smooth_subtract(d1, d2, k);
}
