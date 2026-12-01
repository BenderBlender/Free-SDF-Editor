#include "studio_gizmo.h"
#include "doc/document_compiler.h"

#include <algorithm>
#include <cmath>

namespace sdf_studio {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr float kRadToDeg = 180.0f / kPi;

using Vec3 = std::array<float, 3>;

struct Mat3d {
    std::array<std::array<double, 3>, 3> cols{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
};

Vec3 add3(const Vec3& a, const Vec3& b) noexcept {
    return {a[0] + b[0], a[1] + b[1], a[2] + b[2]};
}

Vec3 sub3(const Vec3& a, const Vec3& b) noexcept {
    return {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
}

Vec3 mul3(const Vec3& a, float s) noexcept {
    return {a[0] * s, a[1] * s, a[2] * s};
}

float dot3(const Vec3& a, const Vec3& b) noexcept {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

Vec3 cross3(const Vec3& a, const Vec3& b) noexcept {
    return {
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0],
    };
}

float len3(const Vec3& v) noexcept {
    return std::sqrt(dot3(v, v));
}

Vec3 norm3(const Vec3& v, const Vec3& fallback = {0.0f, 1.0f, 0.0f}) noexcept {
    const float l = len3(v);
    if (!(l > 1e-7f)) return fallback;
    return {v[0] / l, v[1] / l, v[2] / l};
}

Mat3d mat3d_from_cols_f(const std::array<float, 9>& r) noexcept {
    Mat3d m;
    m.cols[0] = {r[0], r[1], r[2]};
    m.cols[1] = {r[3], r[4], r[5]};
    m.cols[2] = {r[6], r[7], r[8]};
    return m;
}

std::array<float, 9> mat3d_to_cols_f(const Mat3d& m) noexcept {
    return {
        static_cast<float>(m.cols[0][0]), static_cast<float>(m.cols[0][1]), static_cast<float>(m.cols[0][2]),
        static_cast<float>(m.cols[1][0]), static_cast<float>(m.cols[1][1]), static_cast<float>(m.cols[1][2]),
        static_cast<float>(m.cols[2][0]), static_cast<float>(m.cols[2][1]), static_cast<float>(m.cols[2][2]),
    };
}

std::array<double, 3> mat3d_mul_vec(const Mat3d& m, const std::array<double, 3>& v) noexcept {
    return {
        m.cols[0][0] * v[0] + m.cols[1][0] * v[1] + m.cols[2][0] * v[2],
        m.cols[0][1] * v[0] + m.cols[1][1] * v[1] + m.cols[2][1] * v[2],
        m.cols[0][2] * v[0] + m.cols[1][2] * v[1] + m.cols[2][2] * v[2],
    };
}

Mat3d mat3d_mul(const Mat3d& a, const Mat3d& b) noexcept {
    Mat3d out;
    out.cols[0] = mat3d_mul_vec(a, b.cols[0]);
    out.cols[1] = mat3d_mul_vec(a, b.cols[1]);
    out.cols[2] = mat3d_mul_vec(a, b.cols[2]);
    return out;
}

Mat3d mat3d_invert(const Mat3d& m, bool* ok = nullptr) noexcept {
    const auto& c0 = m.cols[0];
    const auto& c1 = m.cols[1];
    const auto& c2 = m.cols[2];
    const std::array<double, 3> r0{
        c1[1] * c2[2] - c2[1] * c1[2],
        c2[1] * c0[2] - c0[1] * c2[2],
        c0[1] * c1[2] - c1[1] * c0[2],
    };
    const double det = c0[0] * r0[0] + c1[0] * r0[1] + c2[0] * r0[2];
    if (std::abs(det) < 1e-12) {
        if (ok) *ok = false;
        return Mat3d{};
    }
    const double inv = 1.0 / det;
    Mat3d out;
    out.cols[0][0] = r0[0] * inv;
    out.cols[1][0] = (c2[0] * c1[2] - c1[0] * c2[2]) * inv;
    out.cols[2][0] = (c1[0] * c2[1] - c2[0] * c1[1]) * inv;

    out.cols[0][1] = r0[1] * inv;
    out.cols[1][1] = (c0[0] * c2[2] - c2[0] * c0[2]) * inv;
    out.cols[2][1] = (c2[0] * c0[1] - c0[0] * c2[1]) * inv;

    out.cols[0][2] = r0[2] * inv;
    out.cols[1][2] = (c1[0] * c0[2] - c0[0] * c1[2]) * inv;
    out.cols[2][2] = (c0[0] * c1[1] - c1[0] * c0[1]) * inv;
    if (ok) *ok = true;
    return out;
}

Mat3d mat3d_zup_to_yup() noexcept {
    Mat3d m;
    m.cols[0] = {1.0, 0.0, 0.0};
    m.cols[1] = {0.0, 0.0, -1.0};
    m.cols[2] = {0.0, 1.0, 0.0};
    return m;
}

Mat3d mat3d_yup_to_zup() noexcept {
    Mat3d m;
    m.cols[0] = {1.0, 0.0, 0.0};
    m.cols[1] = {0.0, 0.0, 1.0};
    m.cols[2] = {0.0, -1.0, 0.0};
    return m;
}

Mat3d axis_angle_mat3d(const Vec3& axis, float angle_rad) noexcept {
    const Vec3 a = norm3(axis, {0.0f, 1.0f, 0.0f});
    const double c = std::cos(double(angle_rad));
    const double s = std::sin(double(angle_rad));
    const double t = 1.0 - c;
    const double x = a[0], y = a[1], z = a[2];
    Mat3d m;
    m.cols[0] = {t * x * x + c,     t * x * y + s * z, t * x * z - s * y};
    m.cols[1] = {t * x * y - s * z, t * y * y + c,     t * y * z + s * x};
    m.cols[2] = {t * x * z + s * y, t * y * z - s * x, t * z * z + c};
    return m;
}

uint8_t effective_mirror_mask(const doc::SelectionState& sel, const doc::CsgOpNode& op) noexcept {
    if (!op.has_m_flag) return 0u;
    const uint8_t req = static_cast<uint8_t>(op.m_flag & 7);
    const uint8_t sel_m = (sel.mirror_copy_mask != 0u) ? sel.mirror_copy_mask : (sel.mirror_x_side ? 1u : 0u);
    uint8_t eff = 0u;
    for (int a = 0; a < 3; ++a) {
        if ((req & sel_m & (1u << a)) != 0u && !doc::is_axis_self_symmetric(op, a)) {
            eff |= static_cast<uint8_t>(1u << a);
        }
    }
    return eff;
}

float dist_point_to_segment_px(ImVec2 p, ImVec2 a, ImVec2 b) noexcept {
    const float abx = b.x - a.x;
    const float aby = b.y - a.y;
    const float apx = p.x - a.x;
    const float apy = p.y - a.y;
    const float ab2 = abx * abx + aby * aby;
    if (ab2 < 1e-5f) {
        return std::hypot(apx, apy);
    }
    const float t = std::clamp((apx * abx + apy * aby) / ab2, 0.0f, 1.0f);
    const float qx = a.x + abx * t;
    const float qy = a.y + aby * t;
    return std::hypot(p.x - qx, p.y - qy);
}

bool point_in_quad_px(ImVec2 p, ImVec2 a, ImVec2 b, ImVec2 c, ImVec2 d) noexcept {
    auto cross_2d = [](ImVec2 o, ImVec2 u, ImVec2 v) {
        return (u.x - o.x) * (v.y - o.y) - (u.y - o.y) * (v.x - o.x);
    };
    const float c0 = cross_2d(a, b, p);
    const float c1 = cross_2d(b, c, p);
    const float c2 = cross_2d(c, d, p);
    const float c3 = cross_2d(d, a, p);
    const bool all_pos = (c0 >= -2.0f && c1 >= -2.0f && c2 >= -2.0f && c3 >= -2.0f);
    const bool all_neg = (c0 <= 2.0f && c1 <= 2.0f && c2 <= 2.0f && c3 <= 2.0f);
    return all_pos || all_neg;
}

// Closest parameter t along axis (origin + t * axis_dir) to camera ray (ray.o + s * ray.d)
bool closest_axis_param(const Vec3& axis_origin,
                        const Vec3& axis_dir,
                        const StudioRay& ray,
                        float& out_t) noexcept {
    const Vec3 u = axis_dir;
    const Vec3 v = ray.d;
    const Vec3 w = sub3(axis_origin, ray.o);
    const float a = dot3(u, u);
    const float b = dot3(u, v);
    const float c = dot3(v, v);
    const float d = dot3(u, w);
    const float e = dot3(v, w);
    const float denom = a * c - b * b;
    if (denom < 1e-5f) return false;
    out_t = (b * e - c * d) / denom;
    return std::isfinite(out_t);
}

bool intersect_ray_plane(const StudioRay& ray,
                         const Vec3& plane_origin,
                         const Vec3& plane_normal,
                         Vec3& out_hit) noexcept {
    const float denom = dot3(ray.d, plane_normal);
    if (std::abs(denom) < 1e-5f) return false;
    const float t = dot3(sub3(plane_origin, ray.o), plane_normal) / denom;
    if (t < 0.0f || !std::isfinite(t)) return false;
    out_hit = add3(ray.o, mul3(ray.d, t));
    return true;
}

std::array<ImU32, 3> kAxisColors() {
    return {
        IM_COL32(235, 75, 75, 255),  // X Red
        IM_COL32(75, 220, 95, 255),  // Y Green
        IM_COL32(75, 145, 245, 255), // Z Blue
    };
}

// Compute camera-facing +/- quadrant signs for quarter-arcs in Composite gizmo
void composite_arc_basis(const sdf_engine::CameraView& cam,
                         const Vec3& origin,
                         const Vec3& axis_u,
                         const Vec3& axis_v,
                         Vec3& out_u,
                         Vec3& out_v) noexcept {
    const Vec3 to_cam = sub3(cam.eye, origin);
    const float su = (dot3(to_cam, axis_u) >= 0.0f) ? 1.0f : -1.0f;
    const float sv = (dot3(to_cam, axis_v) >= 0.0f) ? 1.0f : -1.0f;
    out_u = mul3(axis_u, su);
    out_v = mul3(axis_v, sv);
}

int rotation_axis_index(GizmoHandle h) noexcept {
    if (h == GizmoHandle::AxisX || h == GizmoHandle::RotX) return 0;
    if (h == GizmoHandle::AxisY || h == GizmoHandle::RotY) return 1;
    if (h == GizmoHandle::AxisZ || h == GizmoHandle::RotZ) return 2;
    return -1;
}

int scale_axis_index(GizmoHandle h) noexcept {
    if (h == GizmoHandle::ScaleX) return 0;
    if (h == GizmoHandle::ScaleY) return 1;
    if (h == GizmoHandle::ScaleZ) return 2;
    return -1;
}

bool is_rotation_handle(GizmoTool tool, GizmoHandle h) noexcept {
    if (h == GizmoHandle::RotX || h == GizmoHandle::RotY || h == GizmoHandle::RotZ ||
        h == GizmoHandle::RotScreen || h == GizmoHandle::SurfaceMicroRotate) {
        return true;
    }
    return (tool == GizmoTool::Rotate) &&
           (h == GizmoHandle::AxisX || h == GizmoHandle::AxisY || h == GizmoHandle::AxisZ);
}

bool is_scale_handle(GizmoTool tool, GizmoHandle h) noexcept {
    if (h == GizmoHandle::ScaleX || h == GizmoHandle::ScaleY || h == GizmoHandle::ScaleZ) return true;
    return (tool == GizmoTool::Scale) &&
           (h == GizmoHandle::AxisX || h == GizmoHandle::AxisY || h == GizmoHandle::AxisZ ||
            h == GizmoHandle::UniformCenter);
}

} // namespace

bool viewport_to_engine_pixel(const StudioViewportRect& vp,
                              uint32_t engine_w,
                              uint32_t engine_h,
                              float mouse_x,
                              float mouse_y,
                              uint32_t& out_px,
                              uint32_t& out_py) noexcept {
    if (vp.w <= 1.0f || vp.h <= 1.0f || engine_w == 0u || engine_h == 0u) return false;
    const float lx = mouse_x - vp.x;
    const float ly = mouse_y - vp.y;
    if (lx < 0.0f || ly < 0.0f || lx >= vp.w || ly >= vp.h) return false;
    const float u = lx / vp.w;
    const float v = ly / vp.h;
    out_px = std::min(engine_w - 1u, static_cast<uint32_t>(std::floor(u * static_cast<float>(engine_w))));
    out_py = std::min(engine_h - 1u, static_cast<uint32_t>(std::floor(v * static_cast<float>(engine_h))));
    return true;
}

StudioRay screen_ray(const sdf_engine::CameraView& cam,
                     const StudioViewportRect& vp,
                     float mouse_x,
                     float mouse_y) noexcept {
    const float w = std::max(1.0f, vp.w);
    const float h = std::max(1.0f, vp.h);
    const float nx = 2.0f * (mouse_x - vp.x) / w - 1.0f;
    const float ny = 1.0f - 2.0f * (mouse_y - vp.y) / h;

    Vec3 o = cam.eye;
    Vec3 d = cam.forward;
    if (cam.ortho) {
        for (int a = 0; a < 3; ++a) {
            o[a] += cam.right[a] * (nx * cam.proj_scale_x) + cam.up[a] * (ny * cam.proj_scale_y);
        }
    } else {
        for (int a = 0; a < 3; ++a) {
            d[a] += cam.right[a] * (nx * cam.proj_scale_x) + cam.up[a] * (ny * cam.proj_scale_y);
        }
    }
    return StudioRay{o, norm3(d, cam.forward)};
}

bool project_world_to_screen(const sdf_engine::CameraView& cam,
                             const StudioViewportRect& vp,
                             const Vec3& world_p,
                             ImVec2& out_screen) noexcept {
    if (vp.w <= 1.0f || vp.h <= 1.0f) return false;
    const Vec3 rel = sub3(world_p, cam.eye);
    float nx = 0.0f;
    float ny = 0.0f;
    if (cam.ortho) {
        nx = dot3(rel, cam.right) / std::max(1e-5f, cam.proj_scale_x);
        ny = dot3(rel, cam.up) / std::max(1e-5f, cam.proj_scale_y);
    } else {
        const float z = dot3(rel, cam.forward);
        if (z <= std::max(0.05f, cam.near_t * 0.5f)) return false;
        nx = dot3(rel, cam.right) / (z * std::max(1e-5f, cam.proj_scale_x));
        ny = dot3(rel, cam.up) / (z * std::max(1e-5f, cam.proj_scale_y));
    }
    out_screen.x = vp.x + 0.5f * (nx + 1.0f) * vp.w;
    out_screen.y = vp.y + 0.5f * (1.0f - ny) * vp.h;
    return std::isfinite(out_screen.x) && std::isfinite(out_screen.y);
}

GizmoFrame compute_selection_world_frame(const doc::SceneDocument& doc,
                                         const doc::SelectionState& sel,
                                         GizmoSpace space) noexcept {
    GizmoFrame frame{};
    const auto* obj = doc::find_object(doc, sel.object_id);
    if (!obj) return frame;

    const Mat3d z2y = doc.z_up_coords ? mat3d_zup_to_yup() : Mat3d{};
    const Mat3d R_obj = mat3d_from_cols_f(obj->transform.r);
    const std::array<double, 3> T_obj{obj->transform.t[0], obj->transform.t[1], obj->transform.t[2]};

    std::array<double, 3> pos_doc = T_obj;
    Mat3d R_doc = R_obj;

    const auto* grp = doc::find_group_by_cid(doc, obj->cid);
    if (sel.shape_mode && sel.op_id != 0) {
        const doc::CsgOpNode* op = grp ? doc::find_op_recursive(grp->ops, sel.op_id) : nullptr;
        if (op) {
            const uint8_t mmask = effective_mirror_mask(sel, *op);
            const std::array<double, 3> scaled_t_op{
                double(obj->transform.s[0]) * (((mmask & 1u) != 0u) ? -double(op->transform.t[0]) : double(op->transform.t[0])),
                double(obj->transform.s[1]) * (((mmask & 2u) != 0u) ? -double(op->transform.t[1]) : double(op->transform.t[1])),
                double(obj->transform.s[2]) * (((mmask & 4u) != 0u) ? -double(op->transform.t[2]) : double(op->transform.t[2])),
            };
            auto off = mat3d_mul_vec(R_obj, scaled_t_op);
            pos_doc = {T_obj[0] + off[0], T_obj[1] + off[1], T_obj[2] + off[2]};
            Mat3d R_op = mat3d_from_cols_f(op->transform.r);
            for (int a = 0; a < 3; ++a) {
                if ((mmask & (1u << a)) != 0u) {
                    for (int c = 0; c < 3; ++c) {
                        R_op.cols[c][a] = -R_op.cols[c][a];
                    }
                }
            }
            if (doc::is_curve_op_type(op->type) &&
                sel.curve_point_idx >= 0 &&
                static_cast<size_t>(sel.curve_point_idx) < op->curve_points.size()) {
                const auto& cp = op->curve_points[static_cast<size_t>(sel.curve_point_idx)];
                const double z_local = op->curve_is_3d ? double(cp.pos[2]) : double(op->curve_points[0].pos[2]);
                const auto p_op = mat3d_mul_vec(R_op, {double(cp.pos[0]), double(cp.pos[1]), z_local});
                const std::array<double, 3> scaled_p_op{
                    double(obj->transform.s[0]) * p_op[0],
                    double(obj->transform.s[1]) * p_op[1],
                    double(obj->transform.s[2]) * p_op[2],
                };
                const auto cp_off = mat3d_mul_vec(R_obj, scaled_p_op);
                pos_doc[0] += cp_off[0];
                pos_doc[1] += cp_off[1];
                pos_doc[2] += cp_off[2];
            }
            R_doc = mat3d_mul(R_obj, R_op);
        }
    } else if (grp && !grp->ops.empty()) {
        // Center World/Object gizmo on geometric centroid of its CSG ops (fixes .mcsg offsets like car wheels).
        bool have_b = false;
        std::array<double, 3> bmin{}, bmax{};
        auto accum = [&](const auto& self_fn, const std::vector<doc::CsgOpNode>& ops) -> void {
            for (const auto& op : ops) {
                if (op.type == "group") {
                    self_fn(self_fn, op.children);
                    continue;
                }
                const uint8_t req_m = op.has_m_flag ? static_cast<uint8_t>(op.m_flag & 7) : 0u;
                for (uint8_t mp = 0; mp < 8u; ++mp) {
                    if ((mp & ~req_m) != 0u) continue;
                    const std::array<double, 3> scaled_t{
                        double(obj->transform.s[0]) * (((mp & 1u) != 0u) ? -double(op.transform.t[0]) : double(op.transform.t[0])),
                        double(obj->transform.s[1]) * (((mp & 2u) != 0u) ? -double(op.transform.t[1]) : double(op.transform.t[1])),
                        double(obj->transform.s[2]) * (((mp & 4u) != 0u) ? -double(op.transform.t[2]) : double(op.transform.t[2])),
                    };
                    const auto off = mat3d_mul_vec(R_obj, scaled_t);
                    const std::array<double, 3> p{T_obj[0] + off[0], T_obj[1] + off[1], T_obj[2] + off[2]};
                    if (!have_b) {
                        bmin = bmax = p;
                        have_b = true;
                    } else {
                        for (int a = 0; a < 3; ++a) {
                            bmin[a] = std::min(bmin[a], p[a]);
                            bmax[a] = std::max(bmax[a], p[a]);
                        }
                    }
                }
            }
        };
        accum(accum, grp->ops);
        if (have_b) {
            pos_doc = {0.5 * (bmin[0] + bmax[0]), 0.5 * (bmin[1] + bmax[1]), 0.5 * (bmin[2] + bmax[2])};
        }
    }

    const auto pos_w = mat3d_mul_vec(z2y, pos_doc);
    frame.origin_world = {static_cast<float>(pos_w[0]), static_cast<float>(pos_w[1]), static_cast<float>(pos_w[2])};
    const Mat3d R_w = (space == GizmoSpace::Local) ? mat3d_mul(z2y, R_doc) : z2y;
    for (int a = 0; a < 3; ++a) {
        frame.axes_world[a] = norm3({
            static_cast<float>(R_w.cols[a][0]),
            static_cast<float>(R_w.cols[a][1]),
            static_cast<float>(R_w.cols[a][2]),
        }, frame.axes_world[a]);
    }
    frame.valid = true;
    return frame;
}

bool apply_selection_world_translation(doc::SceneDocument& doc,
                                       const doc::SelectionState& sel,
                                       const Vec3& delta_world) noexcept {
    auto* obj = doc::find_object(doc, sel.object_id);
    if (!obj) return false;
    const Mat3d y2z = doc.z_up_coords ? mat3d_yup_to_zup() : Mat3d{};
    const auto delta_doc = mat3d_mul_vec(y2z, {delta_world[0], delta_world[1], delta_world[2]});

    if (!sel.shape_mode || sel.op_id == 0) {
        obj->transform.t[0] += static_cast<float>(delta_doc[0]);
        obj->transform.t[1] += static_cast<float>(delta_doc[1]);
        obj->transform.t[2] += static_cast<float>(delta_doc[2]);
        if (obj->has_pivot_t) {
            obj->pivot_t[0] += static_cast<float>(delta_doc[0]);
            obj->pivot_t[1] += static_cast<float>(delta_doc[1]);
            obj->pivot_t[2] += static_cast<float>(delta_doc[2]);
        }
        obj->has_t = true;
        return true;
    }

    auto* grp = doc::find_group_by_cid(doc, obj->cid);
    auto* op = grp ? doc::find_op_recursive(grp->ops, sel.op_id) : nullptr;
    if (!op) return false;

    bool inv_ok = false;
    const Mat3d R_obj_inv = mat3d_invert(mat3d_from_cols_f(obj->transform.r), &inv_ok);
    if (!inv_ok) return false;
    const auto d_local = mat3d_mul_vec(R_obj_inv, delta_doc);
    const uint8_t mmask = effective_mirror_mask(sel, *op);
    if (doc::is_curve_op_type(op->type) &&
        sel.curve_point_idx >= 0 &&
        static_cast<size_t>(sel.curve_point_idx) < op->curve_points.size()) {
        std::array<double, 3> d_obj_unscaled{};
        for (int a = 0; a < 3; ++a) {
            const float s = (std::abs(obj->transform.s[a]) > 1e-4f) ? obj->transform.s[a] : 1.0f;
            d_obj_unscaled[a] = d_local[a] / double(s);
        }
        Mat3d R_op = mat3d_from_cols_f(op->transform.r);
        for (int a = 0; a < 3; ++a) {
            if ((mmask & (1u << a)) != 0u) {
                for (int c = 0; c < 3; ++c) {
                    R_op.cols[c][a] = -R_op.cols[c][a];
                }
            }
        }
        bool op_inv_ok = false;
        const Mat3d R_op_inv = mat3d_invert(R_op, &op_inv_ok);
        const auto d_curve = op_inv_ok ? mat3d_mul_vec(R_op_inv, d_obj_unscaled) : d_obj_unscaled;
        auto& cp = op->curve_points[static_cast<size_t>(sel.curve_point_idx)];
        cp.pos[0] += static_cast<float>(d_curve[0]);
        cp.pos[1] += static_cast<float>(d_curve[1]);
        if (op->curve_is_3d) {
            cp.pos[2] += static_cast<float>(d_curve[2]);
        } else if (!op->curve_points.empty()) {
            cp.pos[2] = op->curve_points[0].pos[2];
        }
        return true;
    }
    for (int a = 0; a < 3; ++a) {
        const float s = (std::abs(obj->transform.s[a]) > 1e-4f) ? obj->transform.s[a] : 1.0f;
        const double sign = ((mmask & (1u << a)) != 0u) ? -1.0 : 1.0;
        op->transform.t[a] += static_cast<float>(sign * d_local[a]) / s;
    }
    return true;
}

bool apply_selection_world_rotation_mat(doc::SceneDocument& doc,
                                        const doc::SelectionState& sel,
                                        const Mat3d& R_delta_world) noexcept {
    auto* obj = doc::find_object(doc, sel.object_id);
    if (!obj) return false;

    const Mat3d z2y = doc.z_up_coords ? mat3d_zup_to_yup() : Mat3d{};
    const Mat3d y2z = doc.z_up_coords ? mat3d_yup_to_zup() : Mat3d{};
    const Mat3d R_delta_doc = mat3d_mul(y2z, mat3d_mul(R_delta_world, z2y));

    if (!sel.shape_mode || sel.op_id == 0) {
        const GizmoFrame cur_frame = compute_selection_world_frame(doc, sel, GizmoSpace::World);
        const auto pivot_doc = mat3d_mul_vec(y2z, {cur_frame.origin_world[0], cur_frame.origin_world[1], cur_frame.origin_world[2]});
        const std::array<double, 3> rel{
            double(obj->transform.t[0]) - pivot_doc[0],
            double(obj->transform.t[1]) - pivot_doc[1],
            double(obj->transform.t[2]) - pivot_doc[2],
        };
        const auto rel_rot = mat3d_mul_vec(R_delta_doc, rel);
        obj->transform.t[0] = static_cast<float>(pivot_doc[0] + rel_rot[0]);
        obj->transform.t[1] = static_cast<float>(pivot_doc[1] + rel_rot[1]);
        obj->transform.t[2] = static_cast<float>(pivot_doc[2] + rel_rot[2]);
        const Mat3d R_new = mat3d_mul(R_delta_doc, mat3d_from_cols_f(obj->transform.r));
        obj->transform.r = mat3d_to_cols_f(R_new);
        obj->has_t = true;
        obj->has_r = true;
        return true;
    }

    auto* grp = doc::find_group_by_cid(doc, obj->cid);
    auto* op = grp ? doc::find_op_recursive(grp->ops, sel.op_id) : nullptr;
    if (!op) return false;

    const Mat3d R_obj = mat3d_from_cols_f(obj->transform.r);
    bool inv_ok = false;
    const Mat3d R_obj_inv = mat3d_invert(R_obj, &inv_ok);
    if (!inv_ok) return false;

    Mat3d R_op = mat3d_from_cols_f(op->transform.r);
    const uint8_t mmask = effective_mirror_mask(sel, *op);
    for (int a = 0; a < 3; ++a) {
        if ((mmask & (1u << a)) != 0u) {
            for (int c = 0; c < 3; ++c) R_op.cols[c][a] = -R_op.cols[c][a];
        }
    }
    Mat3d R_op_new = mat3d_mul(R_obj_inv, mat3d_mul(R_delta_doc, mat3d_mul(R_obj, R_op)));
    for (int a = 0; a < 3; ++a) {
        if ((mmask & (1u << a)) != 0u) {
            for (int c = 0; c < 3; ++c) R_op_new.cols[c][a] = -R_op_new.cols[c][a];
        }
    }
    op->transform.r = mat3d_to_cols_f(R_op_new);
    return true;
}

bool apply_selection_world_rotation(doc::SceneDocument& doc,
                                    const doc::SelectionState& sel,
                                    const Vec3& axis_world,
                                    float angle_rad) noexcept {
    if (std::abs(angle_rad) < 1e-7f) return false;
    return apply_selection_world_rotation_mat(doc, sel, axis_angle_mat3d(axis_world, angle_rad));
}

bool apply_selection_axis_scale(doc::SceneDocument& doc,
                                const doc::SelectionState& sel,
                                int axis_idx,
                                float factor) noexcept {
    auto* obj = doc::find_object(doc, sel.object_id);
    if (!obj || !(factor > 0.01f)) return false;

    if (!sel.shape_mode || sel.op_id == 0) {
        const bool force_uni = (obj->scale_policy == doc::KitbashScalePolicy::UniformOnly);
        if (force_uni || axis_idx < 0 || axis_idx > 2) {
            for (int a = 0; a < 3; ++a) {
                obj->transform.s[a] = std::clamp(obj->transform.s[a] * factor, 0.05f, 100.0f);
            }
        } else {
            obj->transform.s[axis_idx] = std::clamp(obj->transform.s[axis_idx] * factor, 0.05f, 100.0f);
        }
        obj->has_s = true;
        return true;
    }

    auto* grp = doc::find_group_by_cid(doc, obj->cid);
    auto* op = grp ? doc::find_op_recursive(grp->ops, sel.op_id) : nullptr;
    if (!op) return false;

    if (doc::is_curve_op_type(op->type) &&
        sel.curve_point_idx >= 0 &&
        static_cast<size_t>(sel.curve_point_idx) < op->curve_points.size()) {
        auto& cp = op->curve_points[static_cast<size_t>(sel.curve_point_idx)];
        cp.radius_mm = std::clamp(cp.radius_mm * factor, 0.1f, 200.0f);
        return true;
    }

    const std::array<float, 3> prev_s = op->transform.s;
    if (axis_idx < 0 || axis_idx > 2 || op->type == "gear") {
        for (int a = 0; a < 3; ++a) {
            op->transform.s[a] = std::clamp(op->transform.s[a] * factor, 0.05f, 2000.0f);
        }
    } else {
        op->transform.s[axis_idx] = std::clamp(op->transform.s[axis_idx] * factor, 0.05f, 2000.0f);
    }
    if (op->type == "bpoly") {
        const float fx = (prev_s[0] > 1e-4f) ? (op->transform.s[0] / prev_s[0]) : 1.0f;
        const float fy = (prev_s[1] > 1e-4f) ? (op->transform.s[1] / prev_s[1]) : 1.0f;
        doc::scale_bpoly_extra_fields(*op, fx, fy);
    } else if (op->type == "gear") {
        const float fz = (prev_s[2] > 1e-4f) ? (op->transform.s[2] / prev_s[2]) : factor;
        const float fxy = (axis_idx == 2) ? 1.0f : factor;
        const float ff = (axis_idx < 0 || axis_idx > 2) ? factor : fxy;
        if (axis_idx != 2 || axis_idx < 0 || axis_idx > 2) {
            op->gear.pitch_radius_mm *= ff;
            op->gear.tooth_height_mm *= ff;
            op->gear.bevel_mm *= ff;
            op->gear.bore_radius_mm *= ff;
            op->gear.hub_radius_mm *= ff;
            op->gear.keyway_width_mm *= ff;
            op->gear.keyway_depth_mm *= ff;
            op->gear.web_inner_r_mm *= ff;
            op->gear.web_outer_r_mm *= ff;
            op->gear.lighten_hole_r_mm *= ff;
        }
        if (axis_idx == 2 || axis_idx < 0 || axis_idx > 2 || op->type == "gear") {
            op->gear.thickness_mm *= fz;
            op->gear.hub_thickness_mm *= fz;
            op->gear.web_depth_mm *= fz;
        }
    }
    return true;
}

bool world_to_op_local_point(const doc::SceneDocument& doc,
                             uint32_t obj_id,
                             uint32_t op_id,
                             const std::array<float, 3>& world_p,
                             std::array<float, 3>& out_local,
                             uint8_t mirror_copy_mask) noexcept {
    const auto* obj = doc::find_object(doc, obj_id);
    if (!obj) return false;
    const auto* grp = doc::find_group_by_cid(doc, obj->cid);
    const auto* op = grp ? doc::find_op_recursive(grp->ops, op_id) : nullptr;
    if (!op) return false;

    const Mat3d y2z = doc.z_up_coords ? mat3d_yup_to_zup() : Mat3d{};
    const auto p_doc = mat3d_mul_vec(y2z, {double(world_p[0]), double(world_p[1]), double(world_p[2])});
    const std::array<double, 3> T_obj{
        double(obj->transform.t[0]),
        double(obj->transform.t[1]),
        double(obj->transform.t[2]),
    };
    const std::array<double, 3> d_obj{p_doc[0] - T_obj[0], p_doc[1] - T_obj[1], p_doc[2] - T_obj[2]};

    bool obj_inv_ok = false;
    const Mat3d R_obj_inv = mat3d_invert(mat3d_from_cols_f(obj->transform.r), &obj_inv_ok);
    if (!obj_inv_ok) return false;
    const auto p_in_obj = mat3d_mul_vec(R_obj_inv, d_obj);

    doc::SelectionState dummy_sel{};
    dummy_sel.object_id = obj_id;
    dummy_sel.op_id = op_id;
    dummy_sel.shape_mode = true;
    dummy_sel.mirror_copy_mask = mirror_copy_mask;
    const uint8_t mmask = effective_mirror_mask(dummy_sel, *op);

    std::array<double, 3> p_unmirrored{};
    for (int a = 0; a < 3; ++a) {
        const double s = (std::abs(obj->transform.s[a]) > 1e-4f) ? double(obj->transform.s[a]) : 1.0;
        const double sign = ((mmask & (1u << a)) != 0u) ? -1.0 : 1.0;
        p_unmirrored[a] = sign * (p_in_obj[a] / s) - double(op->transform.t[a]);
    }

    bool op_inv_ok = false;
    const Mat3d R_op_inv = mat3d_invert(mat3d_from_cols_f(op->transform.r), &op_inv_ok);
    if (!op_inv_ok) return false;
    const auto lp = mat3d_mul_vec(R_op_inv, p_unmirrored);
    out_local = {static_cast<float>(lp[0]), static_cast<float>(lp[1]), static_cast<float>(lp[2])};
    return true;
}

bool op_local_to_world_point(const doc::SceneDocument& doc,
                             uint32_t obj_id,
                             uint32_t op_id,
                             const std::array<float, 3>& local_p,
                             std::array<float, 3>& out_world,
                             uint8_t mirror_copy_mask) noexcept {
    const auto* obj = doc::find_object(doc, obj_id);
    if (!obj) return false;
    const auto* grp = doc::find_group_by_cid(doc, obj->cid);
    const auto* op = grp ? doc::find_op_recursive(grp->ops, op_id) : nullptr;
    if (!op) return false;

    doc::SelectionState dummy_sel{};
    dummy_sel.object_id = obj_id;
    dummy_sel.op_id = op_id;
    dummy_sel.shape_mode = true;
    dummy_sel.mirror_copy_mask = mirror_copy_mask;
    const uint8_t mmask = effective_mirror_mask(dummy_sel, *op);

    const Mat3d R_op = mat3d_from_cols_f(op->transform.r);
    const auto p_rot = mat3d_mul_vec(R_op, {double(local_p[0]), double(local_p[1]), double(local_p[2])});
    std::array<double, 3> p_obj_scaled{};
    for (int a = 0; a < 3; ++a) {
        const double sign = ((mmask & (1u << a)) != 0u) ? -1.0 : 1.0;
        p_obj_scaled[a] = double(obj->transform.s[a]) * sign * (double(op->transform.t[a]) + p_rot[a]);
    }
    const Mat3d R_obj = mat3d_from_cols_f(obj->transform.r);
    const auto off = mat3d_mul_vec(R_obj, p_obj_scaled);
    const std::array<double, 3> p_doc{
        double(obj->transform.t[0]) + off[0],
        double(obj->transform.t[1]) + off[1],
        double(obj->transform.t[2]) + off[2],
    };
    const Mat3d z2y = doc.z_up_coords ? mat3d_zup_to_yup() : Mat3d{};
    const auto p_w = mat3d_mul_vec(z2y, p_doc);
    out_world = {static_cast<float>(p_w[0]), static_cast<float>(p_w[1]), static_cast<float>(p_w[2])};
    return true;
}

std::array<float, 3> basis_to_euler_deg(const std::array<float, 9>& r) noexcept {
    // Handle both proper (det=+1) and mirrored (det=-1) orthogonal matrices by factoring det sign from X
    const Mat3d m = mat3d_from_cols_f(r);
    const double det =
        m.cols[0][0] * (m.cols[1][1] * m.cols[2][2] - m.cols[2][1] * m.cols[1][2]) -
        m.cols[1][0] * (m.cols[0][1] * m.cols[2][2] - m.cols[2][1] * m.cols[0][2]) +
        m.cols[2][0] * (m.cols[0][1] * m.cols[1][2] - m.cols[1][1] * m.cols[0][2]);
    const double sgn = (det < 0.0) ? -1.0 : 1.0;

    // Extrinsic XYZ: R = Rz * Ry * Rx => m.cols[0][2] = -sin(y)
    const double c00 = m.cols[0][0] * sgn;
    const double c01 = m.cols[0][1] * sgn;
    const double c02 = m.cols[0][2] * sgn;
    const double sy = std::clamp(-c02, -1.0, 1.0);
    const double ry = std::asin(sy);
    const double cy = std::cos(ry);
    double rx = 0.0;
    double rz = 0.0;
    if (std::abs(cy) > 1e-4) {
        rx = std::atan2(m.cols[1][2], m.cols[2][2]);
        rz = std::atan2(c01, c00);
    } else {
        rx = std::atan2(-m.cols[2][1], m.cols[1][1]);
        rz = 0.0;
    }
    return {
        static_cast<float>(rx) * kRadToDeg,
        static_cast<float>(ry) * kRadToDeg,
        static_cast<float>(rz) * kRadToDeg,
    };
}

std::array<float, 9> euler_deg_to_basis(const std::array<float, 3>& deg, bool mirror_x_det) noexcept {
    const double rx = double(deg[0]) * kDegToRad;
    const double ry = double(deg[1]) * kDegToRad;
    const double rz = double(deg[2]) * kDegToRad;
    const double cx = std::cos(rx), sx = std::sin(rx);
    const double cy = std::cos(ry), sy = std::sin(ry);
    const double cz = std::cos(rz), sz = std::sin(rz);
    const double sgn = mirror_x_det ? -1.0 : 1.0;
    // Rz * Ry * Rx column-major; preserve reflection (det = -1) by negating X column when requested.
    return {
        static_cast<float>(cz * cy * sgn),
        static_cast<float>(sz * cy * sgn),
        static_cast<float>(-sy * sgn),

        static_cast<float>(cz * sy * sx - sz * cx),
        static_cast<float>(sz * sy * sx + cz * cx),
        static_cast<float>(cy * sx),

        static_cast<float>(cz * sy * cx + sz * sx),
        static_cast<float>(sz * sy * cx - cz * sx),
        static_cast<float>(cy * cx),
    };
}

namespace {

uint32_t get_selection_array_count(const doc::SceneDocument& doc, const doc::SelectionState& sel, bool radial) noexcept {
    const doc::ArraySpec* spec = nullptr;
    if (const auto* obj = doc::find_object(doc, sel.object_id)) {
        if (sel.shape_mode && sel.op_id != 0u) {
            if (const auto* grp = doc::find_group_by_cid(doc, obj->cid)) {
                if (const auto* op = doc::find_op_recursive(grp->ops, sel.op_id)) {
                    if (op->has_array) spec = &op->array;
                }
            }
        } else if (obj->has_array) {
            spec = &obj->array;
        }
    }
    if (!spec) return 3u;
    if (radial) return std::clamp(spec->radial_count, 2u, doc::kMaxArrayInstancesPerNode);
    const uint32_t m = std::max(spec->count[0], std::max(spec->count[1], spec->count[2]));
    return std::clamp(m, 2u, doc::kMaxArrayInstancesPerNode);
}

doc::ArraySpec* get_mutable_selection_array(doc::SceneDocument& doc, const doc::SelectionState& sel) noexcept {
    auto* obj = doc::find_object(doc, sel.object_id);
    if (!obj) return nullptr;
    if (sel.shape_mode && sel.op_id != 0u) {
        auto* grp = doc::find_group_by_cid(doc, obj->cid);
        auto* op = grp ? doc::find_op_recursive(grp->ops, sel.op_id) : nullptr;
        if (!op) return nullptr;
        op->has_array = true;
        return &op->array;
    }
    obj->has_array = true;
    return &obj->array;
}

bool apply_selection_array_linear(doc::SceneDocument& doc,
                                  const doc::SelectionState& sel,
                                  uint32_t count,
                                  const std::array<float, 3>& delta_world) noexcept {
    doc::ArraySpec* arr = get_mutable_selection_array(doc, sel);
    if (!arr) return false;
    const uint32_t n = std::clamp(count, 2u, doc::kMaxArrayInstancesPerNode);
    const float inv_nm1 = 1.0f / static_cast<float>(n - 1u);
    const std::array<float, 3> delta_doc = doc.z_up_coords
        ? std::array<float, 3>{delta_world[0], -delta_world[2], delta_world[1]}
        : delta_world;
    arr->enabled = true;
    arr->mode = doc::ArrayMode::Grid3D;
    arr->centered = false;
    arr->local_space = false;
    arr->vector_step = true;
    arr->count = {n, 1u, 1u};
    arr->spacing_mm = {delta_doc[0] * inv_nm1, delta_doc[1] * inv_nm1, delta_doc[2] * inv_nm1};
    return true;
}

bool apply_selection_array_radial(doc::SceneDocument& doc,
                                  const doc::SelectionState& sel,
                                  uint32_t count,
                                  const std::array<float, 3>& axis_world,
                                  float angle_rad) noexcept {
    doc::ArraySpec* arr = get_mutable_selection_array(doc, sel);
    if (!arr) return false;
    const uint32_t n = std::clamp(count, 2u, doc::kMaxArrayInstancesPerNode);
    const std::array<float, 3> ax_doc = doc.z_up_coords
        ? std::array<float, 3>{axis_world[0], -axis_world[2], axis_world[1]}
        : axis_world;
    int best_ax = 2;
    float best_val = std::abs(ax_doc[2]);
    if (std::abs(ax_doc[0]) > best_val) { best_ax = 0; best_val = std::abs(ax_doc[0]); }
    if (std::abs(ax_doc[1]) > best_val) { best_ax = 1; best_val = std::abs(ax_doc[1]); }
    const float sign = (ax_doc[best_ax] < 0.0f) ? -1.0f : 1.0f;
    const float deg = std::clamp(angle_rad * 57.295779513f * sign, -360.0f, 360.0f);

    arr->enabled = true;
    arr->mode = doc::ArrayMode::Radial;
    arr->local_space = false;
    arr->radial_axis = static_cast<uint8_t>(best_ax);
    arr->radial_count = n;
    arr->radial_arc_deg = deg;
    arr->radial_align_tangent = true;
    return true;
}

} // namespace

void StudioGizmo::reset_drag() noexcept {
    active_handle_ = GizmoHandle::None;
    has_drag_start_point_ = false;
    last_feedback_angle_deg_ = 0.0f;
    drag_feedback_text_[0] = '\0';
    array_drag_active_ = false;
    array_drag_has_end_ = false;
    array_drag_last_delta_world_ = {0.0f, 0.0f, 0.0f};
    array_drag_last_angle_rad_ = 0.0f;
}

float StudioGizmo::axis_length_world(const GizmoFrame& frame, const sdf_engine::CameraView& cam) const noexcept {
    if (cam.ortho) {
        return std::max(4.0f, 0.24f * cam.proj_scale_y);
    }
    const float dist = len3(sub3(frame.origin_world, cam.eye));
    return std::max(4.0f, 0.24f * dist * cam.proj_scale_y);
}

std::array<Vec3, 3> StudioGizmo::current_drag_axes(const GizmoFrame& frame) const noexcept {
    return frame.axes_world;
}

std::array<Vec3, 3> StudioGizmo::resolved_axes(const GizmoFrame& frame, const sdf_engine::CameraView& cam) const noexcept {
    if (space_ == GizmoSpace::Screen && tool_ != GizmoTool::Scale) {
        const Vec3 neg_fwd{-cam.forward[0], -cam.forward[1], -cam.forward[2]};
        return {{
            norm3(cam.right, {1.0f, 0.0f, 0.0f}),
            norm3(cam.up, {0.0f, 1.0f, 0.0f}),
            norm3(neg_fwd, {0.0f, 0.0f, 1.0f}),
        }};
    }
    return frame.axes_world;
}

bool StudioGizmo::begin_surface_drag(GizmoHandle mode,
                                     const sdf_engine::CameraView& cam,
                                     const doc::SceneDocument& doc,
                                     const doc::SelectionState& sel,
                                     ImVec2 start_mouse) noexcept {
    if (mode != GizmoHandle::SurfaceMicroRotate && mode != GizmoHandle::SurfaceFreeMove) {
        return false;
    }
    if (!sel.object_id) return false;
    const GizmoSpace eff_space = (tool_ == GizmoTool::Scale) ? GizmoSpace::Local : space_;
    GizmoFrame frame = compute_selection_world_frame(doc, sel, eff_space);
    if (!frame.valid) return false;
    frame.axes_world = resolved_axes(frame, cam);

    active_handle_ = mode;
    hovered_handle_ = mode;
    drag_base_doc_ = doc;
    drag_sel_ = sel;
    drag_start_frame_ = frame;
    drag_start_mouse_ = start_mouse;
    has_drag_start_point_ = true;
    last_feedback_angle_deg_ = 0.0f;
    drag_feedback_text_[0] = '\0';
    array_drag_active_ = false;
    array_drag_has_end_ = false;
    array_drag_last_delta_world_ = {0.0f, 0.0f, 0.0f};
    array_drag_last_angle_rad_ = 0.0f;
    return true;
}

bool StudioGizmo::begin_array_free_drag(const sdf_engine::CameraView& cam,
                                        const doc::SceneDocument& doc,
                                        const doc::SelectionState& sel,
                                        ImVec2 start_mouse) noexcept {
    if (!begin_surface_drag(GizmoHandle::SurfaceFreeMove, cam, doc, sel, start_mouse)) {
        return false;
    }
    array_drag_active_ = true;
    array_drag_count_ = get_selection_array_count(doc, sel, false);
    std::snprintf(drag_feedback_text_, sizeof(drag_feedback_text_), "Array N=%u (Wheel +/-)", array_drag_count_);
    return true;
}

GizmoHandle StudioGizmo::hit_test(const GizmoFrame& frame,
                                  const sdf_engine::CameraView& cam,
                                  const StudioViewportRect& vp,
                                  float mouse_x,
                                  float mouse_y) const noexcept {
    if (!frame.valid || vp.w <= 4.0f || vp.h <= 4.0f) return GizmoHandle::None;
    ImVec2 center_px{};
    if (!project_world_to_screen(cam, vp, frame.origin_world, center_px)) {
        return GizmoHandle::None;
    }

    const ImVec2 mouse{mouse_x, mouse_y};
    const float axis_len = axis_length_world(frame, cam);
    const auto axes = resolved_axes(frame, cam);

    if (tool_ == GizmoTool::Rotate) {
        constexpr int kSegs = 48;
        float best_d = kHitThresholdPx + 2.0f;
        GizmoHandle best = GizmoHandle::None;
        const std::array<GizmoHandle, 3> handles{GizmoHandle::AxisX, GizmoHandle::AxisY, GizmoHandle::AxisZ};
        for (int a = 0; a < 3; ++a) {
            const Vec3 u = axes[(a + 1) % 3];
            const Vec3 v = axes[(a + 2) % 3];
            ImVec2 prev{};
            bool has_prev = false;
            for (int i = 0; i <= kSegs; ++i) {
                const float ang = (2.0f * kPi * float(i)) / float(kSegs);
                const Vec3 wp = add3(frame.origin_world, add3(mul3(u, std::cos(ang) * axis_len), mul3(v, std::sin(ang) * axis_len)));
                ImVec2 sp{};
                const bool ok = project_world_to_screen(cam, vp, wp, sp);
                if (ok && has_prev) {
                    const float d = dist_point_to_segment_px(mouse, prev, sp);
                    if (d < best_d) {
                        best_d = d;
                        best = handles[a];
                    }
                }
                prev = sp;
                has_prev = ok;
            }
        }
        if (best != GizmoHandle::None) return best;

        float best_scr = 12.5f;
        const float r_scr = 1.16f * axis_len;
        ImVec2 prev{};
        bool has_prev = false;
        for (int i = 0; i <= kSegs; ++i) {
            const float ang = (2.0f * kPi * float(i)) / float(kSegs);
            const Vec3 wp = add3(frame.origin_world, add3(mul3(cam.right, std::cos(ang) * r_scr), mul3(cam.up, std::sin(ang) * r_scr)));
            ImVec2 sp{};
            const bool ok = project_world_to_screen(cam, vp, wp, sp);
            if (ok && has_prev && dist_point_to_segment_px(mouse, prev, sp) < best_scr) {
                return GizmoHandle::RotScreen;
            }
            prev = sp;
            has_prev = ok;
        }
        return GizmoHandle::None;
    }

    // Center uniform box (Screen Move in Translate/Composite, Uniform Scale in Scale)
    if (std::hypot(mouse.x - center_px.x, mouse.y - center_px.y) <= (kHitThresholdPx - 1.0f)) {
        return GizmoHandle::UniformCenter;
    }

    // Explicit tip cube hit test in Scale mode so end handles are effortless to grab
    if (tool_ == GizmoTool::Scale) {
        const std::array<GizmoHandle, 3> handles{GizmoHandle::AxisX, GizmoHandle::AxisY, GizmoHandle::AxisZ};
        float best_tip_d = 13.5f;
        GizmoHandle best_tip = GizmoHandle::None;
        for (int a = 0; a < 3; ++a) {
            ImVec2 tip_px{};
            if (project_world_to_screen(cam, vp, add3(frame.origin_world, mul3(axes[a], axis_len)), tip_px)) {
                const float d = std::hypot(mouse.x - tip_px.x, mouse.y - tip_px.y);
                if (d < best_tip_d) {
                    best_tip_d = d;
                    best_tip = handles[a];
                }
            }
        }
        if (best_tip != GizmoHandle::None) return best_tip;
    }

    // Composite mode: scale cubes (0.76 * axis_len), quarter rotation arcs (0.58 * axis_len), outer screen ring (0.88 * axis_len)
    if (tool_ == GizmoTool::Composite) {
        const std::array<GizmoHandle, 3> scale_handles{GizmoHandle::ScaleX, GizmoHandle::ScaleY, GizmoHandle::ScaleZ};
        float best_sc_d = 12.5f;
        GizmoHandle best_sc = GizmoHandle::None;
        for (int a = 0; a < 3; ++a) {
            ImVec2 sc_px{};
            if (project_world_to_screen(cam, vp, add3(frame.origin_world, mul3(axes[a], 0.76f * axis_len)), sc_px)) {
                const float d = std::hypot(mouse.x - sc_px.x, mouse.y - sc_px.y);
                if (d < best_sc_d) {
                    best_sc_d = d;
                    best_sc = scale_handles[a];
                }
            }
        }
        if (best_sc != GizmoHandle::None) return best_sc;

        constexpr int kArcSegs = 16;
        const float r_arc = 0.58f * axis_len;
        float best_rot_d = 12.5f;
        GizmoHandle best_rot = GizmoHandle::None;
        const std::array<GizmoHandle, 3> rot_handles{GizmoHandle::RotX, GizmoHandle::RotY, GizmoHandle::RotZ};
        for (int a = 0; a < 3; ++a) {
            Vec3 u{}, v{};
            composite_arc_basis(cam, frame.origin_world, axes[(a + 1) % 3], axes[(a + 2) % 3], u, v);
            ImVec2 prev{};
            bool has_prev = false;
            for (int i = 0; i <= kArcSegs; ++i) {
                const float t = 0.06f + 0.88f * (float(i) / float(kArcSegs));
                const float ang = t * 0.5f * kPi;
                const Vec3 wp = add3(frame.origin_world, add3(mul3(u, std::cos(ang) * r_arc), mul3(v, std::sin(ang) * r_arc)));
                ImVec2 sp{};
                const bool ok = project_world_to_screen(cam, vp, wp, sp);
                if (ok && has_prev) {
                    const float d = dist_point_to_segment_px(mouse, prev, sp);
                    if (d < best_rot_d) {
                        best_rot_d = d;
                        best_rot = rot_handles[a];
                    }
                }
                prev = sp;
                has_prev = ok;
            }
        }
        if (best_rot != GizmoHandle::None) return best_rot;

        constexpr int kRingSegs = 48;
        const float r_scr = 0.88f * axis_len;
        ImVec2 prev{};
        bool has_prev = false;
        for (int i = 0; i <= kRingSegs; ++i) {
            const float ang = (2.0f * kPi * float(i)) / float(kRingSegs);
            const Vec3 wp = add3(frame.origin_world, add3(mul3(cam.right, std::cos(ang) * r_scr), mul3(cam.up, std::sin(ang) * r_scr)));
            ImVec2 sp{};
            const bool ok = project_world_to_screen(cam, vp, wp, sp);
            if (ok && has_prev && dist_point_to_segment_px(mouse, prev, sp) < 11.5f) {
                return GizmoHandle::RotScreen;
            }
            prev = sp;
            has_prev = ok;
        }
    }

    // Planar quads for Translate / Composite
    if (tool_ == GizmoTool::Translate || tool_ == GizmoTool::Composite) {
        const float q0 = (tool_ == GizmoTool::Composite) ? (0.20f * axis_len) : (0.25f * axis_len);
        const float q1 = (tool_ == GizmoTool::Composite) ? (0.38f * axis_len) : (0.52f * axis_len);
        struct PlaneDef {
            int a, b;
            GizmoHandle h;
        };
        const std::array<PlaneDef, 3> planes{{{0, 1, GizmoHandle::PlaneXY}, {0, 2, GizmoHandle::PlaneXZ}, {1, 2, GizmoHandle::PlaneYZ}}};
        for (const auto& pl : planes) {
            ImVec2 p0{}, p1{}, p2{}, p3{};
            const bool ok =
                project_world_to_screen(cam, vp, add3(frame.origin_world, add3(mul3(axes[pl.a], q0), mul3(axes[pl.b], q0))), p0) &&
                project_world_to_screen(cam, vp, add3(frame.origin_world, add3(mul3(axes[pl.a], q1), mul3(axes[pl.b], q0))), p1) &&
                project_world_to_screen(cam, vp, add3(frame.origin_world, add3(mul3(axes[pl.a], q1), mul3(axes[pl.b], q1))), p2) &&
                project_world_to_screen(cam, vp, add3(frame.origin_world, add3(mul3(axes[pl.a], q0), mul3(axes[pl.b], q1))), p3);
            if (ok && point_in_quad_px(mouse, p0, p1, p2, p3)) {
                return pl.h;
            }
        }
    }

    // 3 primary axes
    float best_d = kHitThresholdPx + 1.5f;
    GizmoHandle best = GizmoHandle::None;
    const float tip_scale = (tool_ == GizmoTool::Composite) ? 1.04f : 1.0f;
    const std::array<GizmoHandle, 3> handles{GizmoHandle::AxisX, GizmoHandle::AxisY, GizmoHandle::AxisZ};
    for (int a = 0; a < 3; ++a) {
        ImVec2 tip_px{};
        if (project_world_to_screen(cam, vp, add3(frame.origin_world, mul3(axes[a], axis_len * tip_scale)), tip_px)) {
            const float d = dist_point_to_segment_px(mouse, center_px, tip_px);
            if (d < best_d) {
                best_d = d;
                best = handles[a];
            }
        }
    }
    return best;
}

GizmoUpdateResult StudioGizmo::update_and_draw(ImDrawList* draw_list,
                                              const sdf_engine::CameraView& cam,
                                              const StudioViewportRect& vp,
                                              bool viewport_hovered,
                                              doc::SceneDocument& doc,
                                              const doc::SelectionState& sel) {
    GizmoUpdateResult res{};
    if (!sel.object_id) {
        reset_drag();
        hovered_handle_ = GizmoHandle::None;
        return res;
    }

    // Scale always uses local axes
    const GizmoSpace eff_space = (tool_ == GizmoTool::Scale) ? GizmoSpace::Local : space_;
    GizmoFrame frame = compute_selection_world_frame(doc, sel, eff_space);
    if (!frame.valid) {
        reset_drag();
        hovered_handle_ = GizmoHandle::None;
        return res;
    }
    frame.axes_world = resolved_axes(frame, cam);

    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 mouse = io.MousePos;

    if (active_handle_ == GizmoHandle::None) {
        hovered_handle_ = viewport_hovered ? hit_test(frame, cam, vp, mouse.x, mouse.y) : GizmoHandle::None;
        res.hovered = (hovered_handle_ != GizmoHandle::None);
        if (hovered_handle_ != GizmoHandle::None && viewport_hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            active_handle_ = hovered_handle_;
            drag_base_doc_ = doc;
            drag_sel_ = sel;
            drag_start_frame_ = frame;
            drag_start_mouse_ = mouse;
            has_drag_start_point_ = false;
            last_feedback_angle_deg_ = 0.0f;
            drag_feedback_text_[0] = '\0';

            const bool is_scale = is_scale_handle(tool_, active_handle_);
            const bool is_rot = is_rotation_handle(tool_, active_handle_);
            const bool editing_curve_pt = sel.shape_mode && sel.curve_point_idx >= 0;
            array_drag_active_ = io.KeyShift && !is_scale && !editing_curve_pt;
            array_drag_has_end_ = false;
            array_drag_last_delta_world_ = {0.0f, 0.0f, 0.0f};
            array_drag_last_angle_rad_ = 0.0f;
            if (array_drag_active_) {
                array_drag_count_ = get_selection_array_count(doc, sel, is_rot);
            }

            const StudioRay ray = screen_ray(cam, vp, mouse.x, mouse.y);
            if (active_handle_ == GizmoHandle::RotScreen) {
                ImVec2 c_px{};
                if (project_world_to_screen(cam, vp, frame.origin_world, c_px)) {
                    const float dx = mouse.x - c_px.x;
                    const float dy = mouse.y - c_px.y;
                    const float l = std::hypot(dx, dy);
                    drag_start_vec_ = (l > 1e-3f) ? Vec3{dx / l, dy / l, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
                    has_drag_start_point_ = true;
                }
            } else if (is_rot) {
                const int ax = rotation_axis_index(active_handle_);
                if (ax >= 0) {
                    Vec3 hit{};
                    if (intersect_ray_plane(ray, frame.origin_world, frame.axes_world[ax], hit)) {
                        drag_start_vec_ = norm3(sub3(hit, frame.origin_world), frame.axes_world[(ax + 1) % 3]);
                    } else {
                        drag_start_vec_ = frame.axes_world[(ax + 1) % 3];
                    }
                    has_drag_start_point_ = true;
                }
            } else if (active_handle_ == GizmoHandle::PlaneXY || active_handle_ == GizmoHandle::PlaneXZ || active_handle_ == GizmoHandle::PlaneYZ) {
                const Vec3 n = (active_handle_ == GizmoHandle::PlaneXY) ? frame.axes_world[2]
                             : (active_handle_ == GizmoHandle::PlaneXZ ? frame.axes_world[1] : frame.axes_world[0]);
                has_drag_start_point_ = intersect_ray_plane(ray, frame.origin_world, n, drag_start_point_);
            } else if (active_handle_ == GizmoHandle::UniformCenter) {
                if (tool_ == GizmoTool::Scale) {
                    has_drag_start_point_ = true;
                } else {
                    has_drag_start_point_ = intersect_ray_plane(ray, frame.origin_world, cam.forward, drag_start_point_);
                }
            } else if (is_scale) {
                const int ax = (tool_ == GizmoTool::Composite)
                                   ? scale_axis_index(active_handle_)
                                   : ((active_handle_ == GizmoHandle::AxisX) ? 0 : (active_handle_ == GizmoHandle::AxisY ? 1 : 2));
                if (ax >= 0) {
                    has_drag_start_point_ = closest_axis_param(frame.origin_world, frame.axes_world[ax], ray, drag_start_axis_t_);
                }
            } else if (active_handle_ == GizmoHandle::AxisX || active_handle_ == GizmoHandle::AxisY || active_handle_ == GizmoHandle::AxisZ) {
                const int ax = (active_handle_ == GizmoHandle::AxisX) ? 0 : (active_handle_ == GizmoHandle::AxisY ? 1 : 2);
                has_drag_start_point_ = closest_axis_param(frame.origin_world, frame.axes_world[ax], ray, drag_start_axis_t_);
            }

            res.drag_started = true;
            res.wants_mouse = true;
            res.drag_label = array_drag_active_ ? (is_rot ? "Radial Array Drag" : "Linear Array Drag")
                           : (is_rot ? "Gizmo Rotate" : (is_scale ? "Gizmo Scale" : "Gizmo Move"));
        }
    } else {
        res.hovered = true;
        res.wants_mouse = true;

        if (ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
            doc = drag_base_doc_;
            reset_drag();
            res.drag_cancelled = true;
        } else if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            const StudioRay ray = screen_ray(cam, vp, mouse.x, mouse.y);
            doc::SceneDocument next_doc = drag_base_doc_;
            bool changed = false;
            const bool snap = snap_enabled_ || io.KeyAlt;
            // Shift pressed AT drag start = Array Drag; Shift pressed MID-drag = Micro step (zero conflict!)
            const bool micro = !array_drag_active_ && io.KeyShift;
            if (array_drag_active_ && std::abs(io.MouseWheel) > 1e-4f) {
                int step = static_cast<int>(std::lround(io.MouseWheel));
                if (step == 0) step = (io.MouseWheel > 0.0f) ? 1 : -1;
                adjust_array_drag_count(step);
            }

            if (active_handle_ == GizmoHandle::SurfaceMicroRotate) {
                const float dx = mouse.x - drag_start_mouse_.x;
                const float dy = mouse.y - drag_start_mouse_.y;
                const float sens = micro ? 0.0012f : 0.0055f;
                float yaw = dx * sens;
                float pitch = dy * sens;
                if (snap) {
                    const float step = (micro ? 0.5f : 1.0f) * kDegToRad;
                    yaw = std::round(yaw / step) * step;
                    pitch = std::round(pitch / step) * step;
                }
                const float tot_deg = std::hypot(yaw, pitch) * kRadToDeg;
                last_feedback_angle_deg_ = tot_deg;
                std::snprintf(drag_feedback_text_, sizeof(drag_feedback_text_), "Micro %.1f deg", tot_deg);
                if (std::hypot(yaw, pitch) > 1e-6f) {
                    const Mat3d R_delta = mat3d_mul(axis_angle_mat3d(cam.up, yaw), axis_angle_mat3d(cam.right, pitch));
                    changed = apply_selection_world_rotation_mat(next_doc, drag_sel_, R_delta);
                }
            } else if (active_handle_ == GizmoHandle::SurfaceFreeMove) {
                const float dx_px = mouse.x - drag_start_mouse_.x;
                const float dy_px = mouse.y - drag_start_mouse_.y;
                const float fine = micro ? 0.2f : 1.0f;
                const float w = std::max(1.0f, vp.w);
                const float h = std::max(1.0f, vp.h);
                float sx = 2.0f * cam.proj_scale_x / w;
                float sy = 2.0f * cam.proj_scale_y / h;
                if (!cam.ortho) {
                    const float dist = std::max(0.1f, dot3(sub3(drag_start_frame_.origin_world, cam.eye), cam.forward));
                    sx *= dist;
                    sy *= dist;
                }
                Vec3 delta = add3(mul3(cam.right, dx_px * sx * fine), mul3(cam.up, -dy_px * sy * fine));
                if (snap && translate_snap_mm > 1e-4f) {
                    for (int a = 0; a < 3; ++a) {
                        delta[a] = std::round(delta[a] / translate_snap_mm) * translate_snap_mm;
                    }
                }
                if (array_drag_active_) {
                    array_drag_last_delta_world_ = delta;
                    array_drag_has_end_ = true;
                    const float span = len3(delta);
                    const float step_mm = span / static_cast<float>(std::max(1u, array_drag_count_ - 1u));
                    std::snprintf(drag_feedback_text_, sizeof(drag_feedback_text_), "Array N=%u | step=%.1f mm", array_drag_count_, step_mm);
                    changed = apply_selection_array_linear(next_doc, drag_sel_, array_drag_count_, delta);
                } else {
                    std::snprintf(drag_feedback_text_, sizeof(drag_feedback_text_), "Free %.1f mm", len3(delta));
                    changed = apply_selection_world_translation(next_doc, drag_sel_, delta);
                }
            } else if (active_handle_ == GizmoHandle::RotScreen) {
                ImVec2 c_px{};
                if (has_drag_start_point_ && project_world_to_screen(cam, vp, drag_start_frame_.origin_world, c_px)) {
                    const float dx = mouse.x - c_px.x;
                    const float dy = mouse.y - c_px.y;
                    const float l = std::hypot(dx, dy);
                    if (l > 2.0f || array_drag_active_) {
                        const float cx = (l > 2.0f) ? (dx / l) : drag_start_vec_[0];
                        const float cy = (l > 2.0f) ? (dy / l) : drag_start_vec_[1];
                        const float dot2 = std::clamp(drag_start_vec_[0] * cx + drag_start_vec_[1] * cy, -1.0f, 1.0f);
                        const float cross2 = drag_start_vec_[0] * cy - drag_start_vec_[1] * cx;
                        float angle = (l > 2.0f) ? std::atan2(cross2, dot2) * (micro ? 0.15f : 1.0f) : array_drag_last_angle_rad_;
                        if (snap && rotate_snap_deg > 1e-3f) {
                            const float step = (micro ? 1.0f : rotate_snap_deg) * kDegToRad;
                            angle = std::round(angle / step) * step;
                        }
                        const Vec3 neg_fwd{-cam.forward[0], -cam.forward[1], -cam.forward[2]};
                        last_feedback_angle_deg_ = angle * kRadToDeg;
                        if (array_drag_active_) {
                            array_drag_last_angle_rad_ = angle;
                            std::snprintf(drag_feedback_text_, sizeof(drag_feedback_text_), "Radial N=%u | %.1f deg", array_drag_count_, last_feedback_angle_deg_);
                            changed = apply_selection_array_radial(next_doc, drag_sel_, array_drag_count_, neg_fwd, angle);
                        } else {
                            std::snprintf(drag_feedback_text_, sizeof(drag_feedback_text_),
                                          micro ? "Micro %+.2f deg" : "Screen %+.1f deg", last_feedback_angle_deg_);
                            apply_selection_world_rotation(next_doc, drag_sel_, neg_fwd, angle);
                            changed = true;
                        }
                    }
                }
            } else if (is_rotation_handle(tool_, active_handle_)) {
                const int ax = rotation_axis_index(active_handle_);
                if (ax >= 0 && has_drag_start_point_) {
                    const Vec3& axis_dir = drag_start_frame_.axes_world[ax];
                    float angle = 0.0f;
                    bool got_angle = false;
                    Vec3 hit{};
                    if (std::abs(dot3(ray.d, axis_dir)) >= 0.18f &&
                        intersect_ray_plane(ray, drag_start_frame_.origin_world, axis_dir, hit)) {
                        const Vec3 cur_vec = norm3(sub3(hit, drag_start_frame_.origin_world), drag_start_vec_);
                        const float cos_a = std::clamp(dot3(drag_start_vec_, cur_vec), -1.0f, 1.0f);
                        const float sin_a = dot3(axis_dir, cross3(drag_start_vec_, cur_vec));
                        angle = std::atan2(sin_a, cos_a);
                        got_angle = true;
                    } else {
                        const Vec3 t3 = norm3(cross3(axis_dir, sub3(cam.eye, drag_start_frame_.origin_world)), cam.right);
                        ImVec2 o_px{}, t_px{};
                        if (project_world_to_screen(cam, vp, drag_start_frame_.origin_world, o_px) &&
                            project_world_to_screen(cam, vp, add3(drag_start_frame_.origin_world, mul3(t3, 0.25f)), t_px)) {
                            const float tx = t_px.x - o_px.x;
                            const float ty = t_px.y - o_px.y;
                            const float tl = std::hypot(tx, ty);
                            if (tl > 1e-3f) {
                                angle = ((mouse.x - drag_start_mouse_.x) * (tx / tl) +
                                         (mouse.y - drag_start_mouse_.y) * (ty / tl)) * 0.012f;
                                got_angle = true;
                            }
                        }
                    }
                    if (got_angle) {
                        if (micro) angle *= 0.15f;
                        if (snap && rotate_snap_deg > 1e-3f) {
                            const float step = (micro ? 1.0f : rotate_snap_deg) * kDegToRad;
                            angle = std::round(angle / step) * step;
                        }
                        last_feedback_angle_deg_ = angle * kRadToDeg;
                        if (array_drag_active_) {
                            array_drag_last_angle_rad_ = angle;
                            std::snprintf(drag_feedback_text_, sizeof(drag_feedback_text_), "Radial N=%u | %.1f deg", array_drag_count_, last_feedback_angle_deg_);
                            changed = apply_selection_array_radial(next_doc, drag_sel_, array_drag_count_, axis_dir, angle);
                        } else {
                            std::snprintf(drag_feedback_text_, sizeof(drag_feedback_text_),
                                          micro ? "Micro %+.2f deg" : "Rot %+.1f deg", last_feedback_angle_deg_);
                            apply_selection_world_rotation(next_doc, drag_sel_, axis_dir, angle);
                            changed = true;
                        }
                    }
                }
            } else if (is_scale_handle(tool_, active_handle_)) {
                float factor = 1.0f;
                const float fine = micro ? 0.2f : 1.0f;
                if (active_handle_ == GizmoHandle::UniformCenter) {
                    const float dy_px = (mouse.x - drag_start_mouse_.x) - (mouse.y - drag_start_mouse_.y);
                    factor = std::max(0.1f, 1.0f + dy_px * 0.005f * fine);
                    if (snap && scale_snap > 1e-4f) factor = std::max(scale_snap, std::round(factor / scale_snap) * scale_snap);
                    apply_selection_axis_scale(next_doc, drag_sel_, -1, factor);
                    std::snprintf(drag_feedback_text_, sizeof(drag_feedback_text_), "Scale x%.2f", factor);
                    changed = true;
                } else {
                    const int ax = (tool_ == GizmoTool::Composite)
                                       ? scale_axis_index(active_handle_)
                                       : ((active_handle_ == GizmoHandle::AxisX) ? 0 : (active_handle_ == GizmoHandle::AxisY ? 1 : 2));
                    float cur_t = 0.0f;
                    const float len = axis_length_world(drag_start_frame_, cam);
                    if (ax >= 0 && has_drag_start_point_ &&
                        closest_axis_param(drag_start_frame_.origin_world, drag_start_frame_.axes_world[ax], ray, cur_t)) {
                        factor = std::max(0.1f, 1.0f + ((cur_t - drag_start_axis_t_) * fine) / std::max(1.0f, len));
                        if (snap && scale_snap > 1e-4f) factor = std::max(scale_snap, std::round(factor / scale_snap) * scale_snap);

                        int doc_ax = ax;
                        if (eff_space != GizmoSpace::Local || space_ == GizmoSpace::Screen) {
                            const GizmoFrame local_f = compute_selection_world_frame(drag_base_doc_, drag_sel_, GizmoSpace::Local);
                            if (local_f.valid) {
                                float best_dot = -1.0f;
                                for (int b = 0; b < 3; ++b) {
                                    const float d = std::abs(dot3(drag_start_frame_.axes_world[ax], local_f.axes_world[b]));
                                    if (d > best_dot) {
                                        best_dot = d;
                                        doc_ax = b;
                                    }
                                }
                            }
                        }
                        apply_selection_axis_scale(next_doc, drag_sel_, doc_ax, factor);
                        std::snprintf(drag_feedback_text_, sizeof(drag_feedback_text_), "Scale x%.2f", factor);
                        changed = true;
                    }
                }
            } else {
                const float fine = micro ? 0.2f : 1.0f;
                Vec3 delta{0.0f, 0.0f, 0.0f};
                if (active_handle_ == GizmoHandle::AxisX || active_handle_ == GizmoHandle::AxisY || active_handle_ == GizmoHandle::AxisZ) {
                    const int ax = (active_handle_ == GizmoHandle::AxisX) ? 0 : (active_handle_ == GizmoHandle::AxisY ? 1 : 2);
                    float cur_t = 0.0f;
                    if (has_drag_start_point_ && closest_axis_param(drag_start_frame_.origin_world, drag_start_frame_.axes_world[ax], ray, cur_t)) {
                        float dt = (cur_t - drag_start_axis_t_) * fine;
                        if (snap && translate_snap_mm > 1e-4f) {
                            dt = std::round(dt / translate_snap_mm) * translate_snap_mm;
                        }
                        delta = mul3(drag_start_frame_.axes_world[ax], dt);
                        changed = true;
                    }
                } else {
                    const Vec3 n = (active_handle_ == GizmoHandle::PlaneXY) ? drag_start_frame_.axes_world[2]
                                 : (active_handle_ == GizmoHandle::PlaneXZ ? drag_start_frame_.axes_world[1]
                                 : (active_handle_ == GizmoHandle::PlaneYZ ? drag_start_frame_.axes_world[0] : cam.forward));
                    Vec3 cur_p{};
                    if (has_drag_start_point_ && intersect_ray_plane(ray, drag_start_frame_.origin_world, n, cur_p)) {
                        delta = mul3(sub3(cur_p, drag_start_point_), fine);
                        if (snap && translate_snap_mm > 1e-4f) {
                            for (int a = 0; a < 3; ++a) {
                                delta[a] = std::round(delta[a] / translate_snap_mm) * translate_snap_mm;
                            }
                        }
                        changed = true;
                    }
                }
                if (changed) {
                    if (array_drag_active_) {
                        array_drag_last_delta_world_ = delta;
                        array_drag_has_end_ = true;
                        const float span = len3(delta);
                        const float step_mm = span / static_cast<float>(std::max(1u, array_drag_count_ - 1u));
                        std::snprintf(drag_feedback_text_, sizeof(drag_feedback_text_), "Array N=%u | step=%.1f mm", array_drag_count_, step_mm);
                        apply_selection_array_linear(next_doc, drag_sel_, array_drag_count_, delta);
                    } else {
                        std::snprintf(drag_feedback_text_, sizeof(drag_feedback_text_), "Move %.1f mm", len3(delta));
                        apply_selection_world_translation(next_doc, drag_sel_, delta);
                    }
                }
            }

            if (changed) {
                doc = std::move(next_doc);
                res.drag_updated = true;
            }
        } else {
            reset_drag();
            res.drag_committed = true;
        }
    }

    // Draw 3D gizmo overlay on viewport ImDrawList
    if (draw_list) {
        GizmoFrame draw_frame = compute_selection_world_frame(doc, sel, eff_space);
        draw_frame.axes_world = resolved_axes(draw_frame, cam);
        ImVec2 c_px{};
        if (draw_frame.valid && project_world_to_screen(cam, vp, draw_frame.origin_world, c_px)) {
            draw_list->PushClipRect(ImVec2(vp.x, vp.y), ImVec2(vp.x + vp.w, vp.y + vp.h), true);
            const auto colors = kAxisColors();
            const ImU32 hi_col = IM_COL32(255, 225, 85, 255);
            const float axis_len = axis_length_world(draw_frame, cam);
            const std::array<GizmoHandle, 3> handles{GizmoHandle::AxisX, GizmoHandle::AxisY, GizmoHandle::AxisZ};
            const GizmoHandle cur_hi = (active_handle_ != GizmoHandle::None) ? active_handle_ : hovered_handle_;

            if (tool_ == GizmoTool::Rotate) {
                constexpr int kSegs = 48;
                for (int a = 0; a < 3; ++a) {
                    const Vec3 u = draw_frame.axes_world[(a + 1) % 3];
                    const Vec3 v = draw_frame.axes_world[(a + 2) % 3];
                    const ImU32 col = (cur_hi == handles[a]) ? hi_col : colors[a];
                    const float thick = (cur_hi == handles[a]) ? 3.5f : 2.2f;
                    ImVec2 prev{};
                    bool has_prev = false;
                    for (int i = 0; i <= kSegs; ++i) {
                        const float ang = (2.0f * kPi * float(i)) / float(kSegs);
                        const Vec3 wp = add3(draw_frame.origin_world,
                                             add3(mul3(u, std::cos(ang) * axis_len), mul3(v, std::sin(ang) * axis_len)));
                        ImVec2 sp{};
                        const bool ok = project_world_to_screen(cam, vp, wp, sp);
                        if (ok && has_prev) {
                            draw_list->AddLine(prev, sp, col, thick);
                        }
                        prev = sp;
                        has_prev = ok;
                    }
                }
                {
                    const ImU32 scr_col = (cur_hi == GizmoHandle::RotScreen) ? hi_col : IM_COL32(215, 222, 232, 185);
                    const float scr_t = (cur_hi == GizmoHandle::RotScreen) ? 3.0f : 1.7f;
                    const float r_scr = 1.16f * axis_len;
                    ImVec2 prev{};
                    bool has_prev = false;
                    for (int i = 0; i <= kSegs; ++i) {
                        const float ang = (2.0f * kPi * float(i)) / float(kSegs);
                        const Vec3 wp = add3(draw_frame.origin_world,
                                             add3(mul3(cam.right, std::cos(ang) * r_scr), mul3(cam.up, std::sin(ang) * r_scr)));
                        ImVec2 sp{};
                        const bool ok = project_world_to_screen(cam, vp, wp, sp);
                        if (ok && has_prev) draw_list->AddLine(prev, sp, scr_col, scr_t);
                        prev = sp;
                        has_prev = ok;
                    }
                }
                draw_list->AddCircleFilled(c_px, 4.5f, IM_COL32(240, 240, 245, 220));
            } else {
                if (tool_ == GizmoTool::Translate || tool_ == GizmoTool::Composite) {
                    const float q0 = (tool_ == GizmoTool::Composite) ? (0.20f * axis_len) : (0.25f * axis_len);
                    const float q1 = (tool_ == GizmoTool::Composite) ? (0.38f * axis_len) : (0.52f * axis_len);
                    struct PlaneDraw {
                        int a, b;
                        GizmoHandle h;
                        ImU32 fill;
                    };
                    const std::array<PlaneDraw, 3> planes{{
                        {0, 1, GizmoHandle::PlaneXY, IM_COL32(80, 145, 245, 85)},
                        {0, 2, GizmoHandle::PlaneXZ, IM_COL32(75, 220, 95, 85)},
                        {1, 2, GizmoHandle::PlaneYZ, IM_COL32(235, 75, 75, 85)},
                    }};
                    for (const auto& pl : planes) {
                        ImVec2 p0{}, p1{}, p2{}, p3{};
                        const bool ok =
                            project_world_to_screen(cam, vp, add3(draw_frame.origin_world, add3(mul3(draw_frame.axes_world[pl.a], q0), mul3(draw_frame.axes_world[pl.b], q0))), p0) &&
                            project_world_to_screen(cam, vp, add3(draw_frame.origin_world, add3(mul3(draw_frame.axes_world[pl.a], q1), mul3(draw_frame.axes_world[pl.b], q0))), p1) &&
                            project_world_to_screen(cam, vp, add3(draw_frame.origin_world, add3(mul3(draw_frame.axes_world[pl.a], q1), mul3(draw_frame.axes_world[pl.b], q1))), p2) &&
                            project_world_to_screen(cam, vp, add3(draw_frame.origin_world, add3(mul3(draw_frame.axes_world[pl.a], q0), mul3(draw_frame.axes_world[pl.b], q1))), p3);
                        if (ok) {
                            const bool hi = (cur_hi == pl.h);
                            draw_list->AddQuadFilled(p0, p1, p2, p3, hi ? IM_COL32(255, 225, 85, 140) : pl.fill);
                            draw_list->AddQuad(p0, p1, p2, p3, hi ? hi_col : IM_COL32(220, 225, 235, 160), 1.3f);
                        }
                    }
                }

                if (tool_ == GizmoTool::Composite) {
                    constexpr int kArcSegs = 16;
                    const float r_arc = 0.58f * axis_len;
                    const std::array<GizmoHandle, 3> rot_handles{GizmoHandle::RotX, GizmoHandle::RotY, GizmoHandle::RotZ};
                    for (int a = 0; a < 3; ++a) {
                        Vec3 u{}, v{};
                        composite_arc_basis(cam, draw_frame.origin_world,
                                            draw_frame.axes_world[(a + 1) % 3], draw_frame.axes_world[(a + 2) % 3], u, v);
                        const bool hi = (cur_hi == rot_handles[a]);
                        const ImU32 col = hi ? hi_col : colors[a];
                        const float thick = hi ? 3.8f : 2.3f;
                        ImVec2 prev{};
                        bool has_prev = false;
                        for (int i = 0; i <= kArcSegs; ++i) {
                            const float t = 0.06f + 0.88f * (float(i) / float(kArcSegs));
                            const float ang = t * 0.5f * kPi;
                            const Vec3 wp = add3(draw_frame.origin_world, add3(mul3(u, std::cos(ang) * r_arc), mul3(v, std::sin(ang) * r_arc)));
                            ImVec2 sp{};
                            const bool ok = project_world_to_screen(cam, vp, wp, sp);
                            if (ok && has_prev) draw_list->AddLine(prev, sp, col, thick);
                            prev = sp;
                            has_prev = ok;
                        }
                    }

                    constexpr int kRingSegs = 48;
                    const float r_scr = 0.88f * axis_len;
                    const bool scr_hi = (cur_hi == GizmoHandle::RotScreen);
                    const ImU32 scr_col = scr_hi ? hi_col : IM_COL32(215, 222, 234, 175);
                    const float scr_t = scr_hi ? 3.0f : 1.6f;
                    ImVec2 prev{};
                    bool has_prev = false;
                    for (int i = 0; i <= kRingSegs; ++i) {
                        const float ang = (2.0f * kPi * float(i)) / float(kRingSegs);
                        const Vec3 wp = add3(draw_frame.origin_world,
                                             add3(mul3(cam.right, std::cos(ang) * r_scr), mul3(cam.up, std::sin(ang) * r_scr)));
                        ImVec2 sp{};
                        const bool ok = project_world_to_screen(cam, vp, wp, sp);
                        if (ok && has_prev) draw_list->AddLine(prev, sp, scr_col, scr_t);
                        prev = sp;
                        has_prev = ok;
                    }
                }

                const char* axis_names[3] = {"X", "Y", "Z"};
                const float tip_scale = (tool_ == GizmoTool::Composite) ? 1.04f : 1.0f;
                const std::array<GizmoHandle, 3> scale_handles{GizmoHandle::ScaleX, GizmoHandle::ScaleY, GizmoHandle::ScaleZ};
                for (int a = 0; a < 3; ++a) {
                    ImVec2 tip{};
                    if (!project_world_to_screen(cam, vp, add3(draw_frame.origin_world, mul3(draw_frame.axes_world[a], axis_len * tip_scale)), tip)) {
                        continue;
                    }
                    const bool hi = (cur_hi == handles[a]);
                    const ImU32 col = hi ? hi_col : colors[a];
                    const float thick = hi ? 3.8f : 2.6f;
                    draw_list->AddLine(c_px, tip, col, thick);

                    if (tool_ == GizmoTool::Scale) {
                        draw_list->AddRectFilled(ImVec2(tip.x - 5.0f, tip.y - 5.0f), ImVec2(tip.x + 5.0f, tip.y + 5.0f), col);
                    } else if (tool_ == GizmoTool::Composite) {
                        const float dx = tip.x - c_px.x;
                        const float dy = tip.y - c_px.y;
                        const float dl = std::hypot(dx, dy);
                        if (dl > 8.0f) {
                            const float ux = dx / dl;
                            const float uy = dy / dl;
                            const float px = -uy;
                            const float py = ux;
                            const ImVec2 b0(tip.x - ux * 10.0f + px * 4.5f, tip.y - uy * 10.0f + py * 4.5f);
                            const ImVec2 b1(tip.x - ux * 10.0f - px * 4.5f, tip.y - uy * 10.0f - py * 4.5f);
                            draw_list->AddTriangleFilled(tip, b0, b1, col);
                        } else {
                            draw_list->AddCircleFilled(tip, 4.5f, col);
                        }
                        ImVec2 sc_px{};
                        if (project_world_to_screen(cam, vp, add3(draw_frame.origin_world, mul3(draw_frame.axes_world[a], 0.76f * axis_len)), sc_px)) {
                            const bool shi = (cur_hi == scale_handles[a]);
                            const ImU32 scol = shi ? hi_col : colors[a];
                            draw_list->AddRectFilled(ImVec2(sc_px.x - 4.5f, sc_px.y - 4.5f), ImVec2(sc_px.x + 4.5f, sc_px.y + 4.5f), scol);
                            draw_list->AddRect(ImVec2(sc_px.x - 4.5f, sc_px.y - 4.5f), ImVec2(sc_px.x + 4.5f, sc_px.y + 4.5f),
                                               IM_COL32(20, 22, 26, 220), 0.0f, 0, 1.2f);
                        }
                    } else {
                        draw_list->AddCircleFilled(tip, 5.0f, col);
                    }
                    draw_list->AddText(ImVec2(tip.x + 7.0f, tip.y - 7.0f), col, axis_names[a]);
                }

                const ImU32 center_col = (cur_hi == GizmoHandle::UniformCenter) ? hi_col : IM_COL32(235, 240, 248, 230);
                draw_list->AddRectFilled(ImVec2(c_px.x - 5.0f, c_px.y - 5.0f), ImVec2(c_px.x + 5.0f, c_px.y + 5.0f), center_col);
                draw_list->AddRect(ImVec2(c_px.x - 5.0f, c_px.y - 5.0f), ImVec2(c_px.x + 5.0f, c_px.y + 5.0f),
                                   IM_COL32(22, 25, 30, 220), 0.0f, 0, 1.2f);
            }

            if (active_handle_ != GizmoHandle::None && drag_feedback_text_[0] != '\0') {
                if (active_handle_ == GizmoHandle::SurfaceMicroRotate) {
                    draw_list->AddLine(c_px, mouse, IM_COL32(255, 210, 90, 175), 1.4f);
                    draw_list->AddCircle(c_px, 12.0f, IM_COL32(255, 210, 90, 190), 24, 1.5f);
                }
                if (array_drag_active_ && array_drag_has_end_ && array_drag_count_ >= 2u) {
                    const Vec3 end_w = add3(drag_start_frame_.origin_world, array_drag_last_delta_world_);
                    ImVec2 s0_px{}, s1_px{};
                    if (project_world_to_screen(cam, vp, drag_start_frame_.origin_world, s0_px) &&
                        project_world_to_screen(cam, vp, end_w, s1_px)) {
                        draw_list->AddLine(s0_px, s1_px, IM_COL32(95, 215, 255, 220), 2.0f);
                        const uint32_t dot_n = std::min(array_drag_count_, 32u);
                        for (uint32_t di = 0u; di < dot_n; ++di) {
                            const float f = static_cast<float>(di) / static_cast<float>(std::max(1u, dot_n - 1u));
                            const Vec3 wp = add3(drag_start_frame_.origin_world, mul3(array_drag_last_delta_world_, f));
                            ImVec2 dp{};
                            if (project_world_to_screen(cam, vp, wp, dp)) {
                                draw_list->AddCircleFilled(dp, 3.6f, IM_COL32(115, 230, 255, 240));
                            }
                        }
                    }
                }
                const ImVec2 ts = ImGui::CalcTextSize(drag_feedback_text_);
                const ImVec2 box_min(mouse.x + 14.0f, mouse.y - 26.0f);
                const ImVec2 box_max(box_min.x + ts.x + 12.0f, box_min.y + ts.y + 8.0f);
                draw_list->AddRectFilled(box_min, box_max, IM_COL32(24, 30, 38, 225), 4.0f);
                draw_list->AddRect(box_min, box_max, IM_COL32(75, 145, 235, 220), 4.0f, 0, 1.0f);
                draw_list->AddText(ImVec2(box_min.x + 6.0f, box_min.y + 4.0f), IM_COL32(245, 248, 252, 255), drag_feedback_text_);
            }

            draw_list->PopClipRect();
        }
    }

    return res;
}

} // namespace sdf_studio
