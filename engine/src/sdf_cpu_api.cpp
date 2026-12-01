// sdf_cpu_api.cpp — CPU API implementation wrapping CPU primitives
#include "sdf_cpu_api.h"
#include "sdf_types.h"
#include "sdf_primitives_cpu.h"
#include "sdf_core_cpu.h"

namespace sdf {
namespace {
thread_local const sdf_engine::ContourSegGPU* g_tl_contour_data = nullptr;
thread_local uint32_t g_tl_contour_count = 0u;
}

ScopedContourTable::ScopedContourTable(std::span<const sdf_engine::ContourSegGPU> segs) noexcept
    : prev_data_(g_tl_contour_data), prev_count_(g_tl_contour_count) {
    g_tl_contour_data = segs.empty() ? nullptr : segs.data();
    g_tl_contour_count = static_cast<uint32_t>(segs.size());
}

ScopedContourTable::~ScopedContourTable() {
    g_tl_contour_data = prev_data_;
    g_tl_contour_count = prev_count_;
}

inline hlslpp::float4 cpu_contour_load(unsigned int idx) noexcept {
    if (!g_tl_contour_data || idx >= g_tl_contour_count) {
        return hlslpp::float4(0.0f, 0.0f, 0.0f, 0.0f);
    }
    const auto& s = g_tl_contour_data[idx];
    return hlslpp::float4(s.ax, s.ay, s.bx, s.by);
}
} // namespace sdf

#define SDF_HAS_CONTOURS_BUFFER 1
#define SDF_CONTOUR_LOAD(idx) sdf::cpu_contour_load(idx)
#include "../shaders/sdf_dispatch.hlsli"
#include "../shaders/sdf_operations.hlsli"
#include "../shaders/sdf_transform.hlsli"
#include <cmath>
#include <limits>
#include <stdexcept>

namespace {
SdfTransform shader_transform(const sdf_engine::Transform& transform) {
    const auto row = [](const float v[4]) { return float4(v[0], v[1], v[2], v[3]); };
    return {row(transform.to_local[0]), row(transform.to_local[1]), row(transform.to_local[2]),
            float4(transform.position[0], transform.position[1], transform.position[2], transform.uniform_scale)};
}
}

namespace sdf {

sdf_engine::Transform make_transform(Vec3 position, hlslpp::float4 rotation_xyzw, float uniform_scale) {
    double x = float(rotation_xyzw.x), y = float(rotation_xyzw.y);
    double z = float(rotation_xyzw.z), w = float(rotation_xyzw.w);
    const double norm = std::hypot(std::hypot(x, y), std::hypot(z, w));
    if (!std::isfinite(norm) || norm == 0.0 ||
        !std::isfinite(float(position.x)) || !std::isfinite(float(position.y)) || !std::isfinite(float(position.z)) ||
        !std::isfinite(uniform_scale) || uniform_scale < std::numeric_limits<float>::min() ||
        1.0 / uniform_scale < std::numeric_limits<float>::min()) {
        throw std::invalid_argument("Invalid SDF transform");
    }
    x /= norm;
    y /= norm;
    z /= norm;
    w /= norm;
    // Кэшируем Rᵀ и обратный масштаб раздельно. Иначе при большом масштабе
    // значимые коэффициенты матрицы округляются в денормализованные числа на GPU.
    const double inverse_rotation[3][3] = {
        {1 - 2*(y*y + z*z), 2*(x*y + z*w), 2*(x*z - y*w)},
        {2*(x*y - z*w), 1 - 2*(x*x + z*z), 2*(y*z + x*w)},
        {2*(x*z + y*w), 2*(y*z - x*w), 1 - 2*(x*x + y*y)}
    };
    sdf_engine::Transform result;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            result.to_local[i][j] = static_cast<float>(inverse_rotation[i][j]);
    result.to_local[0][3] = 1.0f / uniform_scale;
    result.position[0] = position.x;
    result.position[1] = position.y;
    result.position[2] = position.z;
    result.uniform_scale = uniform_scale;
    return result;
}

sdf_engine::Transform make_transform_from_basis(Vec3 position, const float basis_xyz_9[9], float uniform_scale) {
    if (!basis_xyz_9 ||
        !std::isfinite(float(position.x)) || !std::isfinite(float(position.y)) || !std::isfinite(float(position.z)) ||
        !std::isfinite(uniform_scale) || uniform_scale < std::numeric_limits<float>::min() ||
        1.0 / uniform_scale < std::numeric_limits<float>::min()) {
        throw std::invalid_argument("Invalid SDF transform basis");
    }

    double r[3][3]{};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            const double val = static_cast<double>(basis_xyz_9[i * 3 + j]);
            if (!std::isfinite(val)) {
                throw std::invalid_argument("Non-finite matrix entry in make_transform_from_basis");
            }
            r[i][j] = val;
        }
    }

    auto dot3 = [](const double a[3], const double b[3]) {
        return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    };
    auto norm3 = [&](double v[3]) {
        const double l = std::sqrt(dot3(v, v));
        if (!(l > 1e-9) || !std::isfinite(l)) {
            throw std::invalid_argument("Degenerate axis in make_transform_from_basis");
        }
        v[0] /= l;
        v[1] /= l;
        v[2] /= l;
    };

    // Modified Gram-Schmidt preserving chirality (allows det = +1 and det = -1).
    norm3(r[0]);
    const double d01 = dot3(r[0], r[1]);
    for (int j = 0; j < 3; ++j) r[1][j] -= d01 * r[0][j];
    norm3(r[1]);
    const double d02 = dot3(r[0], r[2]);
    const double d12 = dot3(r[1], r[2]);
    for (int j = 0; j < 3; ++j) r[2][j] -= d02 * r[0][j] + d12 * r[1][j];
    norm3(r[2]);

    sdf_engine::Transform result{};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            result.to_local[i][j] = static_cast<float>(r[i][j]);
        }
    }
    result.to_local[0][3] = 1.0f / uniform_scale;
    result.position[0] = position.x;
    result.position[1] = position.y;
    result.position[2] = position.z;
    result.uniform_scale = uniform_scale;
    return result;
}

