// Независимый скалярный эталон для числовой проверки G6.

#pragma once

namespace sdf {

struct float3 {
    float x, y, z;
};

// Primitives
float sphere(const float3& p, float radius);
float box(const float3& p, const float3& half_extents);
float rounded_box(const float3& p, const float3& half_extents, float rounding);
float cylinder_y(const float3& p, float radius);
float capped_cylinder_y(const float3& p, float radius, float h);
float rounded_cylinder_y(const float3& p, float radius, float h, float rounding);
float torus_xz(const float3& p, float major_r, float minor_r);
float link(const float3& p, float half_straight, float bend_radius, float tube_radius);
float hex_prism_z(const float3& p, float apothem, float half_height);
float coin_z(const float3& p, float outer_radius, float half_height);
float stretched_cylinder_z(const float3& p, float half_length, float radius, float half_height);
float rounded_frustum_z(const float3& p, float half_height, float radius_bottom, float radius_top, float rounding);
float bicapsule_z(const float3& p, float radius_a, float radius_b, float span);
float capsule(const float3& p, const float3& a, const float3& b, float radius);
float round_cone(const float3& p, const float3& a, const float3& b, float radius_a, float radius_b);
float cone_y(const float3& p, float radius, float height);
float ellipsoid(const float3& p, const float3& radii);
float elliptic_cylinder_z(const float3& p, float rx, float ry, float half_height, float rounding);
float tri_quad_prism_z(const float3& p, float bx, float tw, float tx, float hy, float hz, float rounding);
float rhombus_z(const float3& p, float rx, float hy, float hz, float y_mid, float rounding);
float tube_seg(const float3& p, float half_len, float r0, float r1, float aspect,
               float rib_period, float rib_amp, float s_start, float packed_flags);
float tube_arc(const float3& p, float bend_radius, float half_angle_rad, float r0, float r1, float aspect,
               float rib_period, float rib_amp, float flags_phase);
float polygon_prism_z(const float3& p, float r_bot, float r_top, float depth_or_major,
                      float n_sides, float star_pct, float rounding, float mode);
float profile_sweep_z(const float3& p, float p0, float p1, float p2, float p3,
                      float p4, float p5, float p6, float p7);
float gear_z(const float3& p, float p0, float p1, float p2, float p3,
             float p4, float p5, float p6, float p7);

// Boolean operations
float op_union(float d1, float d2);
float op_subtract(float d1, float d2);
float op_intersect(float d1, float d2);
float op_smooth_union(float d1, float d2, float k);
float op_smooth_subtract(float d1, float d2, float k);
float op_smooth_intersect(float d1, float d2, float k);

// Domain operations
float3 translate(const float3& p, const float3& offset);
float3 rotate_y(const float3& p, float angle);
float3 scale(const float3& p, float s);
float3 mirror(const float3& p, const float3& plane_normal);

} // namespace sdf
