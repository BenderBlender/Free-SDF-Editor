// sdf_primitives_cpu.h — CPU-only SDF function declarations
#pragma once
#include <hlsl++.h>

// Primitives
float sd_box_cpu(hlslpp::float3 p, hlslpp::float3 b);
float sd_cylinder_cpu(hlslpp::float3 p, float r, float h);
float sd_torus_cpu(hlslpp::float3 p, float R, float r);

// Operations
float op_union_smooth_cpu(float d1, float d2, float k);
float op_intersect_smooth_cpu(float d1, float d2, float k);
float op_difference_smooth_cpu(float d1, float d2, float k);