Vec3 apply_transform(Vec3 world, const sdf_engine::Transform& pose) {
    return sdf_apply_transform(world, shader_transform(pose));
}

float eval_primitive_world(sdf_engine::PrimitiveType type, Vec3 world, const sdf_engine::Transform& pose,
                           const float params[8]) {
    return sdf_eval_primitive_world(static_cast<unsigned int>(type), world, shader_transform(pose), params);
}

float eval_primitive_world_edit(sdf_engine::PrimitiveType type, Vec3 world, const sdf_engine::Transform& pose,
                                const float params[8], uint32_t pad2) {
    return sdf_eval_primitive_world_edit(static_cast<unsigned int>(type), world, shader_transform(pose), params, pad2);
}

float apply_operation(sdf_engine::Operation op, sdf_engine::BlendMode blend, float accumulated,
                      float operand, float strength_mm) {
    return sdf_apply_operation(static_cast<unsigned int>(op), static_cast<unsigned int>(blend),
                               accumulated, operand, strength_mm);
}

float eval_primitive(sdf_engine::PrimitiveType type, Vec3 p, const float params[8]) {
    return sdf_eval_primitive(static_cast<unsigned int>(type), p, params);
}

float sphere(Vec3 p, float r) {
    return sdf_sphere(p, r);
}

float box(Vec3 p, Vec3 b) {
    return sd_box_cpu(p, b);
}

float rounded_box(Vec3 p, Vec3 half_extents, float rounding) {
    return sdf_rounded_box(p, half_extents, rounding);
}

float cylinder(Vec3 p, float r, float h) {
    return sd_cylinder_cpu(p, r, h);
}

float rounded_cylinder(Vec3 p, float radius, float half_height, float rounding) {
    return sdf_rounded_cylinder_y(p, radius, half_height, rounding);
}

float round_cone(Vec3 p, Vec3 a, Vec3 b, float radius_a, float radius_b) {
    return sdf_round_cone(p, a, b, radius_a, radius_b);
}

float torus(Vec3 p, Vec3 t) {
    return sd_torus_cpu(p, t.x, t.y);
}

float link(Vec3 p, float half_straight, float bend_radius, float tube_radius) {
    return sdf_link(p, half_straight, bend_radius, tube_radius);
}

float hex_prism_z(Vec3 p, float apothem, float half_height) {
    return sdf_hex_prism_z(p, apothem, half_height);
}

float coin_z(Vec3 p, float outer_radius, float half_height) {
    return sdf_coin_z(p, outer_radius, half_height);
}

float stretched_cylinder_z(Vec3 p, float half_length, float radius, float half_height) {
    return sdf_stretched_cylinder_z(p, half_length, radius, half_height);
}

float rounded_frustum_z(Vec3 p, float half_height, float radius_bottom, float radius_top, float rounding) {
    return sdf_rounded_frustum_z(p, half_height, radius_bottom, radius_top, rounding);
}

float bicapsule_z(Vec3 p, float radius_a, float radius_b, float span) {
    return sdf_bicapsule_z(p, radius_a, radius_b, span);
}

float ellipsoid(Vec3 p, Vec3 radii) {
    return sdf_ellipsoid(p, radii);
}

float elliptic_cylinder_z(Vec3 p, float rx, float ry, float half_height, float rounding) {
    return sdf_elliptic_cylinder_z(p, rx, ry, half_height, rounding);
}

float tri_quad_prism_z(Vec3 p, float bx, float tw, float tx, float hy, float hz, float rounding) {
    return sdf_tri_quad_prism_z(p, bx, tw, tx, hy, hz, rounding);
}

float rhombus_z(Vec3 p, float rx, float hy, float hz, float y_mid, float rounding) {
    return sdf_rhombus_z(p, rx, hy, hz, y_mid, rounding);
}

float tube_seg(Vec3 p, float half_len, float r0, float r1, float aspect,
               float rib_period, float rib_amp, float s_start, float packed_flags) {
    return sdf_tube_seg(p, half_len, r0, r1, aspect, rib_period, rib_amp, s_start, packed_flags);
}

float tube_arc(Vec3 p, float bend_radius, float half_angle_rad, float r0, float r1, float aspect,
               float rib_period, float rib_amp, float flags_phase) {
    return sdf_tube_arc(p, bend_radius, half_angle_rad, r0, r1, aspect, rib_period, rib_amp, flags_phase);
}

float union_smooth(float d1, float d2, float k) {
    return op_union_smooth_cpu(d1, d2, k);
}

float intersect_smooth(float d1, float d2, float k) {
    return op_intersect_smooth_cpu(d1, d2, k);
}

float subtract_smooth(float d1, float d2, float k) {
    return op_difference_smooth_cpu(d1, d2, k);
}

} // namespace sdf
