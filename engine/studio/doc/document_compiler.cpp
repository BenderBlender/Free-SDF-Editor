#include "document_compiler.h"
#include "contour_builder.h"
#include "dirty_region.h"
#include "sdf_cpu_api.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <unordered_map>

namespace sdf_studio::doc {

namespace {

using Vec3d = std::array<double, 3>;

// Column-major 3x3 basis [col0, col1, col2].
struct Mat3 {
    std::array<Vec3d, 3> cols{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
};

Mat3 mat3_from_mcsg_r(const std::array<float, 9>& r) {
    // MagicaCSG .mcsg stores 3x3 basis matrices column-major: [col0.xyz, col1.xyz, col2.xyz].
    Mat3 m;
    m.cols[0] = {static_cast<double>(r[0]), static_cast<double>(r[1]), static_cast<double>(r[2])};
    m.cols[1] = {static_cast<double>(r[3]), static_cast<double>(r[4]), static_cast<double>(r[5])};
    m.cols[2] = {static_cast<double>(r[6]), static_cast<double>(r[7]), static_cast<double>(r[8])};
    return m;
}

Vec3d mat3_mul_vec(const Mat3& m, const Vec3d& v) {
    return {
        m.cols[0][0] * v[0] + m.cols[1][0] * v[1] + m.cols[2][0] * v[2],
        m.cols[0][1] * v[0] + m.cols[1][1] * v[1] + m.cols[2][1] * v[2],
        m.cols[0][2] * v[0] + m.cols[1][2] * v[1] + m.cols[2][2] * v[2],
    };
}

Mat3 mat3_mul(const Mat3& a, const Mat3& b) {
    Mat3 out;
    out.cols[0] = mat3_mul_vec(a, b.cols[0]);
    out.cols[1] = mat3_mul_vec(a, b.cols[1]);
    out.cols[2] = mat3_mul_vec(a, b.cols[2]);
    return out;
}

double mat3_det(const Mat3& m) {
    const auto& c0 = m.cols[0];
    const auto& c1 = m.cols[1];
    const auto& c2 = m.cols[2];
    return c0[0] * (c1[1] * c2[2] - c1[2] * c2[1]) -
           c1[0] * (c0[1] * c2[2] - c0[2] * c2[1]) +
           c2[0] * (c0[1] * c1[2] - c0[2] * c1[1]);
}

// Rigid Z-up (MagicaCSG) -> Y-up (Engine) rotation: (x, y, z) -> (x, z, -y), det = +1.
Mat3 mat3_zup_to_yup() {
    Mat3 m;
    m.cols[0] = {1.0, 0.0, 0.0};
    m.cols[1] = {0.0, 0.0, -1.0};
    m.cols[2] = {0.0, 1.0, 0.0};
    return m;
}

// Re-maps Engine local Y-axis to primitive Z-axis: local_mcsg = P * local_eng
// (X_eng->X_mcsg, Y_eng->Z_mcsg, Z_eng->-Y_mcsg).
Mat3 mat3_eng_y_to_mcsg_z() {
    Mat3 m;
    m.cols[0] = {1.0, 0.0, 0.0};
    m.cols[1] = {0.0, 0.0, 1.0};
    m.cols[2] = {0.0, -1.0, 0.0};
    return m;
}

// Re-maps Engine +Z to local +Y_mcsg (right-handed, det = +1) for MagicaCSG Revolve around Y.
Mat3 mat3_mcsg_y_as_z() {
    Mat3 m;
    m.cols[0] = {1.0, 0.0, 0.0};
    m.cols[1] = {0.0, 0.0, -1.0};
    m.cols[2] = {0.0, 1.0, 0.0};
    return m;
}

bool is_local_axis_self_symmetric(const CsgOpNode& n, int axis) {
    if ((n.has_half && (n.half_mask & (1u << axis)) != 0u) || n.slice_enabled) return false;
    const bool has_cone = n.cone_iso || (n.has_cone_pct && n.cone_pct > 1e-4f) || (n.has_cone_v && n.cone_v > 1e-4f);
    if (n.type == "sphere" || n.type == "ellipsoid" || n.type == "capsule" ||
        n.type == "coin" || n.type == "link" || n.type == "stretched_cylinder") {
        return true;
    }
    if (n.type == "cube" || n.type == "cylinder" || n.type == "hex_prism") {
        return (axis != 2) || (!has_cone && n.op != "revolve");
    }
    if (n.type == "polygon") {
        const int sides = (n.has_n_sides && n.n_sides >= 3) ? n.n_sides : 6;
        if (axis == 0 && n.op != "revolve") return true;
        if (axis == 1 && (sides % 2 == 0) && n.op != "revolve") return true;
        if (axis == 2 && !has_cone && n.op != "torus") return true;
        return false;
    }
    return false;
}

sdf_engine::Transform make_engine_transform(const Vec3d& pos, const Mat3& r_cols) {
    const float basis[9]{
        static_cast<float>(r_cols.cols[0][0]), static_cast<float>(r_cols.cols[0][1]), static_cast<float>(r_cols.cols[0][2]),
        static_cast<float>(r_cols.cols[1][0]), static_cast<float>(r_cols.cols[1][1]), static_cast<float>(r_cols.cols[1][2]),
        static_cast<float>(r_cols.cols[2][0]), static_cast<float>(r_cols.cols[2][1]), static_cast<float>(r_cols.cols[2][2]),
    };
    return sdf::make_transform_from_basis(
        sdf::Vec3(static_cast<float>(pos[0]), static_cast<float>(pos[1]), static_cast<float>(pos[2])),
        basis,
        1.0f);
}

sdf_engine::Edit make_world_edit(sdf_engine::PrimitiveType type,
                                   sdf_engine::Operation op,
                                   sdf_engine::BlendMode blend,
                                   float blend_k,
                                   const sdf_engine::Transform& tr,
                                   const float params[8],
                                   uint32_t group_id,
                                   const sdf_engine::EditMaterial& mat) {
    sdf_engine::Edit e{};
    e.type = type;
    e.op = op;
    e.blend = blend;
    e.blend_radius_k = blend_k;
    e.transform = tr;
    for (int i = 0; i < 8; ++i) e.params[i] = params[i];
    e.group_id = group_id;
    sdf_engine::pack_edit_material(e, mat);
    return e;
}

const ExtraField* find_extra_field(const std::vector<ExtraField>& fields, const char* key) {
    for (const auto& ef : fields) {
        if (ef.key == key) return &ef;
    }
    return nullptr;
}

float parse_extra_float(const CsgOpNode& node, const char* key, float def_val) {
    const auto* ef = find_extra_field(node.extra_fields, key);
    if (!ef || ef->value.empty()) return def_val;
    char* endp = nullptr;
    const double v = std::strtod(ef->value.c_str(), &endp);
    return (endp != ef->value.c_str() && std::isfinite(v)) ? static_cast<float>(v) : def_val;
}

bool parse_rgb_extra(const std::string& str, std::array<uint8_t, 3>& out_rgb, bool* out_visible_alpha) {
    double v[4]{0.0, 0.0, 0.0, 255.0};
    int count = 0;
    const char* p = str.c_str();
    while (*p && count < 4) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
        if (!*p) break;
        char* endp = nullptr;
        const double dv = std::strtod(p, &endp);
        if (endp == p) break;
        if (std::isfinite(dv)) v[count++] = dv;
        p = endp;
    }
    if (count < 3) return false;
    for (int i = 0; i < 3; ++i) {
        out_rgb[i] = static_cast<uint8_t>(std::clamp(std::lround(v[i]), 0L, 255L));
    }
    if (out_visible_alpha) *out_visible_alpha = (count < 4) || (v[3] > 0.5);
    return true;
}

sdf_engine::EditMaterial build_op_material(const SceneDocument& doc,
                                             const ObjectNode& obj,
                                             const CsgOpNode& node,
                                             bool affect_color,
                                             bool allow_neutral_pbr_fallback = true) {
    sdf_engine::EditMaterial m{};
    uint32_t obj_mtl_idx = obj.mid;
    if (const auto* mtl_ef = find_extra_field(node.extra_fields, "mtl")) {
        char* endp = nullptr;
        const long slot = std::strtol(mtl_ef->value.c_str(), &endp, 10);
        if (endp != mtl_ef->value.c_str()) {
            if (slot == 1) {
                obj_mtl_idx = obj.mid2;
            } else if (slot >= 2) {
                obj_mtl_idx = static_cast<uint32_t>(slot);
            }
        }
    }
    MaterialDef mdef{};
    if (obj_mtl_idx < doc.materials.size()) {
        mdef = doc.materials[obj_mtl_idx];
    }
    m.rough = mdef.rough;
    m.metal = mdef.metal;
    m.emit = mdef.emit;
    m.ior = mdef.ior;
    m.material_id = static_cast<uint16_t>(std::min<uint32_t>(obj_mtl_idx, 65535u));
    m.affect_color = affect_color;

    const bool has_pbr_override =
        (obj_mtl_idx < doc.materials.size()) &&
        (std::abs(mdef.rough - 0.35f) > 1e-4f || mdef.metal > 1e-4f ||
         mdef.emit > 1e-4f || std::abs(mdef.ior - 1.5f) > 1e-4f ||
         mdef.shader_type != 0u || mdef.proc_mode != 0u || (mdef.flags & ~1u) != 0u ||
         mdef.coat_weight > 1e-4f || mdef.edge_wear > 1e-4f ||
         mdef.cavity_strength > 1e-4f || mdef.albedo_override > 1e-4f);

    if (node.has_rgb) {
        m.rgb = node.rgb;
        m.has_color = true;
    } else if (const auto* pal_ef = find_extra_field(node.extra_fields, "pal"); pal_ef && doc.has_palette) {
        char* endp = nullptr;
        const long idx = std::strtol(pal_ef->value.c_str(), &endp, 10);
        if (endp != pal_ef->value.c_str() && idx >= 0 && idx < 256) {
            m.rgb = doc.palette[static_cast<size_t>(idx)];
            m.palette_idx = static_cast<uint8_t>(idx);
            m.has_palette = true;
            m.has_color = true;
        }
    }
    if (!m.has_color) {
        if (const auto* col_ef = find_extra_field(mdef.extra_fields, "color")) {
            std::array<uint8_t, 3> c{};
            bool vis_alpha = true;
            if (parse_rgb_extra(col_ef->value, c, &vis_alpha) && vis_alpha) {
                m.rgb = c;
                m.has_color = true;
            }
        }
    }
    if (!m.has_color && has_pbr_override) {
        if ((mdef.flags & sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE) != 0u || mdef.albedo_override > 0.001f) {
            m.rgb = {
                static_cast<uint8_t>(std::clamp(std::round(mdef.albedo_rgb[0] * 255.0f), 0.0f, 255.0f)),
                static_cast<uint8_t>(std::clamp(std::round(mdef.albedo_rgb[1] * 255.0f), 0.0f, 255.0f)),
                static_cast<uint8_t>(std::clamp(std::round(mdef.albedo_rgb[2] * 255.0f), 0.0f, 255.0f))
            };
            m.has_color = true;
        } else if (allow_neutral_pbr_fallback) {
            m.rgb = {200u, 200u, 200u};
            m.has_color = true;
        }
    }
    m.has_pbr = m.has_color || has_pbr_override;
    return m;
}

void append_compiled_edit(const sdf_engine::Edit& we,
                          sdf_engine::Engine::EditID eid,
                          uint32_t obj_id,
                          uint32_t grp_id,
                          uint32_t node_id,
                          uint8_t mirror_copy_mask,
                          CompiledStudioScene& out) {
    const uint32_t idx = static_cast<uint32_t>(out.world_edits.size());
    out.world_edits.push_back(we);
    if (const auto b = sdf::edit_influence_bounds0(we)) {
        if (!out.has_bounds) {
            out.bounds_min = {b->lower[0], b->lower[1], b->lower[2]};
            out.bounds_max = {b->upper[0], b->upper[1], b->upper[2]};
            out.has_bounds = true;
        } else {
            for (int a = 0; a < 3; ++a) {
                out.bounds_min[a] = std::min(out.bounds_min[a], b->lower[a]);
                out.bounds_max[a] = std::max(out.bounds_max[a], b->upper[a]);
            }
        }
    }
    out.gpu_to_edit_id.push_back(eid);
    out.pick_map.push_back({eid, obj_id, grp_id, node_id, (mirror_copy_mask & 1u) != 0u, mirror_copy_mask});
    sdf::BrickInstruction ins{};
    ins.kind = sdf::BrickInstructionKind::Edit;
    ins.edit_index = idx;
    out.instructions.push_back(ins);
    ++out.stats.emitted_edits;
}

Vec3d v3d_add(const Vec3d& a, const Vec3d& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
Vec3d v3d_sub(const Vec3d& a, const Vec3d& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
Vec3d v3d_mul(const Vec3d& a, double s) { return {a[0] * s, a[1] * s, a[2] * s}; }
double v3d_dot(const Vec3d& a, const Vec3d& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
Vec3d v3d_cross(const Vec3d& a, const Vec3d& b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
double v3d_len(const Vec3d& a) { return std::sqrt(v3d_dot(a, a)); }
Vec3d v3d_norm(const Vec3d& a, const Vec3d& fallback = {0.0, 0.0, 1.0}) {
    const double l = v3d_len(a);
    return (l > 1e-8) ? Vec3d{a[0] / l, a[1] / l, a[2] / l} : fallback;
}

// Advances Bishop parallel-transport frame along tangent t_new without twist flips.
Mat3 advance_bishop_frame(const Vec3d& t_new, const Mat3* prev_frame) {
    const Vec3d z = v3d_norm(t_new, {0.0, 0.0, 1.0});
    Vec3d x{};
    if (prev_frame) {
        const Vec3d& x0 = prev_frame->cols[0];
        x = v3d_sub(x0, v3d_mul(z, v3d_dot(x0, z)));
    }
    if (v3d_len(x) < 1e-5) {
        const Vec3d ref = (std::abs(z[1]) < 0.9) ? Vec3d{0.0, 1.0, 0.0} : Vec3d{1.0, 0.0, 0.0};
        x = v3d_cross(ref, z);
    }
    x = v3d_norm(x, {1.0, 0.0, 0.0});
    const Vec3d y = v3d_norm(v3d_cross(z, x), {0.0, 1.0, 0.0});
    x = v3d_norm(v3d_cross(y, z), {1.0, 0.0, 0.0});
    Mat3 m{};
    m.cols[0] = x;
    m.cols[1] = y;
    m.cols[2] = z;
    return m;
}

uint32_t append_contour_slice_dedup(CompiledStudioScene& out,
                                    const std::vector<sdf_engine::ContourSegGPU>& segs,
                                    std::unordered_map<uint64_t, std::vector<uint32_t>>& dedup_buckets) {
    if (segs.empty()) return 0u;
    uint64_t h = 14695981039346656037ull ^ static_cast<uint64_t>(segs.size());
    const uint8_t* raw = reinterpret_cast<const uint8_t*>(segs.data());
    const size_t nbytes = segs.size() * sizeof(sdf_engine::ContourSegGPU);
    for (size_t i = 0; i < nbytes; ++i) {
        h ^= raw[i];
        h *= 1099511628211ull;
    }
    const uint32_t seg_count = static_cast<uint32_t>(segs.size());
    auto& bucket = dedup_buckets[h];
    for (const uint32_t start : bucket) {
        if (size_t(start) + seg_count <= out.contours.size() &&
            std::memcmp(out.contours.data() + start, segs.data(), nbytes) == 0) {
            return start;
        }
    }
    const uint32_t start = static_cast<uint32_t>(out.contours.size());
    out.contours.insert(out.contours.end(), segs.begin(), segs.end());
    bucket.push_back(start);
    return start;
}

uint32_t pack_tube_flags_u32(uint32_t rib_style, uint32_t sec_kind, uint32_t cap_s, uint32_t cap_e, float duty) {
    const int dq = std::clamp(static_cast<int>(std::lround(duty * 16.0f)), 2, 14);
    return (rib_style & 3u) |
           ((sec_kind & 3u) << 2) |
           ((cap_s & 3u) << 4) |
           ((cap_e & 3u) << 6) |
           (static_cast<uint32_t>(dq) << 8);
}

float pack_arc_flags_and_phase(uint32_t flags, float s_start, float rib_period, bool has_rib) {
    float qphase = 0.0f;
    if (has_rib && rib_period > 1e-4f) {
        const double wrap = std::fmod(std::max(0.0, static_cast<double>(s_start)), static_cast<double>(rib_period));
        const double frac = wrap / static_cast<double>(rib_period);
        qphase = static_cast<float>(std::clamp(std::floor(frac * 2048.0 + 0.5) / 2048.0, 0.0, 2047.0 / 2048.0));
    }
    return static_cast<float>(flags) + qphase;
}

Vec3d mat3_mul_transpose_vec(const Mat3& m, const Vec3d& v) {
    return {v3d_dot(m.cols[0], v), v3d_dot(m.cols[1], v), v3d_dot(m.cols[2], v)};
}

struct BuiltCurveSpan {
    bool is_arc = false;
    Vec3d A{};
    Vec3d B{};
    Vec3d N0{1.0, 0.0, 0.0};
    Vec3d C{};
    Vec3d U{1.0, 0.0, 0.0};
    Vec3d W{0.0, 0.0, 1.0};
    double Rb = 0.0;
    double theta_h = 0.0;
    double len = 0.0;
    double s_start = 0.0;
    float r0 = 1.0f;
    float r1 = 1.0f;
    double u0 = 0.0;
    double u1 = 1.0;
    double phi0 = 0.0;
    double dphi = 0.0;

    Vec3d start_tangent() const {
        if (!is_arc) return v3d_norm(v3d_sub(B, A));
        const double st = std::sin(theta_h), ct = std::cos(theta_h);
        return v3d_norm(v3d_add(v3d_mul(U, st), v3d_mul(W, ct)));
    }
    Vec3d eval_pos(double tau) const {
        tau = std::clamp(tau, 0.0, 1.0);
        if (!is_arc) return v3d_add(A, v3d_mul(v3d_sub(B, A), tau));
        const double th = (2.0 * tau - 1.0) * theta_h;
        return v3d_add(C, v3d_mul(v3d_add(v3d_mul(U, std::cos(th)), v3d_mul(W, std::sin(th))), Rb));
    }
    Vec3d eval_tan(double tau) const {
        if (!is_arc) return v3d_norm(v3d_sub(B, A));
        const double th = (2.0 * std::clamp(tau, 0.0, 1.0) - 1.0) * theta_h;
        return v3d_norm(v3d_add(v3d_mul(U, -std::sin(th)), v3d_mul(W, std::cos(th))));
    }
};

void push_line_curve_span(std::vector<BuiltCurveSpan>& out_spans,
                          const Vec3d& A, const Vec3d& B, double u0, double u1) {
    const double len = v3d_len(v3d_sub(B, A));
    if (len < 1e-5) return;
    BuiltCurveSpan sp{};
    sp.is_arc = false;
    sp.A = A;
    sp.B = B;
    sp.len = len;
    sp.u0 = u0;
    sp.u1 = u1;
    out_spans.push_back(sp);
}

void push_sub_arc_or_line(std::vector<BuiltCurveSpan>& out_spans,
                          const Vec3d& A, const Vec3d& Q, const Vec3d& B, double u0, double u1) {
    constexpr double kPi = 3.14159265358979323846;
    const Vec3d chord = v3d_sub(B, A);
    const double c_len = v3d_len(chord);
    if (c_len < 1e-5) return;
    const Vec3d d_a = v3d_sub(Q, A);
    const Vec3d d_b = v3d_sub(B, Q);
    if (v3d_len(d_a) < 1e-6 || v3d_len(d_b) < 1e-6) {
        push_line_curve_span(out_spans, A, B, u0, u1);
        return;
    }
    const Vec3d t_a = v3d_norm(d_a);
    const Vec3d t_b = v3d_norm(d_b);
    const double dot_ab = std::clamp(v3d_dot(t_a, t_b), -1.0, 1.0);
    const double cr_ab = v3d_len(v3d_cross(t_a, t_b));
    const double theta_h = 0.5 * std::atan2(cr_ab, dot_ab);
    const Vec3d chord_mid = v3d_mul(v3d_add(A, B), 0.5);
    const Vec3d q_off = v3d_sub(Q, chord_mid);
    const double q_len = v3d_len(q_off);
    if (theta_h < 0.015 || q_len < 2e-3 * c_len || theta_h > 0.49 * kPi) {
        push_line_curve_span(out_spans, A, B, u0, u1);
        return;
    }
    const double sin_th = std::sin(theta_h);
    const double Rb = (0.5 * c_len) / std::max(1e-6, sin_th);
    if (!std::isfinite(Rb) || Rb > 40.0 * c_len) {
        push_line_curve_span(out_spans, A, B, u0, u1);
        return;
    }
    const Vec3d U = v3d_mul(q_off, 1.0 / q_len);
    const Vec3d W = v3d_mul(chord, 1.0 / c_len);
    BuiltCurveSpan sp{};
    sp.is_arc = true;
    sp.A = A;
    sp.B = B;
    sp.C = v3d_sub(chord_mid, v3d_mul(U, Rb * std::cos(theta_h)));
    sp.U = U;
    sp.W = W;
    sp.Rb = Rb;
    sp.theta_h = theta_h;
    sp.len = 2.0 * theta_h * Rb;
    sp.u0 = u0;
    sp.u1 = u1;
    out_spans.push_back(sp);
}

void append_g1_biarc_or_line(std::vector<BuiltCurveSpan>& out_spans,
                             const Vec3d& P0, const Vec3d& T0, double u0,
                             const Vec3d& P1, const Vec3d& T1, double u1) {
    const Vec3d V = v3d_sub(P1, P0);
    const double L = v3d_len(V);
    if (L < 1e-5) return;
    const Vec3d D = v3d_mul(V, 1.0 / L);
    if (v3d_dot(T0, D) > 0.9999 && v3d_dot(T1, D) > 0.9999) {
        push_line_curve_span(out_spans, P0, P1, u0, u1);
        return;
    }
    const double A = 2.0 * (1.0 - std::clamp(v3d_dot(T0, T1), -1.0, 1.0));
    const double B = v3d_dot(V, v3d_add(T0, T1));
    const double denom = B + std::sqrt(std::max(0.0, B * B + A * L * L));
    if (denom <= 1e-5 * L) {
        push_line_curve_span(out_spans, P0, P1, u0, u1);
        return;
    }
    const double d = (L * L) / denom;
    if (!std::isfinite(d) || d <= 1e-5 || d > 2.5 * L) {
        push_line_curve_span(out_spans, P0, P1, u0, u1);
        return;
    }
    const Vec3d Q0 = v3d_add(P0, v3d_mul(T0, d));
    const Vec3d Q1 = v3d_sub(P1, v3d_mul(T1, d));
    const Vec3d M = v3d_mul(v3d_add(Q0, Q1), 0.5);
    const double um = 0.5 * (u0 + u1);
    push_sub_arc_or_line(out_spans, P0, Q0, M, u0, um);
    push_sub_arc_or_line(out_spans, M, Q1, P1, um, u1);
}

struct PipeJointAnchor {
    Vec3d pos{};
    Vec3d dir{};
    Vec3d lateral_hint{};
    float r_mm = 2.0f;
    bool is_corner = false;
    bool is_start = false;
};

template <typename PushFn>
void emit_fitting_geometry(const SceneDocument& doc,
                           const sdf_engine::EditMaterial& op_mat,
                           const Vec3d& f_pos,
                           const Vec3d& f_dir,
                           const Vec3d& lateral_hint,
                           float f_rt,
                           float sec_wall_mm,
                           TubeFittingKind kind,
                           PipeJointKind pipe_joint,
                           bool is_pipe_joint,
                           bool is_start_side,
                           float fw,
                           float r_add,
                           float ch,
                           int32_t mat_override,
                           sdf_engine::Operation base_op,
                           sdf_engine::BlendMode base_blend,
                           float base_k,
                           bool can_nest_bore,
                           PushFn&& push_edit_direct,
                           CompiledStudioScene& out) {
    Mat3 f_zbasis = advance_bishop_frame(f_dir, nullptr);
    if (v3d_len(lateral_hint) > 1e-4) {
        Vec3d lx = v3d_sub(lateral_hint, v3d_mul(f_zbasis.cols[2], v3d_dot(lateral_hint, f_zbasis.cols[2])));
        if (v3d_len(lx) > 1e-4) {
            f_zbasis.cols[0] = v3d_norm(lx);
            f_zbasis.cols[1] = v3d_norm(v3d_cross(f_zbasis.cols[2], f_zbasis.cols[0]));
        }
    }
    const Mat3 f_ybasis = mat3_mul(f_zbasis, mat3_eng_y_to_mcsg_z());
    sdf_engine::EditMaterial f_mat = op_mat;
    if (mat_override >= 0 && static_cast<size_t>(mat_override) < doc.materials.size()) {
        const auto& mdef = doc.materials[static_cast<size_t>(mat_override)];
        f_mat.rough = mdef.rough;
        f_mat.metal = mdef.metal;
        f_mat.emit = mdef.emit;
        f_mat.ior = mdef.ior;
        f_mat.material_id = static_cast<uint16_t>(mat_override);
        f_mat.has_pbr = true;
    }

    const bool hollow = (sec_wall_mm > 1e-4f && f_rt > sec_wall_mm + 0.08f);
    const float bore_r = hollow ? std::max(0.05f, f_rt - sec_wall_mm) : 0.0f;
    const bool use_bore_nest = hollow && can_nest_bore && !(!is_pipe_joint && (kind == TubeFittingKind::ThimbleEye));

    if (use_bore_nest) {
        sdf::BrickInstruction b{};
        b.kind = sdf::BrickInstructionKind::Begin;
        out.instructions.push_back(b);
    }

    const sdf_engine::Operation body_op = use_bore_nest ? sdf_engine::Operation::Union : base_op;
    const sdf_engine::BlendMode body_blend = use_bore_nest ? sdf_engine::BlendMode::None : base_blend;
    const float body_k = use_bore_nest ? 0.0f : base_k;

    if (!is_pipe_joint) {
        if (kind == TubeFittingKind::HexNut) {
            float hp[8]{(f_rt + r_add) * 0.92f, fw, 0, 0, 0, 0, 0, 0};
            push_edit_direct(sdf_engine::PrimitiveType::HexPrism, body_op, body_blend, body_k,
                             make_engine_transform(f_pos, f_zbasis), hp, f_mat);
        } else if (kind == TubeFittingKind::FerruleSleeve) {
            float cp[8]{f_rt + r_add * 1.15f, fw * 1.35f, ch, 0, 0, 0, 0, 0};
            push_edit_direct(sdf_engine::PrimitiveType::RoundedCylinder, body_op, body_blend, body_k,
                             make_engine_transform(f_pos, f_ybasis), cp, f_mat);
            const float band_off = 0.28f * fw;
            float bp[8]{f_rt + r_add * 1.28f, std::max(0.18f, 0.24f * fw), ch * 0.5f, 0, 0, 0, 0, 0};
            push_edit_direct(sdf_engine::PrimitiveType::RoundedCylinder, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f,
                             make_engine_transform(v3d_add(f_pos, v3d_mul(f_dir, -band_off)), f_ybasis), bp, f_mat);
            push_edit_direct(sdf_engine::PrimitiveType::RoundedCylinder, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f,
                             make_engine_transform(v3d_add(f_pos, v3d_mul(f_dir, band_off)), f_ybasis), bp, f_mat);
        } else if (kind == TubeFittingKind::ThimbleEye) {
            const double sign = is_start_side ? -1.0 : 1.0;
            const float eye_tr = std::max(0.22f, f_rt * 0.36f);
            const float eye_br = f_rt + r_add * 0.9f;
            const float eye_hs = std::max(0.15f, fw * 0.28f);
            const Vec3d sleeve_p = v3d_sub(f_pos, v3d_mul(f_dir, sign * 0.45f * fw));
            const Vec3d eye_p = v3d_add(f_pos, v3d_mul(f_dir, sign * (0.45f * fw + eye_br)));
            float sp_p[8]{(f_rt + r_add) * 0.95f, fw * 0.85f, 0, 0, 0, 0, 0, 0};
            push_edit_direct(sdf_engine::PrimitiveType::HexPrism, body_op, body_blend, body_k,
                             make_engine_transform(sleeve_p, f_zbasis), sp_p, f_mat);
            Mat3 eye_R{};
            eye_R.cols[0] = f_zbasis.cols[0];
            eye_R.cols[1] = f_dir;
            eye_R.cols[2] = f_zbasis.cols[1];
            float lp[8]{eye_hs, eye_br, eye_tr, 0, 0, 0, 0, 0};
            push_edit_direct(sdf_engine::PrimitiveType::Link, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f,
                             make_engine_transform(eye_p, eye_R), lp, f_mat);
        } else if (kind == TubeFittingKind::Turnbuckle) {
            float hp[8]{(f_rt + r_add) * 1.12f, fw * 0.55f, 0, 0, 0, 0, 0, 0};
            push_edit_direct(sdf_engine::PrimitiveType::HexPrism, body_op, body_blend, body_k,
                             make_engine_transform(f_pos, f_zbasis), hp, f_mat);
            float cp[8]{f_rt + r_add * 0.82f, fw * 1.45f, ch, 0, 0, 0, 0, 0};
            push_edit_direct(sdf_engine::PrimitiveType::RoundedCylinder, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f,
                             make_engine_transform(f_pos, f_ybasis), cp, f_mat);
            const float end_off = 0.65f * fw;
            float np[8]{(f_rt + r_add) * 0.95f, std::max(0.25f, 0.30f * fw), 0, 0, 0, 0, 0, 0};
            push_edit_direct(sdf_engine::PrimitiveType::HexPrism, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f,
                             make_engine_transform(v3d_add(f_pos, v3d_mul(f_dir, -end_off)), f_zbasis), np, f_mat);
            push_edit_direct(sdf_engine::PrimitiveType::HexPrism, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f,
                             make_engine_transform(v3d_add(f_pos, v3d_mul(f_dir, end_off)), f_zbasis), np, f_mat);
        } else {
            const float rad_mul = (kind == TubeFittingKind::Flange) ? 1.55f : 1.0f;
            float cp[8]{f_rt + r_add * rad_mul, fw, ch, 0, 0, 0, 0, 0};
            push_edit_direct(sdf_engine::PrimitiveType::RoundedCylinder, body_op, body_blend, body_k,
                             make_engine_transform(f_pos, f_ybasis), cp, f_mat);
        }
    } else {
        if (pipe_joint == PipeJointKind::UnionHexNut) {
            float hp[8]{(f_rt + r_add) * 1.05f, fw * 1.15f, 0, 0, 0, 0, 0, 0};
            push_edit_direct(sdf_engine::PrimitiveType::HexPrism, body_op, body_blend, body_k,
                             make_engine_transform(f_pos, f_zbasis), hp, f_mat);
            float cp[8]{f_rt + r_add * 0.72f, fw * 1.7f, ch, 0, 0, 0, 0, 0};
            push_edit_direct(sdf_engine::PrimitiveType::RoundedCylinder, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f,
                             make_engine_transform(f_pos, f_ybasis), cp, f_mat);
        } else if (pipe_joint == PipeJointKind::FlangeBolted) {
            const float r_fl = f_rt + r_add * 1.75f;
            float cp[8]{r_fl, fw * 0.85f, ch, 0, 0, 0, 0, 0};
            push_edit_direct(sdf_engine::PrimitiveType::RoundedCylinder, body_op, body_blend, body_k,
                             make_engine_transform(f_pos, f_ybasis), cp, f_mat);
            const float r_bc = f_rt + r_add * 1.25f;
            const float r_bolt = std::clamp(0.24f * r_add * 1.4f, 0.14f, 0.45f * r_add);
            for (int bi = 0; bi < 6; ++bi) {
                const double a = double(bi) * (3.14159265358979323846 / 3.0);
                const Vec3d bp_w = v3d_add(f_pos, v3d_add(v3d_mul(f_zbasis.cols[0], r_bc * std::cos(a)),
                                                          v3d_mul(f_zbasis.cols[1], r_bc * std::sin(a))));
                float bp[8]{r_bolt, fw * 1.35f, 0, 0, 0, 0, 0, 0};
                push_edit_direct(sdf_engine::PrimitiveType::HexPrism, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f,
                                 make_engine_transform(bp_w, f_zbasis), bp, f_mat);
            }
        } else if (pipe_joint == PipeJointKind::TeeStub) {
            float cp[8]{f_rt + r_add, fw * 1.65f, ch, 0, 0, 0, 0, 0};
            push_edit_direct(sdf_engine::PrimitiveType::RoundedCylinder, body_op, body_blend, body_k,
                             make_engine_transform(f_pos, f_ybasis), cp, f_mat);
            const Vec3d stub_dir = f_zbasis.cols[0];
            const Mat3 stub_z = advance_bishop_frame(stub_dir, nullptr);
            const Mat3 stub_y = mat3_mul(stub_z, mat3_eng_y_to_mcsg_z());
            const float stub_len = std::max(fw * 1.4f, (f_rt + r_add) * 2.1f);
            const Vec3d stub_pos = v3d_add(f_pos, v3d_mul(stub_dir, 0.5 * stub_len));
            float sp[8]{f_rt + r_add * 0.55f, stub_len, ch, 0, 0, 0, 0, 0};
            push_edit_direct(sdf_engine::PrimitiveType::RoundedCylinder, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f,
                             make_engine_transform(stub_pos, stub_y), sp, f_mat);
            float bell_p[8]{f_rt + r_add, std::max(0.3f, 0.45f * fw), ch, 0, 0, 0, 0, 0};
            push_edit_direct(sdf_engine::PrimitiveType::RoundedCylinder, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f,
                             make_engine_transform(v3d_add(f_pos, v3d_mul(stub_dir, stub_len - 0.2f * fw)), stub_y), bell_p, f_mat);
            if (use_bore_nest) {
                float sbore[8]{bore_r, stub_len * 1.18f, 0, 0, 0, 0, 0, 0};
                push_edit_direct(sdf_engine::PrimitiveType::Cylinder, sdf_engine::Operation::Difference, sdf_engine::BlendMode::None, 0.0f,
                                 make_engine_transform(stub_pos, stub_y), sbore, f_mat);
            }
        } else if (pipe_joint == PipeJointKind::CouplingCollar) {
            float cp[8]{f_rt + r_add, fw * 1.45f, ch, 0, 0, 0, 0, 0};
            push_edit_direct(sdf_engine::PrimitiveType::RoundedCylinder, body_op, body_blend, body_k,
                             make_engine_transform(f_pos, f_ybasis), cp, f_mat);
            float rp[8]{f_rt + r_add * 1.32f, std::max(0.22f, 0.30f * fw), ch * 0.6f, 0, 0, 0, 0, 0};
            const float off = 0.48f * fw;
            push_edit_direct(sdf_engine::PrimitiveType::RoundedCylinder, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f,
                             make_engine_transform(v3d_add(f_pos, v3d_mul(f_dir, -off)), f_ybasis), rp, f_mat);
            push_edit_direct(sdf_engine::PrimitiveType::RoundedCylinder, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f,
                             make_engine_transform(v3d_add(f_pos, v3d_mul(f_dir, off)), f_ybasis), rp, f_mat);
        } else {
            // SocketBell or ElbowFitting collar
            const float r_bell = f_rt + r_add * ((pipe_joint == PipeJointKind::ElbowFitting) ? 1.18f : 1.05f);
            float cp[8]{r_bell, fw * 1.25f, ch, 0, 0, 0, 0, 0};
            push_edit_direct(sdf_engine::PrimitiveType::RoundedCylinder, body_op, body_blend, body_k,
                             make_engine_transform(f_pos, f_ybasis), cp, f_mat);
        }
    }

    if (use_bore_nest) {
        const float bore_len = std::max(fw * 2.2f, 2.0f * (f_rt + r_add));
        float bp[8]{bore_r, bore_len, 0, 0, 0, 0, 0, 0};
        push_edit_direct(sdf_engine::PrimitiveType::Cylinder, sdf_engine::Operation::Difference, sdf_engine::BlendMode::None, 0.0f,
                         make_engine_transform(f_pos, f_ybasis), bp, f_mat);
        sdf::BrickInstruction e{};
        e.kind = sdf::BrickInstructionKind::End;
        e.op = base_op;
        e.blend = base_blend;
        e.k = base_k;
        out.instructions.push_back(e);
        ++out.stats.emitted_groups;
    }
}

template <typename MapFn, typename BeginFn, typename FinishFn, typename PushFn>
bool compile_tube_curve_op(const SceneDocument& doc,
                           const CsgOpNode& eff_node,
                           sdf_engine::Operation engine_op,
                           sdf_engine::BlendMode blend_mode,
                           float blend_k,
                           const Vec3d& S_obj,
                           float mean_obj_s,
                           const sdf_engine::EditMaterial& op_mat,
                           MapFn&& map_local_point,
                           BeginFn&& begin_multi,
                           FinishFn&& finish_multi,
                           PushFn&& push_edit_direct,
                           bool wrap_multi,
                           uint32_t cur_depth,
                           CompiledStudioScene& out,
                           std::unordered_map<uint64_t, std::vector<uint32_t>>& contour_dedup) {
    constexpr double kPi = 3.14159265358979323846;
    const size_t n_pts = std::min<size_t>(eff_node.curve_points.size(), kMaxCurvePoints);
    if (n_pts < 2u) return false;
    const bool closed = eff_node.closed && (n_pts >= 3u);
    const float plane_z = eff_node.curve_points[0].pos[2];

    auto get_local = [&](size_t idx) -> Vec3d {
        const auto& p = eff_node.curve_points[idx].pos;
        return {double(p[0]), double(p[1]), double(eff_node.curve_is_3d ? p[2] : plane_z)};
    };
    auto eval_node_base_r = [&](double u, float raw_var) -> float {
        return eval_tube_radius_at_u(eff_node, u, raw_var) * mean_obj_s;
    };

    Vec3d bmn{1e9, 1e9, 1e9}, bmx{-1e9, -1e9, -1e9};
    float max_node_r = 0.2f;
    for (size_t i = 0; i < n_pts; ++i) {
        const Vec3d lp = get_local(i);
        const float br = std::max(0.05f, eff_node.curve_points[i].radius_mm);
        max_node_r = std::max(max_node_r, br);
        for (int a = 0; a < 3; ++a) {
            bmn[a] = std::min(bmn[a], lp[a] - double(br));
            bmx[a] = std::max(bmx[a], lp[a] + double(br));
        }
    }

    // 1) Build G1 spans in world coordinates
    std::vector<BuiltCurveSpan> spans;
    std::vector<Vec3d> world_pts(n_pts);
    for (size_t i = 0; i < n_pts; ++i) world_pts[i] = map_local_point(get_local(i));
    std::vector<PipeJointAnchor> auto_joints;

    if (eff_node.curve_mode == CurveInterpMode::PipePath && eff_node.pipe_fillet_mm > 0.05f && n_pts >= 3u) {
        struct CornerArc {
            bool has = false;
            Vec3d A{}, Q{}, B{};
        };
        std::vector<CornerArc> corners(n_pts);
        const double fillet_w = double(eff_node.pipe_fillet_mm) * double(mean_obj_s);
        for (size_t i = 0; i < n_pts; ++i) {
            if ((!closed && (i == 0 || i + 1u == n_pts)) || !eff_node.curve_points[i].smooth_corner) continue;
            const size_t ip = (i + n_pts - 1u) % n_pts;
            const size_t in = (i + 1u) % n_pts;
            const Vec3d e_in = v3d_sub(world_pts[ip], world_pts[i]);
            const Vec3d e_out = v3d_sub(world_pts[in], world_pts[i]);
            const double d_in = v3d_len(e_in), d_out = v3d_len(e_out);
            if (d_in < 1e-4 || d_out < 1e-4) continue;
            const Vec3d u_in = v3d_mul(e_in, 1.0 / d_in);
            const Vec3d u_out = v3d_mul(e_out, 1.0 / d_out);
            const double cos_ang = std::clamp(v3d_dot(u_in, u_out), -0.9999, 0.9999);
            const double theta_h = 0.5 * (kPi - std::acos(cos_ang));
            if (theta_h <= 0.008 || theta_h >= 0.49 * kPi) continue;
            const double trim = std::min({fillet_w * std::tan(theta_h), 0.48 * d_in, 0.48 * d_out});
            if (trim < 1e-4) continue;
            corners[i].has = true;
            corners[i].Q = world_pts[i];
            corners[i].A = v3d_add(world_pts[i], v3d_mul(u_in, trim));
            corners[i].B = v3d_add(world_pts[i], v3d_mul(u_out, trim));
            if (eff_node.pipe_auto_joints && eff_node.pipe_joint_kind != PipeJointKind::None) {
                const float nr = eval_node_base_r(double(i) / double(n_pts - 1u), eff_node.curve_points[i].radius_mm);
                const Vec3d bis = v3d_norm(v3d_add(u_in, u_out), u_out);
                const Vec3d tan_mid = v3d_norm(v3d_sub(u_out, u_in), u_out);
                if (eff_node.pipe_joint_kind == PipeJointKind::ElbowFitting || eff_node.pipe_joint_kind == PipeJointKind::TeeStub) {
                    const Vec3d arc_mid = v3d_mul(v3d_add(v3d_mul(corners[i].A, 0.25), v3d_add(v3d_mul(corners[i].Q, 0.5), v3d_mul(corners[i].B, 0.25))), 1.0);
                    auto_joints.push_back({arc_mid, tan_mid, bis, nr, true, false});
                    auto_joints.push_back({corners[i].A, v3d_mul(u_in, -1.0), bis, nr, true, true});
                    auto_joints.push_back({corners[i].B, u_out, bis, nr, true, false});
                } else {
                    auto_joints.push_back({corners[i].A, v3d_mul(u_in, -1.0), bis, nr, true, true});
                    auto_joints.push_back({corners[i].B, u_out, bis, nr, true, false});
                }
            }
        }
        if (eff_node.pipe_auto_joints && eff_node.pipe_joint_kind != PipeJointKind::None && !closed) {
            const float r0 = eval_node_base_r(0.0, eff_node.curve_points[0].radius_mm);
            const float r1 = eval_node_base_r(1.0, eff_node.curve_points.back().radius_mm);
            const Vec3d d0 = v3d_norm(v3d_sub(world_pts[1], world_pts[0]));
            const Vec3d d1 = v3d_norm(v3d_sub(world_pts.back(), world_pts[n_pts - 2u]));
            auto_joints.push_back({v3d_add(world_pts[0], v3d_mul(d0, std::max(0.35f, r0 * 0.65f))), d0, {}, r0, false, true});
            auto_joints.push_back({v3d_sub(world_pts.back(), v3d_mul(d1, std::max(0.35f, r1 * 0.65f))), d1, {}, r1, false, false});
        }
        const size_t num_segs = closed ? n_pts : (n_pts - 1u);
        if (closed && corners[0].has) {
            const double u0 = 0.0;
            push_sub_arc_or_line(spans, corners[0].A, corners[0].Q, corners[0].B, u0, u0);
        }
        for (size_t i = 0; i < num_segs; ++i) {
            const size_t j = (i + 1u) % n_pts;
            const Vec3d p0 = corners[i].has ? corners[i].B : world_pts[i];
            const Vec3d p1 = corners[j].has ? corners[j].A : world_pts[j];
            const double ua = double(i) / double(num_segs);
            const double ub = double(i + 1u) / double(num_segs);
            push_line_curve_span(spans, p0, p1, ua, ub);
            if (corners[j].has && !(closed && j == 0u)) {
                push_sub_arc_or_line(spans, corners[j].A, corners[j].Q, corners[j].B, ub, ub);
            }
        }
    } else if (eff_node.curve_mode == CurveInterpMode::Polyline || eff_node.curve_mode == CurveInterpMode::PipePath) {
        const size_t num_segs = closed ? n_pts : (n_pts - 1u);
        for (size_t i = 0; i < num_segs; ++i) {
            const size_t j = (i + 1u) % n_pts;
            push_line_curve_span(spans, world_pts[i], world_pts[j],
                                 double(i) / double(num_segs), double(i + 1u) / double(num_segs));
        }
    } else {
        const size_t num_segs = closed ? n_pts : (n_pts - 1u);
        const uint32_t sub_k = (n_pts <= 6u) ? 4u : ((n_pts <= 16u) ? 3u : ((n_pts <= 32u) ? 2u : 1u));
        auto map_tan = [&](const Vec3d& lp, const Vec3d& d_loc, const Vec3d& fb) -> Vec3d {
            const double dl = v3d_len(d_loc);
            if (dl < 1e-6) return v3d_norm(fb);
            const Vec3d w0 = map_local_point(lp);
            const Vec3d w1 = map_local_point(v3d_add(lp, v3d_mul(d_loc, 1e-3 / dl)));
            const Vec3d dw = v3d_sub(w1, w0);
            return (v3d_len(dw) > 1e-9) ? v3d_norm(dw) : v3d_norm(fb);
        };
        for (size_t seg = 0; seg < num_segs; ++seg) {
            const size_t i0 = seg;
            const size_t i1 = (seg + 1u) % n_pts;
            const size_t im = closed ? ((i0 + n_pts - 1u) % n_pts) : (i0 > 0 ? i0 - 1u : i0);
            const size_t ip = closed ? ((i1 + 1u) % n_pts) : (i1 + 1u < n_pts ? i1 + 1u : i1);
            const Vec3d P0 = get_local(i0), P3 = get_local(i1), Pm = get_local(im), Pp = get_local(ip);
            Vec3d P1 = P0, P2 = P3;
            const auto& c0 = eff_node.curve_points[i0];
            const auto& c1 = eff_node.curve_points[i1];
            if (eff_node.curve_mode == CurveInterpMode::BezierCubic && (c0.has_handles || c1.has_handles)) {
                if (c0.has_handles) {
                    P1 = {P0[0] + c0.handle_out[0], P0[1] + c0.handle_out[1], eff_node.curve_is_3d ? (P0[2] + c0.handle_out[2]) : P0[2]};
                } else if (c0.smooth_corner) {
                    P1 = v3d_add(P0, v3d_mul(v3d_sub(P3, Pm), 1.0 / 6.0));
                }
                if (c1.has_handles) {
                    P2 = {P3[0] + c1.handle_in[0], P3[1] + c1.handle_in[1], eff_node.curve_is_3d ? (P3[2] + c1.handle_in[2]) : P3[2]};
                } else if (c1.smooth_corner) {
                    P2 = v3d_sub(P3, v3d_mul(v3d_sub(Pp, P0), 1.0 / 6.0));
                }
            } else {
                P1 = c0.smooth_corner ? v3d_add(P0, v3d_mul(v3d_sub(P3, Pm), 1.0 / 6.0)) : P0;
                P2 = c1.smooth_corner ? v3d_sub(P3, v3d_mul(v3d_sub(Pp, P0), 1.0 / 6.0)) : P3;
            }
            const Vec3d chord_w = v3d_sub(world_pts[i1], world_pts[i0]);
            auto eval_cub = [&](double t, Vec3d& out_wpos, Vec3d& out_wtan) {
                const double s = 1.0 - t;
                const double b0 = s * s * s, b1 = 3.0 * s * s * t, b2 = 3.0 * s * t * t, b3 = t * t * t;
                const Vec3d lp{
                    b0 * P0[0] + b1 * P1[0] + b2 * P2[0] + b3 * P3[0],
                    b0 * P0[1] + b1 * P1[1] + b2 * P2[1] + b3 * P3[1],
                    b0 * P0[2] + b1 * P1[2] + b2 * P2[2] + b3 * P3[2]
                };
                out_wpos = map_local_point(lp);
                Vec3d d_loc{
                    3.0 * s * s * (P1[0] - P0[0]) + 6.0 * s * t * (P2[0] - P1[0]) + 3.0 * t * t * (P3[0] - P2[0]),
                    3.0 * s * s * (P1[1] - P0[1]) + 6.0 * s * t * (P2[1] - P1[1]) + 3.0 * t * t * (P3[1] - P2[1]),
                    3.0 * s * s * (P1[2] - P0[2]) + 6.0 * s * t * (P2[2] - P1[2]) + 3.0 * t * t * (P3[2] - P2[2])
                };
                if (v3d_len(d_loc) < 1e-6) {
                    const double tc = (t < 0.5) ? 1e-3 : (1.0 - 1e-3);
                    const double sc = 1.0 - tc;
                    d_loc = {
                        3.0 * sc * sc * (P1[0] - P0[0]) + 6.0 * sc * tc * (P2[0] - P1[0]) + 3.0 * tc * tc * (P3[0] - P2[0]),
                        3.0 * sc * sc * (P1[1] - P0[1]) + 6.0 * sc * tc * (P2[1] - P1[1]) + 3.0 * tc * tc * (P3[1] - P2[1]),
                        3.0 * sc * sc * (P1[2] - P0[2]) + 6.0 * sc * tc * (P2[2] - P1[2]) + 3.0 * tc * tc * (P3[2] - P2[2])
                    };
                }
                out_wtan = map_tan(lp, d_loc, chord_w);
            };
            Vec3d p_prev{}, t_prev{};
            eval_cub(0.0, p_prev, t_prev);
            for (uint32_t k = 1u; k <= sub_k; ++k) {
                const double tk = double(k) / double(sub_k);
                Vec3d p_cur{}, t_cur{};
                eval_cub(tk, p_cur, t_cur);
                const double ua = (double(seg) + double(k - 1u) / double(sub_k)) / double(num_segs);
                const double ub = (double(seg) + tk) / double(num_segs);
                append_g1_biarc_or_line(spans, p_prev, t_prev, ua, p_cur, t_cur, ub);
                p_prev = p_cur;
                t_prev = t_cur;
            }
        }
    }
    if (spans.empty()) return false;

    // 2) Assign cumulative arc length, true radii at arc-u, and continuous Bishop frame
    double total_len = 0.0;
    for (auto& sp : spans) {
        sp.s_start = total_len;
        total_len += sp.len;
    }
    if (total_len < 1e-5) return false;

    auto interp_raw_node_r = [&](double u) -> float {
        const double num = double(closed ? n_pts : (n_pts - 1u));
        const double fu = std::clamp(u, 0.0, 1.0) * num;
        const size_t i0 = std::min<size_t>(static_cast<size_t>(std::floor(fu)), n_pts - 1u);
        const size_t i1 = closed ? ((i0 + 1u) % n_pts) : std::min<size_t>(i0 + 1u, n_pts - 1u);
        const float f = static_cast<float>(fu - double(i0));
        return std::max(0.05f, eff_node.curve_points[i0].radius_mm * (1.0f - f) + eff_node.curve_points[i1].radius_mm * f);
    };

    float max_world_r = 0.05f;
    for (auto& sp : spans) {
        const double ua = sp.s_start / total_len;
        const double ub = (sp.s_start + sp.len) / total_len;
        sp.r0 = std::max(0.05f, eval_node_base_r(ua, interp_raw_node_r(ua)));
        sp.r1 = std::max(0.05f, eval_node_base_r(ub, interp_raw_node_r(ub)));
        max_world_r = std::max({max_world_r, sp.r0, sp.r1});
    }

    const Vec3d T0_start = spans.front().start_tangent();
    const Mat3 start_frame = advance_bishop_frame(T0_start, nullptr);
    Vec3d N_cur = start_frame.cols[0];
    const Vec3d N_start_ref = N_cur;
    for (auto& sp : spans) {
        if (!sp.is_arc) {
            const Vec3d T = sp.start_tangent();
            N_cur = v3d_norm(v3d_sub(N_cur, v3d_mul(T, v3d_dot(N_cur, T))), N_cur);
            sp.N0 = N_cur;
            sp.phi0 = 0.0;
            sp.dphi = 0.0;
        } else {
            const double st = std::sin(sp.theta_h), ct = std::cos(sp.theta_h);
            const Vec3d R_s = v3d_sub(v3d_mul(sp.U, ct), v3d_mul(sp.W, st));
            const Vec3d B_rh = v3d_norm(v3d_cross(sp.W, sp.U));
            sp.phi0 = std::atan2(v3d_dot(N_cur, B_rh), v3d_dot(N_cur, R_s));
            sp.dphi = 0.0;
            sp.N0 = N_cur;
            const Vec3d R_e = v3d_add(v3d_mul(sp.U, ct), v3d_mul(sp.W, st));
            N_cur = v3d_norm(v3d_add(v3d_mul(R_e, std::cos(sp.phi0)), v3d_mul(B_rh, std::sin(sp.phi0))), N_cur);
        }
    }
    if (closed && spans.size() >= 2u) {
        const Vec3d N_end_proj = v3d_norm(v3d_sub(N_cur, v3d_mul(T0_start, v3d_dot(N_cur, T0_start))), N_start_ref);
        const Vec3d B0_start = v3d_cross(T0_start, N_start_ref);
        const double holonomy = std::atan2(v3d_dot(N_end_proj, B0_start), v3d_dot(N_end_proj, N_start_ref));
        double acc_phi = 0.0;
        for (auto& sp : spans) {
            const double step_dphi = -holonomy * (sp.len / total_len);
            sp.phi0 += acc_phi;
            sp.dphi = step_dphi;
            acc_phi += step_dphi;
        }
    }

    // 3) Build TubeStyleBlock in gContours
    uint32_t sec_kind_u = static_cast<uint32_t>(std::clamp<int>(static_cast<int>(eff_node.tube_section), 0, 4));
    const uint32_t struct_mode_u = static_cast<uint32_t>(std::clamp<int>(static_cast<int>(eff_node.tube_struct_mode), 0, 3));
    ContourBuildResult custom_xsec{};
    if (struct_mode_u != 3u && sec_kind_u == 4u) {
        custom_xsec = build_custom_loops_contour(eff_node.tube_section_verts, eff_node.tube_section_holes, 1.0, 1.0, false);
        if (!custom_xsec.valid || custom_xsec.segments.empty() || custom_xsec.segments.size() > 256u) {
            sec_kind_u = 0u;
            custom_xsec = {};
        }
    }
    const float rib_P = std::max(0.0f, eff_node.tube_corrugation.period_mm * mean_obj_s);
    const float rib_A = std::max(0.0f, eff_node.tube_corrugation.amp_mm * mean_obj_s);
    const float rib_duty = std::clamp(eff_node.tube_corrugation.crest_duty, 0.12f, 0.88f);
    const bool has_rib = (struct_mode_u == 0u) && (eff_node.tube_corrugation.enabled && rib_P > 1e-4f && rib_A > 1e-4f);
    uint32_t rib_style_u = has_rib ? (1u + static_cast<uint32_t>(std::clamp<int>(static_cast<int>(eff_node.tube_corrugation.style), 0, 3))) : 0u;
    std::vector<sdf_engine::ContourSegGPU> prof_segs;
    if (rib_style_u == 4u) {
        prof_segs = build_periodic_segment_profile(eff_node.tube_segment_profile);
        if (prof_segs.empty() || prof_segs.size() > 256u) {
            rib_style_u = 1u;
            prof_segs.clear();
        }
    }
    const uint32_t sec_sides = std::clamp<uint32_t>(eff_node.tube_section_sides, 3u, 64u);
    const float sec_aspect = std::clamp(eff_node.tube_section_aspect, 0.1f, 10.0f);
    const float sec_round = std::clamp(eff_node.tube_section_round, 0.0f, 1.0f);
    const float sec_wall_mm = std::max(0.0f, eff_node.tube_section_wall_mm * mean_obj_s);
    const uint32_t bundle_n = std::clamp<uint32_t>(eff_node.tube_bundle_count, 2u, 24u);
    const uint32_t bundle_lay = std::min<uint32_t>(eff_node.tube_bundle_layout, 2u);
    const bool has_st3 = (struct_mode_u == 2u && bundle_lay == 2u) || (struct_mode_u == 3u);
    const uint32_t flags23 =
        (sec_kind_u & 7u) | ((sec_sides - 3u) << 3u) | ((rib_style_u & 7u) << 9u) |
        ((struct_mode_u & 3u) << 12u) | ((bundle_n & 63u) << 14u) |
        ((bundle_lay & 3u) << 20u) | ((eff_node.tube_coil_flat_ends ? 1u : 0u) << 22u) |
        ((has_st3 ? 1u : 0u) << 23u);

    std::vector<sdf_engine::ContourSegGPU> style_segs;
    float xsec_norm_pad = 1.05f;
    float loft_max_ext = 1.0f;
    if (struct_mode_u == 3u) {
        CsgOpNode loft_tmp = eff_node;
        ensure_default_loft_stations(loft_tmp);
        normalize_loft_stations(loft_tmp, nullptr);
        const uint32_t loft_cnt = static_cast<uint32_t>(std::min<size_t>(loft_tmp.tube_loft_stations.size(), kMaxLoftStations));
        std::vector<ContourBuildResult> station_contours(loft_cnt);
        std::vector<float> st_max_ext(loft_cnt, 1.0f);
        uint32_t total_seg_f4 = 0u;
        for (uint32_t k = 0u; k < loft_cnt; ++k) {
            const auto& st = loft_tmp.tube_loft_stations[k];
            station_contours[k] = build_loft_station_contour(st.verts, st.round_v);
            float local_ext = 0.25f;
            for (const auto& s : station_contours[k].segments) {
                local_ext = std::max(local_ext, std::hypot(s.ax, s.ay));
                local_ext = std::max(local_ext, std::hypot(s.bx, s.by));
            }
            const float eff_ext = local_ext * std::max(st.scale_x, st.scale_y);
            st_max_ext[k] = eff_ext;
            loft_max_ext = std::max(loft_max_ext, eff_ext);
            total_seg_f4 += static_cast<uint32_t>(station_contours[k].segments.size());
        }

        auto eval_station_host_ring = [&](uint32_t ki, float qx, float qy, float r_ref) -> float {
            const auto& st = loft_tmp.tube_loft_stations[ki];
            const float cs = std::cos(st.roll_rad), sn = std::sin(st.roll_rad);
            const float qxr = qx * cs + qy * sn;
            const float qyr = -qx * sn + qy * cs;
            const float rx = std::max(r_ref * st.scale_x, 1e-4f);
            const float ry = std::max(r_ref * st.scale_y, 1e-4f);
            const float rmin = std::min(rx, ry);
            const float nx = qxr / rx, ny = qyr / ry;
            float d2 = 1.0e20f;
            uint32_t parity = 0u;
            for (const auto& sg : station_contours[ki].segments) {
                const float ex = sg.bx - sg.ax, ey = sg.by - sg.ay;
                const float wx = nx - sg.ax, wy = ny - sg.ay;
                const float ee = ex * ex + ey * ey;
                const float h = (ee > 1e-10f) ? std::clamp((wx * ex + wy * ey) / ee, 0.0f, 1.0f) : 0.0f;
                const float ddx = wx - ex * h, ddy = wy - ey * h;
                d2 = std::min(d2, ddx * ddx + ddy * ddy);
                if ((sg.ay > ny) != (sg.by > ny)) {
                    const float cx = sg.ax + (ny - sg.ay) * (sg.bx - sg.ax) / (sg.by - sg.ay);
                    if (nx < cx) parity ^= 1u;
                }
            }
            return rmin * ((parity != 0u) ? -1.0f : 1.0f) * std::sqrt(std::max(d2, 0.0f));
        };

        double max_axial_slope = 0.0;
        const size_t n_pairs = (closed && loft_cnt >= 2u) ? loft_cnt : (loft_cnt > 1u ? loft_cnt - 1u : 0u);
        for (size_t pi = 0u; pi < n_pairs; ++pi) {
            const uint32_t k0 = static_cast<uint32_t>(pi);
            const uint32_t k1 = static_cast<uint32_t>((pi + 1u) % loft_cnt);
            const auto& sa = loft_tmp.tube_loft_stations[k0];
            const auto& sb = loft_tmp.tube_loft_stations[k1];
            double du = double(sb.u) - double(sa.u);
            if (k1 == 0u) du = std::max(1.0 - (double(sa.u) - double(sb.u)), 1e-4);
            const double ds_pair = std::max(du * total_len, 0.25);
            const float r_ref = std::max(0.25f, max_world_r);
            const float ring_r = r_ref * std::max(st_max_ext[k0], st_max_ext[k1]);
            float max_diff = std::abs(st_max_ext[k1] - st_max_ext[k0]) * r_ref;
            for (int ti = 0; ti < 16; ++ti) {
                const float th = (6.28318530718f * float(ti)) / 16.0f;
                const float qx = ring_r * std::cos(th), qy = ring_r * std::sin(th);
                const float d0 = eval_station_host_ring(k0, qx, qy, r_ref);
                const float d1 = eval_station_host_ring(k1, qx, qy, r_ref);
                max_diff = std::max(max_diff, std::abs(d1 - d0));
            }
            const double dr_spine = (total_len > 1e-4) ? std::abs(double(max_world_r) * 0.25) : 0.0;
            max_axial_slope = std::max(max_axial_slope, (1.25 * double(max_diff) + dr_spine) / ds_pair);
        }
        const float loft_lip = static_cast<float>(std::clamp(std::sqrt(1.0 + max_axial_slope * max_axial_slope), 1.0, 8.0));

        style_segs.reserve(4u + loft_cnt * 2u + total_seg_f4);
        style_segs.push_back({static_cast<float>(flags23), sec_aspect, sec_round, sec_wall_mm});
        style_segs.push_back({0.0f, 0.0f, 0.0f, static_cast<float>(total_len)});
        style_segs.push_back({static_cast<float>(loft_cnt), loft_lip, 0.0f, static_cast<float>(total_seg_f4)});
        style_segs.push_back({0.0f, 0.0f, 0.0f, 0.0f});

        uint32_t cur_seg_rel = 4u + loft_cnt * 2u;
        for (uint32_t k = 0u; k < loft_cnt; ++k) {
            const auto& st = loft_tmp.tube_loft_stations[k];
            const uint32_t seg_cnt = static_cast<uint32_t>(station_contours[k].segments.size());
            style_segs.push_back({st.u, st.scale_x, st.scale_y, st.roll_rad});
            style_segs.push_back({static_cast<float>(cur_seg_rel), static_cast<float>(seg_cnt), st.round_v, st_max_ext[k]});
            cur_seg_rel += seg_cnt;
        }
        for (uint32_t k = 0u; k < loft_cnt; ++k) {
            const auto& segs = station_contours[k].segments;
            style_segs.insert(style_segs.end(), segs.begin(), segs.end());
        }
    } else {
        const float p_coil_or_twist = (struct_mode_u == 1u)
            ? (std::max(0.2f, eff_node.tube_coil_pitch_mm) * mean_obj_s)
            : (eff_node.tube_bundle_twist_mm * mean_obj_s);
        const float p_wire_or_gap = (struct_mode_u == 1u)
            ? (std::max(0.05f, eff_node.tube_coil_wire_r_mm) * mean_obj_s)
            : (std::max(0.0f, eff_node.tube_bundle_gap_mm) * mean_obj_s);
        const uint32_t xsec_cnt = static_cast<uint32_t>(custom_xsec.segments.size());
        const uint32_t prof_cnt = static_cast<uint32_t>(prof_segs.size());

        style_segs.reserve((has_st3 ? 4u : 3u) + xsec_cnt + prof_cnt);
        style_segs.push_back({static_cast<float>(flags23), sec_aspect, sec_round, sec_wall_mm});
        style_segs.push_back({rib_P, rib_A, rib_duty, static_cast<float>(total_len)});
        style_segs.push_back({p_coil_or_twist, p_wire_or_gap, eff_node.tube_corrugation.phase_rad,
                              static_cast<float>(xsec_cnt + 4096u * prof_cnt)});
        if (has_st3) {
            style_segs.push_back({eff_node.tube_bundle_sub_twist_mm * mean_obj_s,
                                  std::max(0.0f, eff_node.tube_bundle_sub_gap_mm) * mean_obj_s, 0.0f, 0.0f});
        }
        style_segs.insert(style_segs.end(), custom_xsec.segments.begin(), custom_xsec.segments.end());
        style_segs.insert(style_segs.end(), prof_segs.begin(), prof_segs.end());
    }
    const uint32_t style_start = append_contour_slice_dedup(out, style_segs, contour_dedup);
    const uint32_t style_f4_cnt = static_cast<uint32_t>(style_segs.size());

    // 4) Emit overlapping chunks (<= 16 spans each)
    if (struct_mode_u == 3u) {
        xsec_norm_pad = std::max(1.05f, loft_max_ext * 1.12f);
    } else if (sec_kind_u == 4u && custom_xsec.valid) {
        xsec_norm_pad = std::max(1.0f, 0.55f * std::hypot(custom_xsec.bbox_w, custom_xsec.bbox_h));
    } else if (sec_kind_u == 3u) {
        xsec_norm_pad = 1.15f;
    }
    const float p_coil_wire_pad = (struct_mode_u == 1u)
        ? (std::max(0.05f, eff_node.tube_coil_wire_r_mm) * mean_obj_s)
        : (std::max(0.0f, eff_node.tube_bundle_gap_mm) * mean_obj_s);
    const float radial_extra =
        (struct_mode_u == 1u) ? (p_coil_wire_pad * xsec_norm_pad * std::max(1.0f, sec_aspect) + 0.5f)
      : (struct_mode_u == 2u) ? (0.35f * max_world_r + p_coil_wire_pad + 0.5f)
      : (struct_mode_u == 3u) ? ((sec_wall_mm > 1e-4f ? 0.5f * sec_wall_mm : 0.0f) + 0.5f)
                              : (has_rib ? (rib_A + 0.3f) : 0.2f);
    const double radial_scale = (struct_mode_u == 3u)
        ? double(xsec_norm_pad)
        : double(std::max(1.0f, sec_aspect) * xsec_norm_pad);

    constexpr size_t kChunkMax = 16u;
    constexpr size_t kChunkStep = 14u;
    const size_t total_spans = spans.size();
    const bool multi_edit_wrap = wrap_multi && (eff_node.has_half || !eff_node.tube_fittings.empty() || !auto_joints.empty() || total_spans > kChunkMax);
    if (multi_edit_wrap || !wrap_multi) {
        begin_multi();
    }

    const uint32_t user_cap_s_flat = (eff_node.tube_cap_start != 0u) ? 1u : 0u;
    const uint32_t user_cap_e_flat = (eff_node.tube_cap_end != 0u) ? 1u : 0u;
    for (size_t c_start = 0; c_start < total_spans;) {
        const size_t c_end = std::min(c_start + kChunkMax, total_spans);
        const size_t n_sp = c_end - c_start;

        // Chunk OBB centered at chord midpoint with Z aligned to chunk chord
        const Vec3d w_first = spans[c_start].A;
        const Vec3d w_last = spans[c_end - 1u].B;
        Vec3d c_dir = v3d_sub(w_last, w_first);
        if (v3d_len(c_dir) < 1e-4) c_dir = spans[c_start].start_tangent();
        const Mat3 chunk_R = advance_bishop_frame(v3d_norm(c_dir), nullptr);

        Vec3d mn{1e30, 1e30, 1e30}, mx{-1e30, -1e30, -1e30};
        double chunk_max_r = 0.05;
        auto accum_wpt = [&](const Vec3d& wp, double r_expand) {
            const Vec3d lp = mat3_mul_transpose_vec(chunk_R, wp);
            for (int a = 0; a < 3; ++a) {
                mn[a] = std::min(mn[a], lp[a] - r_expand);
                mx[a] = std::max(mx[a], lp[a] + r_expand);
            }
        };
        for (size_t si = c_start; si < c_end; ++si) {
            const auto& sp = spans[si];
            const double r_hi = std::max(double(sp.r0), double(sp.r1)) * radial_scale + double(radial_extra);
            chunk_max_r = std::max(chunk_max_r, r_hi);
            const int n_smp = sp.is_arc ? 5 : 2;
            for (int k = 0; k < n_smp; ++k) {
                const double tau = double(k) / double(n_smp - 1);
                accum_wpt(sp.eval_pos(tau), r_hi);
            }
        }
        const Vec3d cen_local = v3d_mul(v3d_add(mn, mx), 0.5);
        const Vec3d chunk_center_w = mat3_mul_vec(chunk_R, cen_local);
        const float hx = std::max(0.25f, static_cast<float>(0.5 * (mx[0] - mn[0]) + 0.25));
        const float hy = std::max(0.25f, static_cast<float>(0.5 * (mx[1] - mn[1]) + 0.25));
        const float hz = std::max(0.25f, static_cast<float>(0.5 * (mx[2] - mn[2]) + 0.25));
        auto to_chunk = [&](const Vec3d& wp) -> Vec3d {
            return mat3_mul_transpose_vec(chunk_R, v3d_sub(wp, chunk_center_w));
        };
        auto vec_to_chunk = [&](const Vec3d& wv) -> Vec3d {
            return v3d_norm(mat3_mul_transpose_vec(chunk_R, wv), wv);
        };

        std::vector<sdf_engine::ContourSegGPU> chunk_segs;
        chunk_segs.reserve(n_sp * 4u);
        for (size_t si = c_start; si < c_end; ++si) {
            const auto& sp = spans[si];
            if (!sp.is_arc) {
                const Vec3d cA = to_chunk(sp.A);
                const Vec3d cB = to_chunk(sp.B);
                const Vec3d cN = vec_to_chunk(sp.N0);
                chunk_segs.push_back({float(cA[0]), float(cA[1]), float(cA[2]), sp.r0});
                chunk_segs.push_back({float(cB[0]), float(cB[1]), float(cB[2]), sp.r1});
                chunk_segs.push_back({float(cN[0]), float(cN[1]), float(cN[2]), float(sp.s_start)});
                chunk_segs.push_back({float(sp.len), 0.0f, float(sp.phi0), float(sp.dphi)});
            } else {
                const Vec3d cC = to_chunk(sp.C);
                const Vec3d cU = vec_to_chunk(sp.U);
                const Vec3d cW = vec_to_chunk(sp.W);
                chunk_segs.push_back({float(cC[0]), float(cC[1]), float(cC[2]), sp.r0});
                chunk_segs.push_back({float(cU[0]), float(cU[1]), float(cU[2]), sp.r1});
                chunk_segs.push_back({float(cW[0]), float(cW[1]), float(cW[2]), float(sp.s_start)});
                chunk_segs.push_back({float(sp.Rb), float(sp.theta_h), float(sp.phi0), float(sp.dphi)});
            }
        }
        const uint32_t chunk_start = append_contour_slice_dedup(out, chunk_segs, contour_dedup);
        const bool is_first_chunk = (c_start == 0u);
        const bool is_last_chunk = (c_end == total_spans);
        const uint32_t has_cap_s = (!closed || !is_first_chunk) ? 1u : 0u;
        const uint32_t has_cap_e = (!closed || !is_last_chunk) ? 1u : 0u;
        const uint32_t c_s_flat = is_first_chunk ? user_cap_s_flat : 1u;
        const uint32_t c_e_flat = is_last_chunk ? user_cap_e_flat : 1u;
        const uint32_t packed_u =
            static_cast<uint32_t>(n_sp) | (has_cap_s << 6u) | (has_cap_e << 7u) |
            (c_s_flat << 8u) | (c_e_flat << 9u) | ((closed ? 1u : 0u) << 10u);
        float tp[8]{
            static_cast<float>(chunk_start),
            static_cast<float>(chunk_segs.size()),
            hx, hy, hz,
            static_cast<float>(style_start),
            static_cast<float>(style_f4_cnt),
            static_cast<float>(packed_u)
        };
        push_edit_direct(sdf_engine::PrimitiveType::TubeCurve,
                         multi_edit_wrap ? sdf_engine::Operation::Union : engine_op,
                         multi_edit_wrap ? sdf_engine::BlendMode::None : blend_mode,
                         multi_edit_wrap ? 0.0f : blend_k,
                         make_engine_transform(chunk_center_w, chunk_R), tp, op_mat);

        if (is_last_chunk) break;
        c_start += kChunkStep;
    }

    const bool can_nest_bore = (cur_depth + (multi_edit_wrap ? 2u : 1u) <= 7u);
    const sdf_engine::Operation fit_op = multi_edit_wrap ? sdf_engine::Operation::Union : engine_op;
    const sdf_engine::BlendMode fit_blend = multi_edit_wrap ? sdf_engine::BlendMode::None : blend_mode;
    const float fit_k = multi_edit_wrap ? 0.0f : blend_k;

    // 5) Analytical hydraulic/rope fittings & hollow plumbing pipe joints along Bishop frame
    if (!eff_node.tube_fittings.empty()) {
        for (const auto& fit : eff_node.tube_fittings) {
            const double target_s = std::clamp(double(fit.u), 0.0, 1.0) * total_len;
            size_t si = 0u;
            while (si + 1u < spans.size() && spans[si].s_start + spans[si].len < target_s) ++si;
            const auto& sp = spans[si];
            const double tau = (sp.len > 1e-6) ? std::clamp((target_s - sp.s_start) / sp.len, 0.0, 1.0) : 0.0;
            const Vec3d f_pos = sp.eval_pos(tau);
            const Vec3d f_dir = sp.eval_tan(tau);
            const float f_rt = static_cast<float>(double(sp.r0) * (1.0 - tau) + double(sp.r1) * tau);
            const float fw = std::max(0.2f, fit.width_mm * mean_obj_s);
            const float r_add = std::max(0.1f, fit.radius_add_mm * mean_obj_s);
            const float ch = std::clamp(fit.chamfer_mm * mean_obj_s, 0.0f, 0.45f * std::min(fw, f_rt + r_add));
            emit_fitting_geometry(doc, op_mat, f_pos, f_dir, {}, f_rt, sec_wall_mm,
                                  fit.kind, PipeJointKind::None, false, (fit.u < 0.5f),
                                  fw, r_add, ch, fit.material_override,
                                  fit_op, fit_blend, fit_k, can_nest_bore, push_edit_direct, out);
        }
    }
    if (!auto_joints.empty() && eff_node.pipe_joint_kind != PipeJointKind::None) {
        const float jsc = std::clamp(eff_node.pipe_joint_scale, 1.05f, 2.5f);
        for (const auto& aj : auto_joints) {
            const float fw = std::max(0.45f, aj.r_mm * (aj.is_corner ? 0.85f : 1.05f));
            const float r_add = std::max(0.15f, aj.r_mm * (jsc - 1.0f));
            const float ch = std::clamp(0.18f * aj.r_mm, 0.04f, 0.40f * std::min(fw, aj.r_mm + r_add));
            const PipeJointKind pk = (eff_node.pipe_joint_kind == PipeJointKind::ElbowFitting && !aj.is_corner)
                ? PipeJointKind::SocketBell : eff_node.pipe_joint_kind;
            emit_fitting_geometry(doc, op_mat, aj.pos, aj.dir, aj.lateral_hint, aj.r_mm, sec_wall_mm,
                                  TubeFittingKind::Collar, pk, true, aj.is_start,
                                  fw, r_add, ch, eff_node.pipe_joint_material,
                                  fit_op, fit_blend, fit_k, can_nest_bore, push_edit_direct, out);
        }
    }

    if (multi_edit_wrap) {
        finish_multi(bmn, bmx);
    }
    return true;
}

void emit_single_op_instance(const SceneDocument& doc,
                             const rig::RigTransformTable* rig_xforms,
                             const CsgOpNode& node,
                             const ObjectNode& obj,
                             const GroupDef& grp,
                             bool convert_zup_to_yup,
                             uint8_t mirror_copy_mask,
                             uint8_t local_mirror_mask,
                             const Mat3& radial_rot,
                             bool radial_identity,
                             uint32_t cur_depth,
                             uint32_t& next_edit_id,
                             const CompileOptions& opts,
                             CompiledStudioScene& out,
                             std::unordered_map<uint64_t, std::vector<uint32_t>>& contour_dedup) {
    const Mat3 R_obj = mat3_from_mcsg_r(obj.transform.r);
    const Vec3d S_obj{
        obj.has_s ? static_cast<double>(obj.transform.s[0]) : 1.0,
        obj.has_s ? static_cast<double>(obj.transform.s[1]) : 1.0,
        obj.has_s ? static_cast<double>(obj.transform.s[2]) : 1.0,
    };
    const Vec3d T_obj{
        static_cast<double>(obj.transform.t[0]),
        static_cast<double>(obj.transform.t[1]),
        static_cast<double>(obj.transform.t[2]),
    };

    Mat3 R_op = mat3_from_mcsg_r(node.transform.r);
    Vec3d t_op{
        static_cast<double>(node.transform.t[0]),
        static_cast<double>(node.transform.t[1]),
        static_cast<double>(node.transform.t[2]),
    };

    for (int axis = 0; axis < 3; ++axis) {
        if ((mirror_copy_mask & (1u << axis)) != 0u) {
            t_op[axis] = -t_op[axis];
            for (int c = 0; c < 3; ++c) {
                R_op.cols[c][axis] = -R_op.cols[c][axis];
            }
        }
    }
    for (int axis = 0; axis < 3; ++axis) {
        if ((local_mirror_mask & (1u << axis)) != 0u) {
            for (int r = 0; r < 3; ++r) {
                R_op.cols[axis][r] = -R_op.cols[axis][r];
            }
        }
    }
    if (!radial_identity) {
        t_op = mat3_mul_vec(radial_rot, t_op);
        R_op = mat3_mul(radial_rot, R_op);
    }

    if (mat3_det(R_op) < 0.0) {
        ++out.stats.mirrored_matrices;
    }
    if (mat3_det(R_obj) < 0.0) {
        ++out.stats.mirrored_matrices;
    }

    const Vec3d scaled_t_op{S_obj[0] * t_op[0], S_obj[1] * t_op[1], S_obj[2] * t_op[2]};
    const Vec3d off_obj = mat3_mul_vec(R_obj, scaled_t_op);
    Vec3d pos_world{T_obj[0] + off_obj[0], T_obj[1] + off_obj[1], T_obj[2] + off_obj[2]};

    Mat3 R_world = mat3_mul(R_obj, R_op);
    if (convert_zup_to_yup) {
        const Mat3 z2y = mat3_zup_to_yup();
        pos_world = mat3_mul_vec(z2y, pos_world);
        R_world = mat3_mul(z2y, R_world);
    }

    const std::string& eff_bone = !node.bone_id.empty() ? node.bone_id : (!grp.bone_id.empty() ? grp.bone_id : obj.bone_id);
    if (rig_xforms && !eff_bone.empty()) {
        pos_world = rig_xforms->apply_point(eff_bone, pos_world);
        R_world.cols = rig_xforms->apply_rot_col_major(eff_bone, R_world.cols);
    }

    // In MagicaCSG .mcsg, 's' holds half-extents (radii); Engine primitives expect full diameters/extents.
    const float hx = std::max(0.05f, static_cast<float>(static_cast<double>(node.transform.s[0]) * S_obj[0]));
    const float hy = std::max(0.05f, static_cast<float>(static_cast<double>(node.transform.s[1]) * S_obj[1]));
    const float hz = std::max(0.05f, static_cast<float>(static_cast<double>(node.transform.s[2]) * S_obj[2]));
    const float fx = 2.0f * hx;
    const float fy = 2.0f * hy;
    const float fz = 2.0f * hz;
    const float mean_obj_s = static_cast<float>((S_obj[0] + S_obj[1] + S_obj[2]) / 3.0);

    sdf_engine::Operation engine_op = sdf_engine::Operation::Union;
    if (node.mode == "sub") engine_op = sdf_engine::Operation::Difference;
    else if (node.mode == "intersect") engine_op = sdf_engine::Operation::Intersect;
    else if (node.mode == "inset") engine_op = sdf_engine::Operation::Inset;
    else if (node.mode == "rep" || node.mode == "replace") engine_op = sdf_engine::Operation::Replace;

    const float blend_k = node.has_blend ? std::clamp(node.blend * mean_obj_s, 0.0f, 64.0f) : 0.0f;
    sdf_engine::BlendMode blend_mode = sdf_engine::BlendMode::None;
    if (blend_k > 1e-4f) {
        if (node.blend_style == 2u) blend_mode = sdf_engine::BlendMode::InvertedRound;
        else if (node.blend_chamfer || node.blend_style == 1u) blend_mode = sdf_engine::BlendMode::Chamfer;
        else blend_mode = sdf_engine::BlendMode::Smooth;
    }

    const bool is_additive_op =
        (engine_op == sdf_engine::Operation::Union || engine_op == sdf_engine::Operation::Replace);
    const bool has_mtl_ovr = (find_extra_field(node.extra_fields, "mtl") != nullptr);
    const bool has_pal_ovr = (find_extra_field(node.extra_fields, "pal") != nullptr);
    const bool op_affect_color =
        is_additive_op
            ? true
            : (node.has_paint_cut ? node.paint_cut : (node.has_rgb || has_mtl_ovr || has_pal_ovr));
    const bool allow_neutral_pbr_rgb = is_additive_op;
    const sdf_engine::EditMaterial op_mat =
        build_op_material(doc, obj, node, op_affect_color, allow_neutral_pbr_rgb);

    if (node.type == "paint" || node.mode == "paint") {
        if (node.stroke_samples.empty()) return;
        auto map_paint_sample = [&](const StrokeSampleNode& sn) -> std::array<float, 3> {
            Vec3d pl{static_cast<double>(sn.p[0]), static_cast<double>(sn.p[1]), static_cast<double>(sn.p[2])};
            Vec3d po = mat3_mul_vec(R_op, pl);
            po[0] += t_op[0]; po[1] += t_op[1]; po[2] += t_op[2];
            Vec3d so{S_obj[0] * po[0], S_obj[1] * po[1], S_obj[2] * po[2]};
            Vec3d wm = mat3_mul_vec(R_obj, so);
            wm[0] += T_obj[0]; wm[1] += T_obj[1]; wm[2] += T_obj[2];
            Vec3d wy = convert_zup_to_yup ? mat3_mul_vec(mat3_zup_to_yup(), wm) : wm;
            if (rig_xforms && !eff_bone.empty()) {
                wy = rig_xforms->apply_point(eff_bone, wy);
            }
            return {static_cast<float>(wy[0]), static_cast<float>(wy[1]), static_cast<float>(wy[2])};
        };
        const size_t n_pts = node.stroke_samples.size();
        if (n_pts == 1u) {
            const auto p0 = map_paint_sample(node.stroke_samples[0]);
            const float r0 = node.stroke_samples[0].r * mean_obj_s;
            out.paint_stamps.push_back(sdf_engine::make_paint_stamp(
                p0, p0, r0, node.paint_softness, node.rgb, node.paint_opacity,
                node.paint_rough, node.paint_metal, node.has_paint_pbr));
        } else {
            for (size_t si = 0; si + 1u < n_pts; ++si) {
                const auto p0 = map_paint_sample(node.stroke_samples[si]);
                const auto p1 = map_paint_sample(node.stroke_samples[si + 1u]);
                const float rm = 0.5f * (node.stroke_samples[si].r + node.stroke_samples[si + 1u].r) * mean_obj_s;
                out.paint_stamps.push_back(sdf_engine::make_paint_stamp(
                    p0, p1, rm, node.paint_softness, node.rgb, node.paint_opacity,
                    node.paint_rough, node.paint_metal, node.has_paint_pbr));
            }
        }
        return;
    }

    if (node.type == "stroke") {
        if (node.stroke_samples.empty()) return;
        const bool wrap_stroke = (cur_depth + 1u <= 7u);
        if (!wrap_stroke && mirror_copy_mask == 0u) {
            ++out.stats.depth_limit_warnings;
            out.diagnostics.push_back({DiagnosticKind::DepthLimitExceeded, obj.id, node.id,
                                       "Group depth limit (8) reached; stroke segments cannot wrap"});
        }
        if (wrap_stroke) {
            sdf::BrickInstruction b{};
            b.kind = sdf::BrickInstructionKind::Begin;
            out.instructions.push_back(b);
            out.stats.max_depth = std::max(out.stats.max_depth, cur_depth + 1u);
        }
        auto emit_raw_rc = [&](const Vec3d& w0, const Vec3d& w1, float r0, float r1) {
            const Vec3d mid{0.5 * (w0[0] + w1[0]), 0.5 * (w0[1] + w1[1]), 0.5 * (w0[2] + w1[2])};
            const sdf_engine::Transform tr_seg = make_engine_transform(mid, Mat3{});
            const float rparams[8]{
                static_cast<float>(w0[0] - mid[0]), static_cast<float>(w0[1] - mid[1]), static_cast<float>(w0[2] - mid[2]),
                static_cast<float>(w1[0] - mid[0]), static_cast<float>(w1[1] - mid[1]), static_cast<float>(w1[2] - mid[2]),
                std::max(0.05f, r0), std::max(0.05f, r1)
            };
            const sdf_engine::Engine::EditID eid = next_edit_id++;
            const auto we = make_world_edit(
                sdf_engine::PrimitiveType::RoundCone,
                wrap_stroke ? sdf_engine::Operation::Union : engine_op,
                wrap_stroke ? sdf_engine::BlendMode::None : blend_mode,
                wrap_stroke ? 0.0f : blend_k,
                tr_seg,
                rparams,
                grp.id,
                op_mat);
            append_compiled_edit(we, eid, obj.id, grp.id, node.id, mirror_copy_mask, out);
        };
        auto map_sample = [&](const StrokeSampleNode& sn) -> Vec3d {
            Vec3d pl{static_cast<double>(sn.p[0]), static_cast<double>(sn.p[1]), static_cast<double>(sn.p[2])};
            Vec3d po = mat3_mul_vec(R_op, pl);
            po[0] += t_op[0]; po[1] += t_op[1]; po[2] += t_op[2];
            Vec3d so{S_obj[0] * po[0], S_obj[1] * po[1], S_obj[2] * po[2]};
            Vec3d wm = mat3_mul_vec(R_obj, so);
            wm[0] += T_obj[0]; wm[1] += T_obj[1]; wm[2] += T_obj[2];
            Vec3d wy = convert_zup_to_yup ? mat3_mul_vec(mat3_zup_to_yup(), wm) : wm;
            if (rig_xforms && !eff_bone.empty()) {
                wy = rig_xforms->apply_point(eff_bone, wy);
            }
            return wy;
        };
        const size_t n_pts = node.stroke_samples.size();
        if (n_pts == 1u) {
            const Vec3d p0 = map_sample(node.stroke_samples[0]);
            const float r0 = node.stroke_samples[0].r * mean_obj_s;
            emit_raw_rc(p0, p0, r0, r0);
        } else {
            for (size_t si = 0; si + 1u < n_pts; ++si) {
                const Vec3d p0 = map_sample(node.stroke_samples[si]);
                const Vec3d p1 = map_sample(node.stroke_samples[si + 1u]);
                const float r0 = node.stroke_samples[si].r * mean_obj_s;
                const float r1 = node.stroke_samples[si + 1u].r * mean_obj_s;
                emit_raw_rc(p0, p1, r0, r1);
            }
        }
        if (wrap_stroke) {
            sdf::BrickInstruction e{};
            e.kind = sdf::BrickInstructionKind::End;
            e.op = engine_op;
            e.blend = blend_mode;
            e.k = blend_k;
            out.instructions.push_back(e);
            ++out.stats.emitted_groups;
        }
        return;
    }

    auto map_local_point = [&](const Vec3d& pl) -> Vec3d {
        Vec3d po = mat3_mul_vec(R_op, pl);
        po[0] += t_op[0]; po[1] += t_op[1]; po[2] += t_op[2];
        Vec3d so{S_obj[0] * po[0], S_obj[1] * po[1], S_obj[2] * po[2]};
        Vec3d wm = mat3_mul_vec(R_obj, so);
        wm[0] += T_obj[0]; wm[1] += T_obj[1]; wm[2] += T_obj[2];
        Vec3d wy = convert_zup_to_yup ? mat3_mul_vec(mat3_zup_to_yup(), wm) : wm;
        if (rig_xforms && !eff_bone.empty()) {
            wy = rig_xforms->apply_point(eff_bone, wy);
        }
        return wy;
    };

    auto push_edit_direct = [&](sdf_engine::PrimitiveType et, sdf_engine::Operation eop, sdf_engine::BlendMode eb, float ek,
                                const sdf_engine::Transform& etr, const float eparams[8], const sdf_engine::EditMaterial& emat) {
        const sdf_engine::Engine::EditID eid = next_edit_id++;
        const auto we = make_world_edit(et, eop, eb, ek, etr, eparams, grp.id, emat);
        append_compiled_edit(we, eid, obj.id, grp.id, node.id, mirror_copy_mask, out);
    };

    // P-032 / P-033: Multi-point 2D/3D Tube, PipePath (TubeSeg + G1 TubeArc), and Bezier curves/revolve
    const bool is_curve_node = is_curve_op_type(node.type);
    const bool is_revolve_op = (node.op == "revolve" || node.op == "torus") && (node.type == "bezier");
    if (is_curve_node || is_revolve_op) {
        CsgOpNode eff_node = node;
        bool handled_multi = false;
        const bool wrap_multi = (cur_depth + 1u <= 7u);
        auto begin_multi = [&]() {
            if (!wrap_multi && mirror_copy_mask == 0u) {
                ++out.stats.depth_limit_warnings;
                out.diagnostics.push_back({DiagnosticKind::DepthLimitExceeded, obj.id, node.id,
                                           "Group depth limit (8) reached; curve/poly group cannot isolate"});
            }
            if (wrap_multi) {
                sdf::BrickInstruction b{};
                b.kind = sdf::BrickInstructionKind::Begin;
                out.instructions.push_back(b);
                out.stats.max_depth = std::max(out.stats.max_depth, cur_depth + 1u);
            }
        };
        auto finish_multi = [&](const Vec3d& bmin_loc, const Vec3d& bmax_loc) {
            if (node.has_half && (node.half_mask & 7u) != 0u && wrap_multi) {
                const float ext_x = std::max({4.0f, static_cast<float>(std::abs(bmin_loc[0])), static_cast<float>(std::abs(bmax_loc[0]))}) * mean_obj_s * 1.25f + 4.0f;
                const float ext_y = std::max({4.0f, static_cast<float>(std::abs(bmin_loc[1])), static_cast<float>(std::abs(bmax_loc[1]))}) * mean_obj_s * 1.25f + 4.0f;
                const float ext_z = std::max({4.0f, static_cast<float>(std::abs(bmin_loc[2])), static_cast<float>(std::abs(bmax_loc[2]))}) * mean_obj_s * 1.25f + 4.0f;
                const Vec3d cen_loc{0.5 * (bmin_loc[0] + bmax_loc[0]), 0.5 * (bmin_loc[1] + bmax_loc[1]), 0.5 * (bmin_loc[2] + bmax_loc[2])};
                const Vec3d clip_loc{
                    (node.half_mask & 1u) ? (-double(ext_x)) : cen_loc[0],
                    (node.half_mask & 2u) ? (-double(ext_y)) : cen_loc[1],
                    (node.half_mask & 4u) ? (-double(ext_z)) : cen_loc[2],
                };
                const Vec3d off_w = mat3_mul_vec(R_world, clip_loc);
                const sdf_engine::Transform tr_clip = make_engine_transform(v3d_add(pos_world, off_w), R_world);
                float cp[8]{2.0f * ext_x, 2.0f * ext_y, 2.0f * ext_z, 0, 0, 0, 0, 0};
                sdf_engine::EditMaterial cm{};
                cm.affect_color = false;
                push_edit_direct(sdf_engine::PrimitiveType::Box, sdf_engine::Operation::Intersect, sdf_engine::BlendMode::None, 0.0f, tr_clip, cp, cm);
            }
            if (wrap_multi) {
                sdf::BrickInstruction e{};
                e.kind = sdf::BrickInstructionKind::End;
                e.op = engine_op;
                e.blend = blend_mode;
                e.k = blend_k;
                out.instructions.push_back(e);
                ++out.stats.emitted_groups;
            }
        };

        if (is_revolve_op) {
            std::vector<std::array<float, 3>> prof_pts;
            std::vector<float> prof_rad;
            bool dummy_closed = false;
            populate_curve_points_from_extra_fields(eff_node);
            evaluate_curve_polyline_for_op(eff_node, prof_pts, prof_rad, dummy_closed, 8u);
            if (prof_pts.size() >= 2u) {
                handled_multi = true;
                begin_multi();
                const bool is_torus_sweep = (node.op == "torus");
                const Mat3 R_rev_ax = is_torus_sweep ? R_world : mat3_mul(R_world, mat3_mcsg_y_as_z());
                const float r_maj = is_torus_sweep ? std::max(0.1f, 0.5f * (hx + hy)) : 0.0f;
                const size_t segs = prof_pts.size() - 1u;
                for (size_t i = 0; i < segs; ++i) {
                    const auto& pa = prof_pts[i];
                    const auto& pb = prof_pts[(i + 1u) % prof_pts.size()];
                    const float ra = std::max(0.05f, std::abs(r_maj + (pa[0] + prof_rad[i]) * mean_obj_s));
                    const float rb = std::max(0.05f, std::abs(r_maj + (pb[0] + prof_rad[(i + 1u) % prof_pts.size()]) * mean_obj_s));
                    const float dy = static_cast<float>(static_cast<double>(pb[1] - pa[1]) * (is_torus_sweep ? S_obj[2] : S_obj[1]));
                    const float y_mid_l = static_cast<float>(0.5 * static_cast<double>(pa[1] + pb[1]));
                    const Vec3d cen_w = map_local_point(is_torus_sweep
                        ? Vec3d{0.0, 0.0, static_cast<double>(y_mid_l)}
                        : Vec3d{0.0, static_cast<double>(y_mid_l), 0.0});
                    const float seg_h = std::max(0.15f, std::abs(dy));
                    const float rnd = std::clamp(0.18f * std::min({ra, rb, seg_h}), 0.01f, 0.45f * seg_h);
                    float rc_p[8]{dy >= 0.0f ? ra : rb, dy >= 0.0f ? rb : ra, seg_h, rnd, 0, 0, 0, 0};
                    const sdf_engine::Transform tr = make_engine_transform(cen_w, R_rev_ax);
                    push_edit_direct(sdf_engine::PrimitiveType::RoundedCone,
                                     wrap_multi ? sdf_engine::Operation::Union : engine_op,
                                     wrap_multi ? sdf_engine::BlendMode::None : blend_mode,
                                     wrap_multi ? 0.0f : blend_k,
                                     tr, rc_p, op_mat);
                }
                finish_multi({-double(hx), -double(hy), -double(hx)}, {double(hx), double(hy), double(hx)});
                return;
            }
        } else if (is_curve_node) {
            if (eff_node.curve_points.empty()) {
                populate_curve_points_from_extra_fields(eff_node);
            }
            if (eff_node.curve_points.size() >= 2u) {
                if (compile_tube_curve_op(doc, eff_node, engine_op, blend_mode, blend_k,
                                          S_obj, mean_obj_s, op_mat, map_local_point,
                                          begin_multi, finish_multi, push_edit_direct,
                                          wrap_multi, cur_depth, out, contour_dedup)) {
                    return;
                }
                handled_multi = true;
                const uint32_t shader_rib = eff_node.tube_corrugation.enabled
                    ? (1u + static_cast<uint32_t>(std::clamp<int>(static_cast<int>(eff_node.tube_corrugation.style), 0, 2)))
                    : 0u;
                const float rib_P = std::max(0.0f, eff_node.tube_corrugation.period_mm * mean_obj_s);
                const float rib_A = std::max(0.0f, eff_node.tube_corrugation.amp_mm * mean_obj_s);
                const float rib_duty = std::clamp(eff_node.tube_corrugation.crest_duty, 0.12f, 0.88f);
                const bool has_rib = (shader_rib != 0u && rib_P > 1e-4f && rib_A > 1e-4f);
                const uint32_t sec_kind = static_cast<uint32_t>(std::clamp<int>(static_cast<int>(eff_node.tube_section), 0, 2));
                const float xsec_aspect = std::clamp(eff_node.tube_section_aspect, 0.1f, 10.0f);
                const uint32_t cap_open_s = std::min<uint32_t>(eff_node.tube_cap_start, 1u);
                const uint32_t cap_open_e = std::min<uint32_t>(eff_node.tube_cap_end, 1u);

                struct PipeEmit {
                    sdf_engine::PrimitiveType type;
                    Vec3d pos;
                    Mat3 basis;
                    float params[8];
                };
                std::vector<PipeEmit> emits;
                std::vector<Vec3d> arc_len_pts;
                std::vector<float> arc_len_r;
                std::vector<double> arc_len_cum;

                // Track local bounds for optional MagicaCSG half-clip
                Vec3d bmn{1e9, 1e9, 1e9}, bmx{-1e9, -1e9, -1e9};
                auto record_local_bound = [&](const std::array<float, 3>& lp, float r) {
                    for (int a = 0; a < 3; ++a) {
                        bmn[a] = std::min(bmn[a], double(lp[a]) - double(r));
                        bmx[a] = std::max(bmx[a], double(lp[a]) + double(r));
                    }
                };

                if (eff_node.curve_mode == CurveInterpMode::PipePath && eff_node.pipe_fillet_mm > 0.05f && eff_node.curve_points.size() >= 3u) {
                    const size_t n_pts = std::min<size_t>(eff_node.curve_points.size(), kMaxCurvePoints);
                    const float plane_z = eff_node.curve_points[0].pos[2];
                    std::vector<Vec3d> W(n_pts);
                    std::vector<float> R(n_pts);
                    std::vector<double> cum_raw(n_pts, 0.0);
                    for (size_t i = 0; i < n_pts; ++i) {
                        const auto& p = eff_node.curve_points[i].pos;
                        const std::array<float, 3> lp{p[0], p[1], eff_node.curve_is_3d ? p[2] : plane_z};
                        record_local_bound(lp, eff_node.curve_points[i].radius_mm);
                        W[i] = map_local_point({lp[0], lp[1], lp[2]});
                        if (i > 0u) cum_raw[i] = cum_raw[i - 1u] + v3d_len(v3d_sub(W[i], W[i - 1u]));
                    }
                    const double total_raw = std::max(1e-6, cum_raw.back());
                    for (size_t i = 0; i < n_pts; ++i) {
                        float base_r = std::max(0.05f, eff_node.curve_points[i].radius_mm);
                        if (eff_node.tube_size_mode == TubeSizeMode::Uniform && !eff_node.curve_points.empty()) {
                            base_r = std::max(0.05f, eff_node.curve_points[0].radius_mm);
                        } else if (eff_node.tube_size_mode == TubeSizeMode::LinearTaper) {
                            const double u = cum_raw[i] / total_raw;
                            float mul = 1.0f;
                            if (eff_node.tube_profile.taper_len_start_u > 1e-4f && u < eff_node.tube_profile.taper_len_start_u) {
                                mul *= eff_node.tube_profile.taper_start + (1.0f - eff_node.tube_profile.taper_start) * static_cast<float>(u / eff_node.tube_profile.taper_len_start_u);
                            }
                            if (eff_node.tube_profile.taper_len_end_u > 1e-4f && u > (1.0 - eff_node.tube_profile.taper_len_end_u)) {
                                mul *= eff_node.tube_profile.taper_end + (1.0f - eff_node.tube_profile.taper_end) * static_cast<float>((1.0 - u) / eff_node.tube_profile.taper_len_end_u);
                            }
                            base_r = std::max(0.05f, base_r * mul);
                        }
                        R[i] = std::max(0.05f, base_r * mean_obj_s);
                    }

                    const float rf = eff_node.pipe_fillet_mm * mean_obj_s;
                    struct CornerArcInfo {
                        bool active = false;
                        double t_trim = 0.0;
                        double bend_r = 0.0;
                        double theta_h = 0.0;
                        Vec3d A{};
                        Vec3d B{};
                        Vec3d center{};
                        Mat3 arc_basis{};
                    };
                    std::vector<CornerArcInfo> corners(n_pts);
                    for (size_t i = 0; i < n_pts; ++i) {
                        const bool is_end = (!eff_node.closed && (i == 0u || i + 1u == n_pts));
                        if (is_end || !eff_node.curve_points[i].smooth_corner) continue;
                        const size_t ip = (i == 0u) ? (n_pts - 1u) : (i - 1u);
                        const size_t in = (i + 1u) % n_pts;
                        const Vec3d d1 = v3d_sub(W[i], W[ip]);
                        const Vec3d d2 = v3d_sub(W[in], W[i]);
                        const double l1 = v3d_len(d1), l2 = v3d_len(d2);
                        if (l1 < 1e-3 || l2 < 1e-3) continue;
                        const Vec3d u1 = v3d_mul(d1, 1.0 / l1), u2 = v3d_mul(d2, 1.0 / l2);
                        const double cos_turn = std::clamp(v3d_dot(u1, u2), -0.9999, 0.9999);
                        if (cos_turn > 0.999 || cos_turn < -0.995) continue;
                        const double theta_h = 0.5 * std::acos(cos_turn);
                        const double t_trim = std::min(double(rf) * std::tan(theta_h), 0.45 * std::min(l1, l2));
                        if (t_trim < 0.05) continue;
                        const double bend_r = t_trim / std::tan(theta_h);
                        const Vec3d x_arc = v3d_norm(v3d_sub(u1, u2), {1, 0, 0});
                        const Vec3d z_arc = v3d_norm(v3d_add(u1, u2), {0, 0, 1});
                        const Vec3d y_arc = v3d_norm(v3d_cross(z_arc, x_arc), {0, 1, 0});
                        corners[i] = {
                            true, t_trim, bend_r, theta_h,
                            v3d_sub(W[i], v3d_mul(u1, t_trim)),
                            v3d_add(W[i], v3d_mul(u2, t_trim)),
                            v3d_sub(W[i], v3d_mul(x_arc, bend_r / std::cos(theta_h))),
                            {{x_arc, y_arc, z_arc}}
                        };
                    }

                    double s_acc = 0.0;
                    Mat3 cur_frame{};
                    bool have_frame = false;
                    const size_t n_spans = eff_node.closed ? n_pts : (n_pts - 1u);
                    for (size_t sp = 0; sp < n_spans; ++sp) {
                        const size_t i0 = sp;
                        const size_t i1 = (sp + 1u) % n_pts;
                        const Vec3d u_span = v3d_norm(v3d_sub(W[i1], W[i0]));
                        const Vec3d seg_a = corners[i0].active ? corners[i0].B : W[i0];
                        const Vec3d seg_b = corners[i1].active ? corners[i1].A : W[i1];
                        const Vec3d seg_v = v3d_sub(seg_b, seg_a);
                        const double seg_len = v3d_len(seg_v);
                        if (seg_len > 1e-3) {
                            cur_frame = corners[i0].active
                                ? advance_bishop_frame(v3d_mul(seg_v, 1.0 / seg_len), &corners[i0].arc_basis)
                                : advance_bishop_frame(v3d_mul(seg_v, 1.0 / seg_len), have_frame ? &cur_frame : nullptr);
                            have_frame = true;
                            const uint32_t cs = (!eff_node.closed && sp == 0u && !corners[0].active)
                                ? cap_open_s
                                : (corners[i0].active ? 1u : 2u);
                            const uint32_t ce = (!eff_node.closed && sp + 1u == n_spans && !corners[i1].active)
                                ? cap_open_e
                                : (corners[i1].active ? 1u : 2u);
                            PipeEmit pe{sdf_engine::PrimitiveType::TubeSeg, v3d_mul(v3d_add(seg_a, seg_b), 0.5), cur_frame, {}};
                            pe.params[0] = static_cast<float>(0.5 * seg_len);
                            pe.params[1] = R[i0];
                            pe.params[2] = R[i1];
                            pe.params[3] = xsec_aspect;
                            pe.params[4] = rib_P;
                            pe.params[5] = rib_A;
                            pe.params[6] = static_cast<float>(s_acc);
                            pe.params[7] = static_cast<float>(pack_tube_flags_u32(shader_rib, sec_kind, cs, ce, rib_duty));
                            emits.push_back(pe);
                            s_acc += seg_len;
                        }
                        if (arc_len_pts.empty()) {
                            arc_len_pts.push_back(seg_a); arc_len_r.push_back(R[i0]); arc_len_cum.push_back(0.0);
                        }
                        arc_len_pts.push_back(seg_b); arc_len_r.push_back(R[i1]);
                        arc_len_cum.push_back(arc_len_cum.back() + seg_len);

                        if (corners[i1].active && (!eff_node.closed ? (i1 + 1u < n_pts) : true)) {
                            const auto& c = corners[i1];
                            const double arc_len = 2.0 * c.bend_r * c.theta_h;
                            const float r_joint_max = std::max(R[i1], R[(i1 + 1u) % n_pts]);
                            const bool arc_safe_for_ribs = !has_rib || (c.bend_r >= 1.8 * (double(r_joint_max) + double(rib_A)));
                            if (arc_safe_for_ribs) {
                                PipeEmit ae{sdf_engine::PrimitiveType::TubeArc, c.center, c.arc_basis, {}};
                                ae.params[0] = static_cast<float>(c.bend_r);
                                ae.params[1] = static_cast<float>(c.theta_h);
                                ae.params[2] = R[i1];
                                ae.params[3] = R[i1];
                                ae.params[4] = xsec_aspect;
                                ae.params[5] = rib_P;
                                ae.params[6] = rib_A;
                                ae.params[7] = pack_arc_flags_and_phase(pack_tube_flags_u32(shader_rib, sec_kind, 1u, 1u, rib_duty),
                                                                        static_cast<float>(s_acc), rib_P, has_rib);
                                emits.push_back(ae);
                                s_acc += arc_len;
                                cur_frame = c.arc_basis;
                                have_frame = true;
                            } else {
                                // Curvature tighter than 1.8*(r+A): discretize elbow into short TubeSeg + CoreSphere(r_valley)
                                const uint32_t k_sub = static_cast<uint32_t>(std::clamp(int(std::ceil(2.0 * c.theta_h / 0.28)), 4, 12));
                                Vec3d p_prev = c.A;
                                for (uint32_t ks = 1u; ks <= k_sub; ++ks) {
                                    const double th = -c.theta_h + 2.0 * c.theta_h * (double(ks) / double(k_sub));
                                    const Vec3d p_cur = v3d_add(c.center,
                                        v3d_add(v3d_mul(c.arc_basis.cols[0], c.bend_r * std::cos(th)),
                                                v3d_mul(c.arc_basis.cols[2], c.bend_r * std::sin(th))));
                                    const double sl = v3d_len(v3d_sub(p_cur, p_prev));
                                    cur_frame = advance_bishop_frame(v3d_sub(p_cur, p_prev), &cur_frame);
                                    PipeEmit se{sdf_engine::PrimitiveType::TubeSeg, v3d_mul(v3d_add(p_prev, p_cur), 0.5), cur_frame, {}};
                                    se.params[0] = static_cast<float>(0.5 * sl);
                                    se.params[1] = R[i1]; se.params[2] = R[i1];
                                    se.params[3] = xsec_aspect; se.params[4] = rib_P; se.params[5] = rib_A;
                                    se.params[6] = static_cast<float>(s_acc);
                                    se.params[7] = static_cast<float>(pack_tube_flags_u32(shader_rib, sec_kind, ks == 1u ? 1u : 2u, ks == k_sub ? 1u : 2u, rib_duty));
                                    emits.push_back(se);
                                    s_acc += sl;
                                    p_prev = p_cur;
                                }
                            }
                            arc_len_pts.push_back(c.B); arc_len_r.push_back(R[i1]);
                            arc_len_cum.push_back(arc_len_cum.back() + arc_len);
                        }
                        (void)u_span;
                    }
                } else {
                    const uint32_t subdiv = (eff_node.curve_mode == CurveInterpMode::Polyline)
                        ? 1u
                        : std::clamp<uint32_t>(static_cast<uint32_t>(260u / std::max<size_t>(1u, eff_node.curve_points.size())), 4u, 10u);
                    std::vector<std::array<float, 3>> raw_pts;
                    std::vector<float> raw_r;
                    bool is_closed = eff_node.closed;
                    if (evaluate_curve_polyline_for_op(eff_node, raw_pts, raw_r, is_closed, subdiv) && raw_pts.size() >= 2u) {
                        std::vector<Vec3d> W;
                        std::vector<float> R;
                        W.reserve(raw_pts.size());
                        R.reserve(raw_pts.size());
                        for (size_t i = 0; i < raw_pts.size(); ++i) {
                            record_local_bound(raw_pts[i], raw_r[i]);
                            const Vec3d wp = map_local_point({raw_pts[i][0], raw_pts[i][1], raw_pts[i][2]});
                            const float wr = std::max(0.05f, raw_r[i] * mean_obj_s);
                            if (W.empty() || v3d_len(v3d_sub(wp, W.back())) > 1e-3) {
                                W.push_back(wp);
                                R.push_back(wr);
                            }
                        }
                        if (W.size() >= 2u) {
                            const size_t n_segs = is_closed ? W.size() : (W.size() - 1u);
                            std::vector<Vec3d> dirs(n_segs);
                            std::vector<double> lens(n_segs);
                            for (size_t s = 0; s < n_segs; ++s) {
                                const Vec3d d = v3d_sub(W[(s + 1u) % W.size()], W[s]);
                                lens[s] = std::max(1e-4, v3d_len(d));
                                dirs[s] = v3d_mul(d, 1.0 / lens[s]);
                            }
                            double s_acc = 0.0;
                            Mat3 cur_frame{};
                            bool have_frame = false;
                            arc_len_pts.push_back(W[0]);
                            arc_len_r.push_back(R[0]);
                            arc_len_cum.push_back(0.0);
                            for (size_t s = 0; s < n_segs; ++s) {
                                const size_t s_prev = (s == 0u) ? (is_closed ? n_segs - 1u : 0u) : (s - 1u);
                                const size_t s_next = (s + 1u < n_segs) ? (s + 1u) : (is_closed ? 0u : s);
                                const bool has_prev = is_closed || (s > 0u);
                                const bool has_next = is_closed || (s + 1u < n_segs);
                                uint32_t cs = cap_open_s;
                                uint32_t ce = cap_open_e;
                                if (has_prev) {
                                    const double dp = v3d_dot(dirs[s_prev], dirs[s]);
                                    cs = (dp < 0.9986 || eff_node.tube_corrugation.smooth_joints) ? 2u : 1u;
                                }
                                if (has_next) {
                                    const double dn = v3d_dot(dirs[s], dirs[s_next]);
                                    ce = (dn < 0.9986 || eff_node.tube_corrugation.smooth_joints) ? 2u : 1u;
                                }
                                cur_frame = advance_bishop_frame(dirs[s], have_frame ? &cur_frame : nullptr);
                                have_frame = true;
                                PipeEmit pe{sdf_engine::PrimitiveType::TubeSeg,
                                            v3d_mul(v3d_add(W[s], W[(s + 1u) % W.size()]), 0.5), cur_frame, {}};
                                pe.params[0] = static_cast<float>(0.5 * lens[s]);
                                pe.params[1] = R[s];
                                pe.params[2] = R[(s + 1u) % W.size()];
                                pe.params[3] = xsec_aspect;
                                pe.params[4] = rib_P;
                                pe.params[5] = rib_A;
                                pe.params[6] = static_cast<float>(s_acc);
                                pe.params[7] = static_cast<float>(pack_tube_flags_u32(shader_rib, sec_kind, cs, ce, rib_duty));
                                emits.push_back(pe);
                                s_acc += lens[s];
                                arc_len_pts.push_back(W[(s + 1u) % W.size()]);
                                arc_len_r.push_back(R[(s + 1u) % W.size()]);
                                arc_len_cum.push_back(s_acc);
                            }
                        }
                    }
                }

                if (!emits.empty()) {
                    const bool multi_edit_wrap = wrap_multi && (emits.size() > 1u || !eff_node.tube_fittings.empty() || node.has_half || node.slice_enabled);
                    if (multi_edit_wrap) {
                        begin_multi();
                    }
                    for (const auto& pe : emits) {
                        if (out.world_edits.size() >= opts.max_compiled_edits) break;
                        push_edit_direct(pe.type,
                                         multi_edit_wrap ? sdf_engine::Operation::Union : engine_op,
                                         multi_edit_wrap ? sdf_engine::BlendMode::None : blend_mode,
                                         multi_edit_wrap ? 0.0f : blend_k,
                                         make_engine_transform(pe.pos, pe.basis), pe.params, op_mat);
                    }
                    // Procedural hydraulic fittings (Collar, Flange, HexNut) along total arc length
                    if (!eff_node.tube_fittings.empty() && arc_len_pts.size() >= 2u && arc_len_cum.back() > 1e-4) {
                        const double tot_len = arc_len_cum.back();
                        for (const auto& fit : eff_node.tube_fittings) {
                            if (out.world_edits.size() >= opts.max_compiled_edits) break;
                            const double target_s = std::clamp(double(fit.u), 0.0, 1.0) * tot_len;
                            size_t seg_i = 0u;
                            while (seg_i + 1u < arc_len_cum.size() - 1u && arc_len_cum[seg_i + 1u] < target_s) ++seg_i;
                            const double s0 = arc_len_cum[seg_i];
                            const double s1 = arc_len_cum[seg_i + 1u];
                            const double t = (s1 > s0 + 1e-6) ? std::clamp((target_s - s0) / (s1 - s0), 0.0, 1.0) : 0.0;
                            const Vec3d f_pos = v3d_add(arc_len_pts[seg_i], v3d_mul(v3d_sub(arc_len_pts[seg_i + 1u], arc_len_pts[seg_i]), t));
                            const float f_rt = static_cast<float>(double(arc_len_r[seg_i]) * (1.0 - t) + double(arc_len_r[seg_i + 1u]) * t);
                            const Vec3d f_dir = v3d_norm(v3d_sub(arc_len_pts[seg_i + 1u], arc_len_pts[seg_i]));
                            const float fw = std::max(0.2f, fit.width_mm * mean_obj_s);
                            const float r_add = std::max(0.1f, fit.radius_add_mm * mean_obj_s);
                            const float ch = std::clamp(fit.chamfer_mm * mean_obj_s, 0.0f, 0.45f * std::min(fw, f_rt + r_add));
                            emit_fitting_geometry(doc, op_mat, f_pos, f_dir, {}, f_rt,
                                                  std::max(0.0f, eff_node.tube_section_wall_mm * mean_obj_s),
                                                  fit.kind, PipeJointKind::None, false, (fit.u < 0.5f),
                                                  fw, r_add, ch, fit.material_override,
                                                  multi_edit_wrap ? sdf_engine::Operation::Union : engine_op,
                                                  multi_edit_wrap ? sdf_engine::BlendMode::None : blend_mode,
                                                  multi_edit_wrap ? 0.0f : blend_k,
                                                  (cur_depth + (multi_edit_wrap ? 2u : 1u) <= 7u),
                                                  push_edit_direct, out);
                        }
                    }
                    if (multi_edit_wrap) {
                        finish_multi(bmn, bmx);
                    }
                    return;
                }
            }
        }
        (void)handled_multi;
    }

    sdf_engine::PrimitiveType ptype = sdf_engine::PrimitiveType::RoundedBox;
    float params[8]{};
    Mat3 R_prim = R_world;
    bool has_hole = false;
    float hole_r = 0.0f;
    float hole_h = 0.0f;
    struct ExtraSectorPrim {
        Mat3 R{};
        Vec3d pos{};
        float params[8]{};
    };
    std::vector<ExtraSectorPrim> multi_prims;
    struct ExtraPrimEdit {
        sdf_engine::PrimitiveType type = sdf_engine::PrimitiveType::Box;
        sdf_engine::Operation op = sdf_engine::Operation::Union;
        Mat3 R{};
        Vec3d pos{};
        float params[8]{};
        sdf_engine::EditMaterial mat{};
    };
    std::vector<ExtraPrimEdit> extra_prim_edits;
    const float poly_star_pct = (node.type == "polygon")
                                    ? std::clamp(node.has_star_pct ? node.star_pct : parse_extra_float(node, "star%", 0.0f), 0.0f, 0.92f)
                                    : 0.0f;

    auto eff_bevel_mm = [&](float max_lim) -> float {
        if (node.bevel_in_mm || (!node.has_bevel_pct && node.has_bevel)) {
            return std::clamp(node.bevel * mean_obj_s, 0.0f, max_lim);
        }
        return node.has_bevel_pct ? std::clamp(max_lim * node.bevel_pct, 0.0f, max_lim) : 0.0f;
    };
    auto eff_round_mm = [&](float max_lim) -> float {
        if (node.round_in_mm || (!node.has_round_pct && node.has_round_v)) {
            return std::clamp(node.round_v * mean_obj_s, 0.0f, max_lim);
        }
        return node.has_round_pct ? std::clamp(max_lim * node.round_pct, 0.0f, max_lim) : 0.0f;
    };
    auto eff_chamfer_mm = [&](float max_lim) -> float {
        if (!node.has_edge_chamfer) return 0.0f;
        if (node.edge_chamfer_in_mm) return std::clamp(node.edge_chamfer_pct * mean_obj_s, 0.0f, max_lim);
        return std::clamp(max_lim * node.edge_chamfer_pct, 0.0f, max_lim);
    };
    auto eff_hole_mm = [&](float max_r) -> float {
        if (node.hole_in_mm || (!node.has_hole_pct && node.has_hole_v)) {
            return std::clamp(node.hole_v * mean_obj_s, 0.0f, max_r);
        }
        return node.has_hole_pct ? std::clamp(max_r * node.hole_pct, 0.0f, max_r) : 0.0f;
    };
    auto eff_cone_val = [&](float base_r_xy) -> float {
        if (node.cone_iso) {
            return std::clamp(fz / std::max(base_r_xy, 1e-4f), 0.0f, 1.0f);
        }
        if (node.cone_in_mm || (!node.has_cone_pct && node.has_cone_v)) {
            return std::clamp((node.cone_v * mean_obj_s) / std::max(base_r_xy, 1e-4f), 0.0f, 1.0f);
        }
        return node.has_cone_pct ? std::clamp(node.cone_pct, 0.0f, 1.0f) : 0.0f;
    };
    const uint32_t sweep_mode = (node.op == "torus") ? 2u : ((node.op == "revolve") ? 1u : 0u);
    auto emit_contour2d = [&](const ContourBuildResult& cb,
                              float rounding_mm,
                              float cone_v,
                              bool allow_revolve,
                              bool check_hole) -> bool {
        if (!cb.valid || cb.segments.empty()) return false;
        const uint32_t seg_start = append_contour_slice_dedup(out, cb.segments, contour_dedup);
        const uint32_t eff_sweep = allow_revolve ? std::min<uint32_t>(sweep_mode, 2u) : 0u;
        const float rev_r = (eff_sweep == 2u) ? std::max(0.1f, 0.5f * (hx + hy)) : 0.0f;
        R_prim = (eff_sweep != 0u) ? mat3_mul(R_world, mat3_mcsg_y_as_z()) : R_world;
        ptype = sdf_engine::PrimitiveType::Contour2D;
        params[0] = static_cast<float>(seg_start);
        params[1] = static_cast<float>(cb.segments.size());
        params[2] = std::max(0.1f, fz);
        params[3] = (eff_sweep == 0u)
            ? std::clamp(rounding_mm, 0.0f, std::max(0.0f, hz - 1e-3f))
            : std::max(0.0f, rounding_mm);
        params[4] = std::max(0.1f, cb.bbox_w);
        params[5] = std::max(0.1f, cb.bbox_h);
        params[6] = rev_r;
        params[7] = static_cast<float>(eff_sweep != 0u ? 10u : 0u) + std::clamp(cone_v, 0.0f, 0.98f);
        if (check_hole && eff_sweep != 2u) {
            const float hr = eff_hole_mm(0.95f * std::min(hx, hy));
            if (hr > 0.02f) {
                has_hole = true;
                hole_r = std::max(0.05f, hr);
                hole_h = fz * 1.15f;
            }
        }
        return true;
    };

    if (node.type == "cube") {
        const float min_half = std::min({hx, hy, hz});
        const float min_xy = std::min(hx, hy);
        const float cone_val = eff_cone_val(min_xy);
        const float ch_2d = eff_chamfer_mm(min_xy);
        const bool has_explicit_bevel = node.has_bevel || node.has_bevel_pct;
        const bool has_explicit_round = node.has_round_pct || node.has_round_v;
        const float r_xy = has_explicit_round ? eff_round_mm(min_xy) : 0.0f;
        const float r_3d = has_explicit_bevel ? eff_bevel_mm(0.96f * min_half) : (has_explicit_round ? eff_round_mm(0.95f * min_half) : 0.0f);
        if (sweep_mode == 0u && cone_val <= 1e-4f && ch_2d <= 1e-4f &&
            (!has_explicit_bevel || !has_explicit_round || std::abs(r_xy - r_3d) <= 1e-4f)) {
            const float rounding = has_explicit_bevel ? r_3d : std::clamp(0.95f * min_half * (node.has_round_pct ? node.round_pct : 0.0f), 0.0f, 0.96f * min_half);
            const float eff_round = (node.round_in_mm || node.bevel_in_mm) ? std::max(r_3d, r_xy) : rounding;
            if (eff_round > 0.01f) {
                ptype = sdf_engine::PrimitiveType::RoundedBox;
                params[0] = fx;
                params[1] = fy;
                params[2] = fz;
                params[3] = std::min(eff_round, 0.96f * min_half);
            } else {
                ptype = sdf_engine::PrimitiveType::Box;
                params[0] = fx;
                params[1] = fy;
                params[2] = fz;
            }
        } else {
            R_prim = (sweep_mode == 1u) ? mat3_mul(R_world, mat3_mcsg_y_as_z()) : R_world;
            ptype = sdf_engine::PrimitiveType::ProfileSweep;
            const float hole_v = eff_hole_mm(0.96f * min_xy);
            if (sweep_mode == 2u) {
                const float r_outer = 0.5f * (hx + hy);
                const float h_frac = (hole_v > 0.02f) ? std::clamp(hole_v / std::max(min_xy, 1e-4f), 0.02f, 0.95f) : 0.0f;
                const float r_rad = (h_frac > 0.0f) ? (0.5f * (1.0f - h_frac) * r_outer) : std::clamp(hz, 0.05f, 0.48f * r_outer);
                const float r_maj = std::max(0.05f, r_outer - r_rad);
                const float c_lim = std::min(r_rad, hz);
                const float b3 = has_explicit_bevel ? std::clamp(r_3d, 0.0f, c_lim) : 0.0f;
                const float r2 = has_explicit_round ? std::clamp(eff_round_mm(c_lim), 0.0f, c_lim) : b3;
                params[0] = r_rad; params[1] = hz; params[2] = r_maj;
                params[3] = std::clamp(ch_2d, 0.0f, c_lim);
                params[4] = b3; params[5] = cone_val; params[6] = std::max(0.0f, r2 - b3);
            } else if (sweep_mode == 1u) {
                const float rx = std::max(0.05f, 0.5f * (hx + hz));
                const float c_lim = std::min(rx, hy);
                const float b3 = has_explicit_bevel ? std::clamp(r_3d, 0.0f, c_lim) : 0.0f;
                const float r2 = has_explicit_round ? std::clamp(eff_round_mm(c_lim), 0.0f, c_lim) : b3;
                params[0] = rx; params[1] = hy; params[2] = 0.0f;
                params[3] = std::clamp(ch_2d, 0.0f, c_lim);
                params[4] = b3; params[5] = cone_val; params[6] = std::max(0.0f, r2 - b3);
            } else {
                const float b3 = has_explicit_bevel ? r_3d : 0.0f;
                params[0] = hx; params[1] = hy; params[2] = hz;
                params[3] = std::clamp(ch_2d, 0.0f, min_xy);
                params[4] = std::clamp(b3, 0.0f, 0.96f * min_half);
                params[5] = cone_val;
                params[6] = has_explicit_round ? std::max(0.0f, std::min(r_xy, 0.96f * min_xy) - params[4]) : 0.0f;
            }
            params[7] = static_cast<float>(sweep_mode | 0u);
        }
        if (sweep_mode != 2u) {
            const float hr = eff_hole_mm(0.96f * min_xy);
            if (hr > 0.02f) {
                has_hole = true;
                hole_r = std::max(0.05f, hr);
                hole_h = fz * 1.15f;
            }
        }
    } else if (node.type == "capsule") {
        R_prim = R_world;
        const float rad = std::clamp(0.5f * (hx + hz), 0.05f, 512.0f);
        const float half_seg = std::max(0.0f, hy - rad);
        ptype = sdf_engine::PrimitiveType::Capsule;
        params[0] = 0.0f; params[1] = -half_seg; params[2] = 0.0f;
        params[3] = 0.0f; params[4] = half_seg;  params[5] = 0.0f;
        params[6] = rad;
    } else if (node.type == "sphere" || node.type == "ellipsoid") {
        const float max_d = std::max({hx, hy, hz});
        const float min_d = std::min({hx, hy, hz});
        const bool use_power = node.has_power && std::abs(node.power - 2.0f) > 0.01f;
        if (max_d / std::max(min_d, 1e-4f) <= 1.05f && !use_power) {
            // Exact analytic sphere via zero-length Capsule (radius = s)
            ptype = sdf_engine::PrimitiveType::Capsule;
            params[6] = std::cbrt(hx * hy * hz);
        } else {
            // Exact 3-axis analytic Ellipsoid / Superellipsoid
            R_prim = R_world;
            ptype = sdf_engine::PrimitiveType::Ellipsoid;
            params[0] = fx;
            params[1] = fy;
            params[2] = fz;
            params[3] = use_power ? std::clamp(node.power, 0.5f, 8.0f) : 0.0f;
        }
        const float hr = eff_hole_mm(0.95f * std::min(hx, hy));
        if (hr > 0.02f) {
            has_hole = true;
            hole_r = std::max(0.05f, hr);
            hole_h = fz * 1.15f;
        }
    } else if (node.type == "cylinder") {
        const float r = 0.5f * (hx + hy);
        const float h = fz;
        const float max_xy = std::max(hx, hy);
        const float min_xy = std::min(hx, hy);
        const float cone_val = eff_cone_val(min_xy);
        const float bevel_val = (node.has_bevel || node.has_bevel_pct)
            ? eff_bevel_mm(0.96f * std::min(min_xy, hz))
            : eff_round_mm(0.95f * std::min(min_xy, hz));
        if (node.op == "torus") {
            const float hr = eff_hole_mm(0.95f * min_xy);
            if (hr > 0.02f) {
                R_prim = R_world;
                const float r_outer = 0.5f * (hx + hy);
                const float r_rad = std::max(0.05f, 0.5f * (r_outer - hr));
                const float r_maj = std::max(0.05f, r_outer - r_rad);
                const float r_round = std::min(r_rad, hz);
                ptype = sdf_engine::PrimitiveType::ProfileSweep;
                params[0] = r_rad; params[1] = hz; params[2] = r_maj;
                params[3] = 0.0f;  params[4] = r_round; params[5] = 0.0f;
                params[6] = 0.0f;  params[7] = 2.0f; // subkind=0, sweep=torus
            } else {
                R_prim = mat3_mul(R_world, mat3_eng_y_to_mcsg_z());
                const float major_r = std::max(0.1f, 0.5f * (hx + hy));
                const float minor_r = std::clamp(hz, 0.05f, major_r * 0.95f);
                ptype = sdf_engine::PrimitiveType::Torus;
                params[0] = major_r;
                params[1] = minor_r;
            }
        } else {
            if (max_xy / std::max(min_xy, 1e-4f) > 1.08f) {
                R_prim = R_world;
                ptype = sdf_engine::PrimitiveType::EllipticCylinder;
                params[0] = fx;
                params[1] = fy;
                params[2] = fz;
                params[3] = bevel_val;
                params[4] = cone_val;
            } else if (cone_val > 1e-3f) {
                R_prim = R_world;
                const float r_top = std::max(0.0f, r * (1.0f - cone_val));
                ptype = sdf_engine::PrimitiveType::RoundedCone;
                params[0] = r;
                params[1] = r_top;
                params[2] = fz;
                params[3] = bevel_val;
            } else {
                R_prim = mat3_mul(R_world, mat3_eng_y_to_mcsg_z());
                if (bevel_val > 0.01f) {
                    ptype = sdf_engine::PrimitiveType::RoundedCylinder;
                    params[0] = r;
                    params[1] = h;
                    params[2] = bevel_val;
                } else {
                    ptype = sdf_engine::PrimitiveType::Cylinder;
                    params[0] = r;
                    params[1] = h;
                }
            }
            const float hr = eff_hole_mm(0.96f * r);
            if (hr > 0.02f) {
                has_hole = true;
                hole_r = std::max(0.05f, hr);
                hole_h = h * 1.10f;
            }
        }
    } else if (node.type == "rhombus" || node.type == "jt") {
        const float min_h = std::min({hx, hy, hz});
        const float cone_val = eff_cone_val(std::min(hx, hy));
        float rounding = (node.has_bevel || node.has_bevel_pct)
            ? eff_bevel_mm(0.85f * min_h)
            : eff_round_mm(0.65f * min_h);
        const float raw_ym = (std::abs(node.rhombus_y_mid) > 1e-5f)
            ? (node.rhombus_y_mid * static_cast<float>(S_obj[1]))
            : (parse_extra_float(node, "line_t", 0.0f) * hy);
        const float y_mid = std::clamp(raw_ym, -0.92f * hy, 0.92f * hy);
        if (node.jt_curved && sweep_mode != 2u) {
            const float c_hx = (sweep_mode == 1u) ? std::max(0.05f, 0.5f * (hx + hz)) : hx;
            const auto cb = build_jt_curved_contour(node, c_hx, hy, y_mid);
            emit_contour2d(cb, rounding, cone_val, true, false);
        } else if (sweep_mode == 0u && cone_val <= 1e-4f && !node.jt_curved) {
            R_prim = R_world;
            ptype = sdf_engine::PrimitiveType::Rhombus;
            params[0] = fx;
            params[1] = fy;
            params[2] = fz;
            params[3] = y_mid;
            params[4] = rounding;
        } else {
            R_prim = (sweep_mode == 1u) ? mat3_mul(R_world, mat3_mcsg_y_as_z()) : R_world;
            ptype = sdf_engine::PrimitiveType::ProfileSweep;
            if (sweep_mode == 2u) {
                const float r_outer = 0.5f * (hx + hy);
                const float r_rad = std::clamp(hz, 0.05f, 0.45f * r_outer);
                const float r_maj = std::max(0.05f, r_outer - r_rad);
                params[0] = r_rad;
                params[1] = hz;
                params[2] = r_maj;
                params[3] = std::clamp(y_mid * (hz / std::max(hy, 1e-4f)), -0.92f * hz, 0.92f * hz);
                params[4] = std::min(rounding, 0.75f * std::min(r_rad, hz));
            } else if (sweep_mode == 1u) {
                const float rx = std::max(0.05f, 0.5f * (hx + hz));
                params[0] = rx;
                params[1] = hy;
                params[2] = 0.0f;
                params[3] = y_mid;
                params[4] = std::min(rounding, 0.85f * std::min(rx, hy));
            } else {
                params[0] = hx; params[1] = hy; params[2] = hz;
                params[3] = y_mid; params[4] = rounding;
            }
            params[5] = cone_val;
            params[6] = 0.0f;
            params[7] = static_cast<float>(sweep_mode | 8u);
        }
        if (sweep_mode != 2u) {
            const float hr = eff_hole_mm(0.95f * std::min(hx, hy));
            if (hr > 0.02f) {
                has_hole = true;
                hole_r = std::max(0.05f, hr);
                hole_h = fz * 1.15f;
            }
        }
    } else if (node.type == "triangle") {
        const float min_h = std::min({hx, hy, hz});
        const float cone_val = eff_cone_val(std::min(hx, hy));
        const float rounding = (node.has_bevel || node.has_bevel_pct)
            ? eff_bevel_mm(0.85f * min_h)
            : eff_round_mm(0.85f * min_h);
        const float top_w_pct = std::clamp(node.has_top_w ? node.top_w_pct : parse_extra_float(node, "top_w%", 0.0f), 0.0f, 1.0f);
        const float top_v_pct = std::clamp(node.has_top_v ? node.top_v_pct : parse_extra_float(node, "top_v%", 0.0f), -1.0f, 1.0f);
        if (sweep_mode == 0u && cone_val <= 1e-4f) {
            R_prim = R_world;
            const float bx_in = std::max(0.01f, hx - rounding);
            const float hy_in = std::max(0.01f, hy - rounding);
            const float hz_in = std::max(0.01f, hz - rounding);
            const float tw_target = top_w_pct * hx;
            const float tw_in = std::max(0.0f, std::min(bx_in, tw_target - rounding));
            const float tx = top_v_pct * std::max(0.0f, bx_in - tw_in);
            ptype = sdf_engine::PrimitiveType::TriQuadPrism;
            params[0] = bx_in; params[1] = tw_in; params[2] = tx;
            params[3] = hy_in; params[4] = 2.0f * hz_in; params[5] = rounding;
        } else {
            R_prim = (sweep_mode == 1u) ? mat3_mul(R_world, mat3_mcsg_y_as_z()) : R_world;
            ptype = sdf_engine::PrimitiveType::ProfileSweep;
            float base_w = hx, base_h = hy, span_v = hz;
            if (sweep_mode == 2u) {
                const float r_outer = 0.5f * (hx + hy);
                const float r_rad = std::clamp(hz, 0.05f, 0.45f * r_outer);
                base_w = r_rad;
                base_h = hz;
                span_v = std::max(0.05f, r_outer - r_rad);
            } else if (sweep_mode == 1u) {
                base_w = std::max(0.05f, 0.5f * (hx + hz));
                base_h = hy;
                span_v = 0.0f;
            }
            const float rr = std::min(rounding, 0.85f * std::min(base_w, base_h));
            const float bx_in = std::max(0.01f, base_w - rr);
            const float hy_in = std::max(0.01f, base_h - rr);
            const float tw_in = std::max(0.0f, std::min(bx_in, top_w_pct * base_w - rr));
            const float tx = top_v_pct * std::max(0.0f, bx_in - tw_in);
            params[0] = bx_in; params[1] = tw_in; params[2] = tx; params[3] = hy_in;
            params[4] = (sweep_mode == 0u) ? std::max(0.01f, hz - rr) : span_v;
            params[5] = rr; params[6] = cone_val;
            params[7] = static_cast<float>(sweep_mode | 4u);
        }
        if (sweep_mode != 2u) {
            const float hr = eff_hole_mm(0.95f * std::min(hx, hy));
            if (hr > 0.02f) {
                has_hole = true;
                hole_r = std::max(0.05f, hr);
                hole_h = fz * 1.15f;
            }
        }
    } else if (node.type == "hex_prism" ||
               (node.type == "polygon" && sweep_mode == 0u &&
                (!node.has_n_sides || node.n_sides <= 0 || node.n_sides == 6) &&
                poly_star_pct <= 0.01f && eff_cone_val(std::min(hx, hy)) <= 1e-4f &&
                !node.has_bevel && !node.has_bevel_pct && !node.has_round_pct && !node.has_round_v)) {
        R_prim = R_world;
        ptype = sdf_engine::PrimitiveType::HexPrism;
        params[0] = std::max(0.05f, std::min(hx, hy));
        params[1] = std::max(0.05f, fz);
        const float hr = eff_hole_mm(0.95f * std::min(hx, hy));
        if (hr > 0.02f) {
            has_hole = true;
            hole_r = std::max(0.05f, hr);
            hole_h = fz * 1.15f;
        }
    } else if (node.type == "polygon") {
        const int sides = std::clamp((node.has_n_sides && node.n_sides >= 3) ? node.n_sides : 6, 3, 64);
        const float min_h = std::min({hx, hy, hz});
        const float cone_val = eff_cone_val(0.5f * (hx + hy));
        const float rounding = (node.has_bevel || node.has_bevel_pct)
            ? eff_bevel_mm(0.85f * min_h)
            : eff_round_mm(0.85f * min_h);
        R_prim = (sweep_mode == 1u) ? mat3_mul(R_world, mat3_mcsg_y_as_z()) : R_world;
        ptype = sdf_engine::PrimitiveType::PolygonPrism;
        if (sweep_mode == 2u) {
            const float r_outer = 0.5f * (hx + hy);
            const float r_cs = std::clamp(hz, 0.05f, 0.45f * r_outer);
            const float r_maj = std::max(0.05f, r_outer - r_cs);
            params[0] = r_cs; params[1] = r_cs; params[2] = r_maj;
            params[3] = static_cast<float>(sides); params[4] = poly_star_pct;
            params[5] = std::min(rounding, 0.85f * r_cs); params[6] = 2.0f;
        } else if (sweep_mode == 1u) {
            const float r_cs = std::max(0.05f, 0.5f * (hx + hz));
            params[0] = r_cs; params[1] = r_cs; params[2] = 0.0f;
            params[3] = static_cast<float>(sides); params[4] = poly_star_pct;
            params[5] = std::min(rounding, 0.85f * r_cs); params[6] = 1.0f;
        } else {
            const float r_bot = std::max(0.05f, 0.5f * (hx + hy));
            const float r_top = std::max(0.0f, r_bot * (1.0f - cone_val));
            params[0] = r_bot; params[1] = r_top; params[2] = std::max(0.05f, fz);
            params[3] = static_cast<float>(sides); params[4] = poly_star_pct;
            params[5] = rounding; params[6] = 0.0f;
        }
        if (sweep_mode != 2u) {
            const float hr = eff_hole_mm(0.95f * std::min(hx, hy));
            if (hr > 0.02f) {
                has_hole = true;
                hole_r = std::max(0.05f, hr);
                hole_h = fz * 1.15f;
            }
        }
    } else if (node.type == "coin") {
        R_prim = R_world;
        ptype = sdf_engine::PrimitiveType::Coin;
        params[0] = std::max(0.05f, 0.5f * (hx + hy));
        params[1] = std::max(0.05f, fz);
    } else if (node.type == "stretched_cylinder") {
        R_prim = R_world;
        ptype = sdf_engine::PrimitiveType::StretchedCylinder;
        params[0] = std::max(0.1f, fx);
        params[1] = std::max(0.05f, hy);
        params[2] = std::max(0.05f, fz);
    } else if (node.type == "link") {
        R_prim = R_world;
        ptype = sdf_engine::PrimitiveType::Link;
        const float tube_r = std::clamp(hz, 0.05f, std::max(0.05f, std::min(hx, hy) * 0.85f));
        const float bend_r = std::max(0.05f, hx - tube_r);
        const float half_str = std::max(0.0f, hy - (bend_r + tube_r));
        params[0] = half_str;
        params[1] = bend_r;
        params[2] = tube_r;
    } else if (node.type == "bicapsule") {
        R_prim = R_world;
        ptype = sdf_engine::PrimitiveType::Bicapsule;
        const float ra = std::clamp(0.5f * (hx + hy), 0.05f, 512.0f);
        const float taper = node.has_cone_pct ? std::clamp(node.cone_pct, 0.0f, 0.9f) : 0.45f;
        const float rb = std::clamp(ra * (1.0f - taper), 0.03f, 512.0f);
        const float span = std::max(0.05f, fz - (ra + rb));
        params[0] = ra;
        params[1] = rb;
        params[2] = span;
        pos_world[0] -= R_world.cols[2][0] * (0.5 * span);
        pos_world[1] -= R_world.cols[2][1] * (0.5 * span);
        pos_world[2] -= R_world.cols[2][2] * (0.5 * span);
    } else if (node.type == "round_cone") {
        R_prim = R_world;
        ptype = sdf_engine::PrimitiveType::RoundCone;
        const float ra = std::clamp(0.5f * (hx + hy), 0.05f, 512.0f);
        const float taper = node.has_cone_pct ? std::clamp(node.cone_pct, 0.0f, 0.9f) : 0.55f;
        const float rb = std::clamp(ra * (1.0f - taper), 0.03f, 512.0f);
        const float half_seg = std::max(0.02f, hz - 0.5f * (ra + rb));
        params[0] = 0.0f; params[1] = 0.0f; params[2] = -half_seg;
        params[3] = 0.0f; params[4] = 0.0f; params[5] = half_seg;
        params[6] = ra;   params[7] = rb;
    } else if (node.type == "cone") {
        R_prim = mat3_mul(R_world, mat3_eng_y_to_mcsg_z());
        ptype = sdf_engine::PrimitiveType::Cone;
        const float r_cone = std::clamp(0.5f * (hx + hy), 0.05f, 512.0f);
        const float h_cone = std::max(0.1f, fz);
        params[0] = r_cone;
        params[1] = h_cone;
        pos_world[0] -= R_world.cols[2][0] * (0.5 * h_cone);
        pos_world[1] -= R_world.cols[2][1] * (0.5 * h_cone);
        pos_world[2] -= R_world.cols[2][2] * (0.5 * h_cone);
    } else if (node.type == "bpoly") {
        const auto cb = build_bpoly_contour(node, S_obj[0], S_obj[1], sweep_mode == 1u);
        const float min_h = std::min({0.5f * cb.bbox_w, 0.5f * cb.bbox_h, hz});
        const float rounding = (node.has_bevel || node.has_bevel_pct)
            ? eff_bevel_mm(0.85f * min_h)
            : eff_round_mm(0.85f * min_h);
        const float cone_val = eff_cone_val(std::max(0.05f, 0.5f * std::min(cb.bbox_w, cb.bbox_h)));
        if (!emit_contour2d(cb, rounding, cone_val, true, true)) {
            ptype = sdf_engine::PrimitiveType::RoundedBox;
            params[0] = fx;
            params[1] = fy;
            params[2] = fz;
            params[3] = std::clamp(0.25f * std::min({hx, hy, hz}), 0.01f, 0.85f * std::min({hx, hy, hz}));
        }
    } else if (node.type == "chr" || node.type == "svg" || node.type == "circle") {
        const float min_h = std::min({hx, hy, hz});
        const float cone_val = eff_cone_val(std::min(hx, hy));
        const float rounding = (node.has_bevel || node.has_bevel_pct)
            ? eff_bevel_mm(0.85f * min_h)
            : eff_round_mm(0.85f * min_h);
        ContourBuildResult cb;
        if (node.type == "chr") cb = build_chr_contour(node, hx, hy);
        else if (node.type == "svg") cb = build_svg_contour(node, hx, hy);
        else cb = build_circle_contour(node, hx, hy);
        if (!emit_contour2d(cb, rounding, cone_val, true, true)) {
            ptype = sdf_engine::PrimitiveType::RoundedBox;
            params[0] = fx;
            params[1] = fy;
            params[2] = fz;
            params[3] = std::clamp(0.25f * min_h, 0.01f, 0.85f * min_h);
        }
    } else if (node.type == "gear") {
        R_prim = R_world;
        ptype = sdf_engine::PrimitiveType::Gear;
        const auto& gp = node.gear;
        const float mean_xy = 0.5f * (static_cast<float>(std::abs(S_obj[0])) + static_cast<float>(std::abs(S_obj[1])));
        const float scale_z = static_cast<float>(std::abs(S_obj[2]));
        const float rp = std::max(0.2f, gp.pitch_radius_mm * mean_xy);
        const float thick = std::max(0.2f, gp.thickness_mm * scale_z);
        const float tooth_h = std::max(0.08f, gp.tooth_height_mm * mean_xy);
        const float pa_rad = std::clamp(gp.pressure_angle_deg, 5.0f, 38.0f) * 0.0174532925f;
        const float bev = std::clamp(gp.bevel_mm * std::min(mean_xy, scale_z), 0.0f, 0.42f * std::min(thick, tooth_h));
        const float helix_rad = std::clamp(gp.helix_angle_deg, -45.0f, 45.0f) * 0.0174532925f;
        const float tan_hlx = std::tan(helix_rad);
        const float helix_k = (gp.kind == GearKind::Rack) ? tan_hlx : (tan_hlx / std::max(rp, 0.2f));
        const float aux_r = std::max(0.0f, gp.bore_radius_mm * mean_xy);
        const uint32_t N = std::clamp<uint32_t>(gp.teeth, 4u, 96u);
        const uint32_t kind_u = static_cast<uint32_t>(gp.kind) & 3u;
        const uint32_t prof_u = static_cast<uint32_t>(gp.profile) & 1u;
        const uint32_t tr_q = static_cast<uint32_t>(std::clamp<int>(static_cast<int>(std::lround(gp.tooth_round_norm * 63.0f)), 0, 63));
        const uint32_t ar_q = static_cast<uint32_t>(std::clamp<int>(
            static_cast<int>(std::lround(((std::clamp(gp.add_ratio, 0.15f, 0.85f) - 0.15f) / 0.70f) * 63.0f)), 1, 63));
        const uint32_t packed_bits = N | (kind_u << 7u) | (prof_u << 9u) | (tr_q << 10u) | (ar_q << 16u);
        params[0] = rp;
        params[1] = thick;
        params[2] = tooth_h;
        params[3] = pa_rad;
        params[4] = bev;
        params[5] = helix_k;
        params[6] = aux_r;
        params[7] = static_cast<float>(packed_bits);

        if (gp.kind != GearKind::Rack) {
            const Mat3 R_cyl = mat3_mul(R_world, mat3_eng_y_to_mcsg_z());
            const float hub_t = gp.has_hub ? std::max(thick, gp.hub_thickness_mm * scale_z) : thick;
            if (gp.has_hub && gp.hub_radius_mm > 0.1f && gp.hub_thickness_mm > 0.1f) {
                sdf_engine::EditMaterial hmat = op_mat;
                if (gp.hub_material >= 0 && static_cast<size_t>(gp.hub_material) < doc.materials.size()) {
                    const auto& md = doc.materials[static_cast<size_t>(gp.hub_material)];
                    hmat.rough = md.rough; hmat.metal = md.metal; hmat.emit = md.emit; hmat.ior = md.ior;
                    hmat.material_id = static_cast<uint16_t>(gp.hub_material); hmat.has_pbr = true;
                }
                const float hr_w = std::max(0.15f, gp.hub_radius_mm * mean_xy);
                const float hbev = std::clamp(bev, 0.0f, 0.4f * std::min(hr_w, 0.5f * hub_t));
                ExtraPrimEdit hub{};
                hub.type = sdf_engine::PrimitiveType::RoundedCylinder;
                hub.op = sdf_engine::Operation::Union;
                hub.R = R_cyl;
                hub.pos = pos_world;
                hub.params[0] = hr_w;
                hub.params[1] = hub_t;
                hub.params[2] = hbev;
                hub.mat = hmat;
                extra_prim_edits.push_back(hub);
                if (gp.kind != GearKind::InternalRing && aux_r > 0.05f) {
                    has_hole = true;
                    hole_r = aux_r;
                    hole_h = hub_t * 1.15f;
                }
            }
            if (gp.has_web_recess && gp.kind != GearKind::InternalRing) {
                const float win = gp.web_inner_r_mm * mean_xy;
                const float wout = gp.web_outer_r_mm * mean_xy;
                const float wd = std::clamp(gp.web_depth_mm * scale_z, 0.04f, 0.42f * thick);
                if (wout > win + 0.15f) {
                    const float half_w = 0.5f * (wout - win);
                    const float r_mid = 0.5f * (wout + win);
                    const float wrnd = std::clamp(0.25f * std::min(half_w, wd), 0.01f, 0.45f * std::min(half_w, wd));
                    for (int sgn : {-1, 1}) {
                        ExtraPrimEdit web{};
                        web.type = sdf_engine::PrimitiveType::ProfileSweep;
                        web.op = sdf_engine::Operation::Difference;
                        web.R = R_world;
                        web.pos = v3d_add(pos_world, v3d_mul(R_world.cols[2], double(sgn) * 0.5 * double(thick)));
                        web.params[0] = half_w;
                        web.params[1] = wd;
                        web.params[2] = r_mid;
                        web.params[4] = wrnd;
                        web.params[7] = 2.0f;
                        web.mat = op_mat;
                        extra_prim_edits.push_back(web);
                    }
                }
            }
            if (gp.lighten_holes >= 2u && gp.lighten_hole_r_mm > 0.05f && gp.kind != GearKind::InternalRing) {
                const uint32_t lh_n = std::clamp<uint32_t>(gp.lighten_holes, 2u, 12u);
                const float lh_r = std::max(0.08f, gp.lighten_hole_r_mm * mean_xy);
                const float r_ring = gp.has_web_recess
                    ? 0.5f * (gp.web_inner_r_mm + gp.web_outer_r_mm) * mean_xy
                    : 0.5f * ((gp.has_hub ? gp.hub_radius_mm * mean_xy : aux_r) + std::max(aux_r + 0.5f, rp - 0.55f * tooth_h));
                for (uint32_t hi = 0; hi < lh_n; ++hi) {
                    const double ang = double(hi) * (6.28318530717958647692 / double(lh_n));
                    const Vec3d off = v3d_add(v3d_mul(R_world.cols[0], r_ring * std::cos(ang)),
                                              v3d_mul(R_world.cols[1], r_ring * std::sin(ang)));
                    ExtraPrimEdit hole{};
                    hole.type = sdf_engine::PrimitiveType::Cylinder;
                    hole.op = sdf_engine::Operation::Difference;
                    hole.R = R_cyl;
                    hole.pos = v3d_add(pos_world, off);
                    hole.params[0] = lh_r;
                    hole.params[1] = thick * 1.20f;
                    hole.mat = op_mat;
                    extra_prim_edits.push_back(hole);
                }
            }
            if (gp.kind != GearKind::InternalRing && aux_r > 0.05f &&
                gp.keyway_width_mm > 0.05f && gp.keyway_depth_mm > 0.05f) {
                const float kw_w = std::max(0.08f, gp.keyway_width_mm * mean_xy);
                const float kw_d = std::max(0.08f, gp.keyway_depth_mm * mean_xy);
                ExtraPrimEdit kw{};
                kw.type = sdf_engine::PrimitiveType::Box;
                kw.op = sdf_engine::Operation::Difference;
                kw.R = R_world;
                kw.pos = v3d_add(pos_world, v3d_mul(R_world.cols[0], double(aux_r + 0.35f * kw_d)));
                kw.params[0] = 1.3f * kw_d;
                kw.params[1] = kw_w;
                kw.params[2] = hub_t * 1.18f;
                kw.mat = op_mat;
                extra_prim_edits.push_back(kw);
            }
        }
    } else {
        const float min_h = std::min({hx, hy, hz});
        const float rounding = std::clamp(0.35f * min_h, 0.01f, 0.85f * min_h);
        ptype = sdf_engine::PrimitiveType::RoundedBox;
        params[0] = fx;
        params[1] = fy;
        params[2] = fz;
        params[3] = rounding;
        if (mirror_copy_mask == 0u) {
            ++out.stats.approximated_shapes;
            out.diagnostics.push_back({DiagnosticKind::ApproximatedShape, obj.id, node.id,
                                       "Shape '" + node.type + "' approximated with oriented bounding hull (P5.4 target)"});
        }
    }

    const bool wants_clip = (node.has_half && (node.half_mask & 7u) != 0u);
    const bool wants_slice = node.slice_enabled;
    const bool wants_multi = (multi_prims.size() > 1u) || !extra_prim_edits.empty();
    const bool wants_local_wrap = wants_clip || has_hole || wants_slice || !extra_prim_edits.empty() ||
                                  (wants_multi && (engine_op != sdf_engine::Operation::Union || blend_mode != sdf_engine::BlendMode::None));
    if (wants_local_wrap && (cur_depth + 1u > 7u) && mirror_copy_mask == 0u) {
        ++out.stats.depth_limit_warnings;
        out.diagnostics.push_back({DiagnosticKind::DepthLimitExceeded, obj.id, node.id,
                                   "Group depth limit (8) reached; cannot isolate local clip/hole/slice"});
    }
    const bool need_clip = wants_clip && (cur_depth + 1u <= 7u);
    const bool need_slice = wants_slice && (cur_depth + 1u <= 7u);
    const bool need_local_wrap = wants_local_wrap && (cur_depth + 1u <= 7u);

    float shell_half_mm = 0.0f;
    if (node.shell_in_mm || (!node.has_shell_pct && node.has_shell_v)) {
        if (node.shell_v > 1e-4f) {
            const float min_h = std::min({hx, hy, hz});
            const float wall_mm = std::clamp(node.shell_v * mean_obj_s, 0.001f, 0.99f * min_h);
            shell_half_mm = 0.5f * wall_mm;
        }
    } else if (node.has_shell_pct && node.shell_pct > 1e-4f) {
        const float min_h = std::min({hx, hy, hz});
        const float wall_mm = std::clamp(node.shell_pct, 0.001f, 0.99f) * min_h;
        shell_half_mm = 0.5f * wall_mm;
    }

    auto push_edit = [&](sdf_engine::PrimitiveType et, sdf_engine::Operation eop, sdf_engine::BlendMode eb, float ek,
                         const sdf_engine::Transform& etr, const float eparams[8], const sdf_engine::EditMaterial& emat,
                         float shell_half = 0.0f) {
        const sdf_engine::Engine::EditID eid = next_edit_id++;
        auto we = make_world_edit(et, eop, eb, ek, etr, eparams, grp.id, emat);
        if (shell_half > 0.0f) {
            sdf_engine::set_edit_shell_half(we, shell_half);
        }
        append_compiled_edit(we, eid, obj.id, grp.id, node.id, mirror_copy_mask, out);
    };

    if (need_local_wrap) {
        sdf::BrickInstruction b{};
        b.kind = sdf::BrickInstructionKind::Begin;
        out.instructions.push_back(b);
        out.stats.max_depth = std::max(out.stats.max_depth, cur_depth + 1u);
    }

    if (!multi_prims.empty()) {
        for (size_t mi = 0; mi < multi_prims.size(); ++mi) {
            const auto& sp = multi_prims[mi];
            const sdf_engine::Transform tr_sp = make_engine_transform(sp.pos, sp.R);
            const sdf_engine::Operation sop = need_local_wrap
                                                  ? sdf_engine::Operation::Union
                                                  : ((mi == 0) ? engine_op : sdf_engine::Operation::Union);
            const sdf_engine::BlendMode sb = (need_local_wrap || mi > 0) ? sdf_engine::BlendMode::None : blend_mode;
            const float sk = (need_local_wrap || mi > 0) ? 0.0f : blend_k;
            push_edit(sdf_engine::PrimitiveType::TriQuadPrism, sop, sb, sk, tr_sp, sp.params, op_mat);
        }
    } else {
        const sdf_engine::Transform tr_prim = make_engine_transform(pos_world, R_prim);
        push_edit(ptype,
                  need_local_wrap ? sdf_engine::Operation::Union : engine_op,
                  need_local_wrap ? sdf_engine::BlendMode::None : blend_mode,
                  need_local_wrap ? 0.0f : blend_k,
                  tr_prim,
                  params,
                  op_mat,
                  shell_half_mm);
    }

    for (const auto& ep : extra_prim_edits) {
        push_edit(ep.type,
                  need_local_wrap ? ep.op : ((ep.op == sdf_engine::Operation::Union) ? engine_op : ep.op),
                  sdf_engine::BlendMode::None,
                  0.0f,
                  make_engine_transform(ep.pos, ep.R),
                  ep.params,
                  ep.mat);
    }

    if (has_hole) {
        float hparams[8]{hole_r, hole_h, 0, 0, 0, 0, 0, 0};
        const sdf_engine::Transform tr_hole = make_engine_transform(pos_world, mat3_mul(R_world, mat3_eng_y_to_mcsg_z()));
        push_edit(sdf_engine::PrimitiveType::Cylinder,
                  sdf_engine::Operation::Difference,
                  sdf_engine::BlendMode::None,
                  0.0f,
                  tr_hole,
                  hparams,
                  op_mat);
    }

    if (need_clip) {
        // Half-clip in local MagicaCSG coordinates leaves axes marked in half_mask (1=X,2=Y,4=Z) in <= 0.
        const float pad = 1.15f;
        const float cx_s = fx * pad;
        const float cy_s = fy * pad;
        const float cz_s = fz * pad;
        Vec3d clip_local_off{
            (node.half_mask & 1u) ? (-0.5 * cx_s) : 0.0,
            (node.half_mask & 2u) ? (-0.5 * cy_s) : 0.0,
            (node.half_mask & 4u) ? (-0.5 * cz_s) : 0.0,
        };
        const Vec3d clip_world_off = mat3_mul_vec(R_world, clip_local_off);
        const Vec3d clip_pos{
            pos_world[0] + clip_world_off[0],
            pos_world[1] + clip_world_off[1],
            pos_world[2] + clip_world_off[2],
        };
        const sdf_engine::Transform tr_clip = make_engine_transform(clip_pos, R_world);
        float cparams[8]{cx_s, cy_s, cz_s, 0, 0, 0, 0, 0};
        sdf_engine::EditMaterial clip_mat{};
        clip_mat.affect_color = false;
        push_edit(sdf_engine::PrimitiveType::Box,
                  sdf_engine::Operation::Intersect,
                  sdf_engine::BlendMode::None,
                  0.0f,
                  tr_clip,
                  cparams,
                  clip_mat);
    }

    if (need_slice) {
        Vec3d sn_doc{
            static_cast<double>(node.slice_normal[0]),
            static_cast<double>(node.slice_normal[1]),
            static_cast<double>(node.slice_normal[2]),
        };
        double sn_len = std::sqrt(sn_doc[0] * sn_doc[0] + sn_doc[1] * sn_doc[1] + sn_doc[2] * sn_doc[2]);
        if (sn_len < 1e-6) {
            sn_doc = {0.0, 0.0, 1.0};
            sn_len = 1.0;
        }
        sn_doc = {sn_doc[0] / sn_len, sn_doc[1] / sn_len, sn_doc[2] / sn_len};
        double eff_off = static_cast<double>(node.slice_offset);
        if (node.slice_flip) {
            sn_doc = {-sn_doc[0], -sn_doc[1], -sn_doc[2]};
            eff_off = -eff_off;
        }

        Vec3d p_grp{sn_doc[0] * eff_off, sn_doc[1] * eff_off, sn_doc[2] * eff_off};
        Vec3d p_obj{S_obj[0] * p_grp[0], S_obj[1] * p_grp[1], S_obj[2] * p_grp[2]};
        Vec3d p_w = mat3_mul_vec(R_obj, p_obj);
        p_w[0] += T_obj[0]; p_w[1] += T_obj[1]; p_w[2] += T_obj[2];

        const Vec3d n_obj{
            sn_doc[0] / ((std::abs(S_obj[0]) > 1e-6) ? S_obj[0] : 1.0),
            sn_doc[1] / ((std::abs(S_obj[1]) > 1e-6) ? S_obj[1] : 1.0),
            sn_doc[2] / ((std::abs(S_obj[2]) > 1e-6) ? S_obj[2] : 1.0),
        };
        Vec3d n_w = mat3_mul_vec(R_obj, n_obj);
        if (convert_zup_to_yup) {
            const Mat3 z2y = mat3_zup_to_yup();
            p_w = mat3_mul_vec(z2y, p_w);
            n_w = mat3_mul_vec(z2y, n_w);
        }
        const double n_len0 = std::sqrt(n_w[0] * n_w[0] + n_w[1] * n_w[1] + n_w[2] * n_w[2]);
        if (n_len0 > 1e-6) n_w = {n_w[0] / n_len0, n_w[1] / n_len0, n_w[2] / n_len0};

        const Vec3d ref = (std::abs(n_w[2]) < 0.9) ? Vec3d{0.0, 0.0, 1.0} : Vec3d{1.0, 0.0, 0.0};
        Vec3d u{
            ref[1] * n_w[2] - ref[2] * n_w[1],
            ref[2] * n_w[0] - ref[0] * n_w[2],
            ref[0] * n_w[1] - ref[1] * n_w[0],
        };
        const double ul = std::max(1e-8, std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]));
        u = {u[0] / ul, u[1] / ul, u[2] / ul};
        const Vec3d v{
            n_w[1] * u[2] - n_w[2] * u[1],
            n_w[2] * u[0] - n_w[0] * u[2],
            n_w[0] * u[1] - n_w[1] * u[0],
        };
        Mat3 R_slice{};
        R_slice.cols[0] = u;
        R_slice.cols[1] = v;
        R_slice.cols[2] = n_w;

        if (rig_xforms && !eff_bone.empty()) {
            p_w = rig_xforms->apply_point(eff_bone, p_w);
            R_slice.cols = rig_xforms->apply_rot_col_major(eff_bone, R_slice.cols);
            n_w = R_slice.cols[2];
        }

        const double dx_pc = p_w[0] - pos_world[0];
        const double dy_pc = p_w[1] - pos_world[1];
        const double dz_pc = p_w[2] - pos_world[2];
        const float dist_pc = static_cast<float>(std::sqrt(dx_pc * dx_pc + dy_pc * dy_pc + dz_pc * dz_pc));
        const float diag_half = 0.5f * std::sqrt(fx * fx + fy * fy + fz * fz) + std::max(0.0f, blend_k) + 2.0f;
        const float depth_span = std::max(4.0f, dist_pc + diag_half);
        const float uv_span = 2.0f * depth_span;
        const Vec3d box_center{
            p_w[0] - n_w[0] * (0.5 * depth_span),
            p_w[1] - n_w[1] * (0.5 * depth_span),
            p_w[2] - n_w[2] * (0.5 * depth_span),
        };
        const sdf_engine::Transform tr_slice = make_engine_transform(box_center, R_slice);
        float sparams[8]{uv_span, uv_span, depth_span, 0, 0, 0, 0, 0};
        push_edit(sdf_engine::PrimitiveType::Box,
                  sdf_engine::Operation::Intersect,
                  sdf_engine::BlendMode::None,
                  0.0f,
                  tr_slice,
                  sparams,
                  op_mat);
    }

    if (need_local_wrap) {
        sdf::BrickInstruction e{};
        e.kind = sdf::BrickInstructionKind::End;
        e.op = engine_op;
        e.blend = blend_mode;
        e.k = blend_k;
        out.instructions.push_back(e);
        ++out.stats.emitted_groups;
    }
}

void emit_op_recursive(const SceneDocument& doc,
                       const rig::RigTransformTable* rig_xforms,
                       const CsgOpNode& node,
                       const ObjectNode& obj,
                       const GroupDef& grp,
                       bool convert_zup_to_yup,
                       bool has_enclosing_group,
                       uint32_t cur_depth,
                       uint32_t& next_edit_id,
                       const CompileOptions& opts,
                       CompiledStudioScene& out,
                       std::unordered_map<uint64_t, std::vector<uint32_t>>& contour_dedup) {
    if (out.world_edits.size() >= opts.max_compiled_edits || out.stats.emitted_groups >= opts.max_compiled_groups) {
        return;
    }

    if (node.has_array && node.array.is_active() && node.type != "paint" && node.mode != "paint") {
        std::string arr_diag;
        const auto xforms = generate_array_op_transforms(doc, obj.id, node.id, node.transform, node.array, &arr_diag);
        if (!arr_diag.empty()) {
            ++out.stats.array_warnings;
            const DiagnosticKind dk = (arr_diag.find("Path Array") != std::string::npos)
                ? DiagnosticKind::ArrayCycleOrInvalidPath
                : DiagnosticKind::ArrayLimitClamped;
            out.diagnostics.push_back({dk, obj.id, node.id, arr_diag});
        }
        if (xforms.size() > 1u) {
            const bool arr_has_blend =
                (node.array.blend_k_mm > 1e-4f) || (node.array.blend_op != ArrayBlendOp::Union);
            const bool op_needs_wrap =
                has_enclosing_group &&
                (node.mode == "sub" || node.mode == "intersect" || node.mode == "inset" ||
                 node.mode == "rep" || node.mode == "replace" ||
                 (node.has_blend && node.blend > 1e-4f));
            const bool wants_wrap = arr_has_blend || op_needs_wrap;
            const bool wrap_arr = wants_wrap && (cur_depth + 1u <= 7u);
            if (wants_wrap && !wrap_arr) {
                ++out.stats.depth_limit_warnings;
                out.diagnostics.push_back({DiagnosticKind::DepthLimitExceeded, obj.id, node.id,
                                           "CSG op array exceeded max group depth 8; flattening"});
            }
            if (wrap_arr) {
                sdf::BrickInstruction b{};
                b.kind = sdf::BrickInstructionKind::Begin;
                out.instructions.push_back(b);
                out.stats.max_depth = std::max(out.stats.max_depth, cur_depth + 1u);
            }

            const float arr_k = std::clamp(node.array.blend_k_mm, 0.0f, 64.0f);
            for (size_t ai = 0; ai < xforms.size(); ++ai) {
                if (out.world_edits.size() >= opts.max_compiled_edits ||
                    out.stats.emitted_groups >= opts.max_compiled_groups) {
                    ++out.stats.array_warnings;
                    out.diagnostics.push_back({DiagnosticKind::ArrayLimitClamped, obj.id, node.id,
                                               "Scene edit/group cap reached during CSG op array"});
                    break;
                }
                CsgOpNode copy = node;
                copy.has_array = false;
                copy.array = {};
                copy.transform = xforms[ai];
                if (wrap_arr) {
                    const bool is_sub = (ai > 0u) &&
                        (node.array.blend_op == ArrayBlendOp::Subtract || node.array.blend_op == ArrayBlendOp::SmoothSubtract);
                    copy.mode = is_sub ? "sub" : "";
                    if (ai > 0u && arr_k > 1e-4f) {
                        copy.has_blend = true;
                        copy.blend = arr_k;
                        copy.blend_chamfer = (node.array.blend_op == ArrayBlendOp::ChamferUnion);
                        copy.blend_style = copy.blend_chamfer ? 1u : 0u;
                    } else {
                        copy.has_blend = false;
                        copy.blend = 0.0f;
                        copy.blend_chamfer = false;
                        copy.blend_style = 0u;
                    }
                }
                const size_t pm_start = out.pick_map.size();
                emit_op_recursive(doc, rig_xforms, copy, obj, grp, convert_zup_to_yup,
                                  has_enclosing_group || wrap_arr,
                                  cur_depth + (wrap_arr ? 1u : 0u),
                                  next_edit_id, opts, out, contour_dedup);
                for (size_t pj = pm_start; pj < out.pick_map.size(); ++pj) {
                    out.pick_map[pj].array_index = static_cast<uint32_t>(ai);
                    out.pick_map[pj].array_from_object = false;
                }
            }

            if (wrap_arr) {
                sdf::BrickInstruction e{};
                e.kind = sdf::BrickInstructionKind::End;
                if (node.mode == "sub") e.op = sdf_engine::Operation::Difference;
                else if (node.mode == "intersect") e.op = sdf_engine::Operation::Intersect;
                else if (node.mode == "inset") e.op = sdf_engine::Operation::Inset;
                else if (node.mode == "rep" || node.mode == "replace") e.op = sdf_engine::Operation::Replace;
                else e.op = sdf_engine::Operation::Union;
                const float wk = (node.has_blend && node.blend > 0.0f) ? std::clamp(node.blend, 0.0f, 64.0f) : 0.0f;
                if (wk > 1e-4f) {
                    if (node.blend_style == 2u) e.blend = sdf_engine::BlendMode::InvertedRound;
                    else if (node.blend_chamfer || node.blend_style == 1u) e.blend = sdf_engine::BlendMode::Chamfer;
                    else e.blend = sdf_engine::BlendMode::Smooth;
                } else {
                    e.blend = sdf_engine::BlendMode::None;
                }
                e.k = wk;
                out.instructions.push_back(e);
                ++out.stats.emitted_groups;
            }
            return;
        }
    }

    if (node.type == "group") {
        if (node.children.empty()) {
            return;
        }
        // Recursive traversal of children belonging to nested MagicaCSG group.
        // Coordinates of child ops in .mcsg are already expressed in the csg[] group frame.
        const bool wants_wrap = has_enclosing_group &&
                                (node.mode == "sub" || node.mode == "intersect" || node.mode == "inset" ||
                                 node.mode == "rep" || node.mode == "replace" ||
                                 (node.has_blend && node.blend > 0.0f));
        const bool wrap_nested = wants_wrap && (cur_depth + 1u <= 7u);
        if (wants_wrap && !wrap_nested) {
            ++out.stats.depth_limit_warnings;
            out.diagnostics.push_back({DiagnosticKind::DepthLimitExceeded, obj.id, node.id,
                                       "Nested group depth limit (8) reached; cannot wrap group"});
        }
        if (wrap_nested) {
            sdf::BrickInstruction b{};
            b.kind = sdf::BrickInstructionKind::Begin;
            out.instructions.push_back(b);
        }
        for (const auto& ch : node.children) {
            emit_op_recursive(doc, rig_xforms, ch, obj, grp, convert_zup_to_yup,
                              has_enclosing_group || wrap_nested,
                              cur_depth + (wrap_nested ? 1u : 0u),
                              next_edit_id, opts, out, contour_dedup);
        }
        if (wrap_nested) {
            sdf::BrickInstruction e{};
            e.kind = sdf::BrickInstructionKind::End;
            if (node.mode == "sub") e.op = sdf_engine::Operation::Difference;
            else if (node.mode == "intersect") e.op = sdf_engine::Operation::Intersect;
            else if (node.mode == "inset") e.op = sdf_engine::Operation::Inset;
            else if (node.mode == "rep" || node.mode == "replace") e.op = sdf_engine::Operation::Replace;
            else e.op = sdf_engine::Operation::Union;
            const float wk = (node.has_blend && node.blend > 0.0f) ? std::clamp(node.blend, 0.0f, 64.0f) : 0.0f;
            if (wk > 1e-4f) {
                if (node.blend_style == 2u) e.blend = sdf_engine::BlendMode::InvertedRound;
                else if (node.blend_chamfer || node.blend_style == 1u) e.blend = sdf_engine::BlendMode::Chamfer;
                else e.blend = sdf_engine::BlendMode::Smooth;
            } else {
                e.blend = sdf_engine::BlendMode::None;
            }
            e.k = wk;
            out.instructions.push_back(e);
            ++out.stats.emitted_groups;
            out.stats.max_depth = std::max(out.stats.max_depth, cur_depth + 1u);
        }
        return;
    }

    ++out.stats.compiled_ops;
    const uint8_t req_mask = node.has_m_flag ? static_cast<uint8_t>(node.m_flag & 7) : 0u;
    uint8_t act_mask = 0u;
    uint32_t mirror_copies = 1u;
    for (int a = 0; a < 3; ++a) {
        if ((req_mask & (1u << a)) != 0u && !is_axis_self_symmetric(node, a)) {
            act_mask |= static_cast<uint8_t>(1u << a);
            mirror_copies *= 2u;
        }
    }

    const uint8_t req_lm = node.has_lm ? static_cast<uint8_t>(node.lm_mask & 7u) : 0u;
    uint8_t act_lm = 0u;
    uint32_t lm_copies = 1u;
    for (int a = 0; a < 3; ++a) {
        if ((req_lm & (1u << a)) != 0u && !is_local_axis_self_symmetric(node, a)) {
            act_lm |= static_cast<uint8_t>(1u << a);
            lm_copies *= 2u;
        }
    }

    constexpr uint32_t kMaxKaleidoscopeN = 16u;
    constexpr uint32_t kMaxTotalCopies = 32u;
    if (node.k_count > kMaxKaleidoscopeN) {
        ++out.stats.kaleidoscope_cap_warnings;
        out.diagnostics.push_back({DiagnosticKind::KaleidoscopeCopyCap, obj.id, node.id,
                                   "Kaleidoscope count clamped to max 16 sectors"});
    }
    const uint32_t k_cnt = std::clamp(node.k_count, 1u, kMaxKaleidoscopeN);
    const uint32_t refl_cnt = node.k_dihedral ? 2u : 1u;
    const uint32_t total_expected = mirror_copies * lm_copies * k_cnt * refl_cnt;
    if (total_expected > kMaxTotalCopies) {
        ++out.stats.kaleidoscope_cap_warnings;
        out.diagnostics.push_back({DiagnosticKind::KaleidoscopeCopyCap, obj.id, node.id,
                                   "Kaleidoscope + Mirror exceeded 32-copy limit; truncated safely"});
    }

    const uint32_t ax = node.k_axis % 3u;
    const uint32_t u_ax = (ax + 1u) % 3u;
    const uint32_t v_ax = (ax + 2u) % 3u;

    uint32_t emitted_copies = 0u;
    for (uint8_t mm = 0u; mm < 8u && emitted_copies < kMaxTotalCopies; ++mm) {
        if ((mm & ~act_mask) != 0u) continue;
        for (uint8_t lmm = 0u; lmm < 8u && emitted_copies < kMaxTotalCopies; ++lmm) {
            if ((lmm & ~act_lm) != 0u) continue;
            for (uint32_t ki = 0u; ki < k_cnt && emitted_copies < kMaxTotalCopies; ++ki) {
                const double theta = (2.0 * 3.14159265358979323846 * double(ki)) / double(k_cnt);
                const double ct = std::cos(theta);
                const double st = std::sin(theta);

                Mat3 rot_k{};
                rot_k.cols[u_ax][u_ax] = ct;
                rot_k.cols[u_ax][v_ax] = st;
                rot_k.cols[v_ax][u_ax] = -st;
                rot_k.cols[v_ax][v_ax] = ct;

                for (uint32_t rf = 0u; rf < refl_cnt && emitted_copies < kMaxTotalCopies; ++rf) {
                    Mat3 radial_rot = rot_k;
                    if (rf != 0u) {
                        // Dihedral mirror across sector plane perpendicular to v_ax before rotating by theta
                        Mat3 refl_m{};
                        refl_m.cols[v_ax][v_ax] = -1.0;
                        radial_rot = mat3_mul(rot_k, refl_m);
                    }
                    const bool is_ident = (ki == 0u && rf == 0u);
                    emit_single_op_instance(doc, rig_xforms, node, obj, grp, convert_zup_to_yup,
                                            mm, lmm, radial_rot, is_ident, cur_depth, next_edit_id, opts, out, contour_dedup);
                    ++emitted_copies;
                }
            }
        }
    }
}

} // namespace

const PickMapping* CompiledStudioScene::find_pick(sdf_engine::Engine::EditID id) const noexcept {
    if (id == 0 || pick_map.empty()) return nullptr;
    auto it = std::lower_bound(
        pick_map.begin(), pick_map.end(), id,
        [](const PickMapping& pm, sdf_engine::Engine::EditID target) { return pm.gpu_edit_id < target; });
    if (it != pick_map.end() && it->gpu_edit_id == id) return &(*it);
    for (const auto& pm : pick_map) {
        if (pm.gpu_edit_id == id) return &pm;
    }
    return nullptr;
}

CompiledStudioScene compile_document(const SceneDocument& doc, const CompileOptions& opts) {
    CompiledStudioScene out;
    std::unordered_map<uint64_t, std::vector<uint32_t>> contour_dedup;
    out.materials.reserve(doc.materials.size());
    for (const auto& md : doc.materials) {
        sdf_engine::MaterialShaderDesc sd{};
        sd.shader_type = static_cast<sdf_engine::MaterialShaderType>(std::min<uint32_t>(md.shader_type, 7u));
        sd.proc_mode = static_cast<sdf_engine::MaterialProcMode>(std::min<uint32_t>(md.proc_mode, 6u));
        sd.flags = md.flags;
        sd.ior = md.ior;
        sd.roughness = md.rough;
        sd.metallic = md.metal;
        sd.emission = md.emit;
        sd.coat_weight = md.coat_weight;
        sd.coat_roughness = md.coat_rough;
        sd.sss_radius = md.sss_radius;
        sd.proc_scale = md.proc_scale;
        sd.proc_strength = md.proc_strength;
        sd.proc_detail = md.proc_detail;
        sd.bump_strength = md.bump_strength;
        sd.edge_wear = md.edge_wear;
        sd.cavity_strength = md.cavity_strength;
        sd.secondary_rgb = md.secondary_rgb;
        sd.sec_rough_delta = md.sec_rough_delta;
        sd.tint_rgb = md.tint_rgb;
        sd.spec_tint = md.spec_tint;
        sd.proc_offset = md.proc_offset;
        sd.proc_warp = md.proc_warp;
        sd.albedo_rgb = md.albedo_rgb;
        sd.albedo_override = md.albedo_override;
        out.materials.push_back(sd);
    }

    const std::optional<rig::RigTransformTable> rig_xforms =
        doc.has_rig ? std::optional<rig::RigTransformTable>(rig::compute_rig_deltas(doc.rig))
                    : std::nullopt;
    const rig::RigTransformTable* rig_ptr = rig_xforms ? &(*rig_xforms) : nullptr;

    std::unordered_map<uint32_t, const GroupDef*> cid_to_group;
    cid_to_group.reserve(doc.groups.size());
    for (const auto& g : doc.groups) {
        cid_to_group[g.cid] = &g;
    }

    const ObjectHierarchyTable hierarchy = resolve_object_hierarchy(doc);

    uint32_t next_edit_id = 1u;
    for (size_t oi = 0; oi < doc.objects.size(); ++oi) {
        const auto& obj = doc.objects[oi];
        const ResolvedObjectInfo& rinfo = hierarchy[oi];
        if (rinfo.had_nonuniform_parent_warning) {
            out.diagnostics.push_back({DiagnosticKind::NonUniformParentScale, obj.id, 0u,
                                       "Folder hierarchy normalized non-uniform scale to prevent shear"});
        }
        if (obj.is_folder()) {
            ++out.stats.compiled_folders;
            continue;
        }
        if (!rinfo.eff_visible) continue;
        if (out.world_edits.size() >= opts.max_compiled_edits ||
            out.stats.emitted_groups >= opts.max_compiled_groups) {
            ++out.stats.array_warnings;
            out.diagnostics.push_back({DiagnosticKind::ArrayLimitClamped, obj.id, 0u,
                                       "Scene edit/group cap reached before compiling object"});
            break;
        }
        const auto git = cid_to_group.find(obj.cid);
        if (git == cid_to_group.end()) {
            out.diagnostics.push_back({DiagnosticKind::MissingGroupReference, obj.id, 0u,
                                       "Object references missing cid"});
            continue;
        }
        const GroupDef* grp = git->second;
        if (grp->ops.empty()) {
            ++out.stats.skipped_empty_objects;
            continue;
        }

        std::string obj_arr_diag;
        std::vector<TransformTrs> obj_xforms;
        if (obj.has_array && obj.array.is_active()) {
            obj_xforms = generate_array_object_transforms(doc, obj.id, &obj_arr_diag);
            if (!obj_arr_diag.empty()) {
                ++out.stats.array_warnings;
                const DiagnosticKind dk = (obj_arr_diag.find("Path Array") != std::string::npos)
                    ? DiagnosticKind::ArrayCycleOrInvalidPath
                    : DiagnosticKind::ArrayLimitClamped;
                out.diagnostics.push_back({dk, obj.id, 0u, obj_arr_diag});
            }
            if (rinfo.parent_id != 0u) {
                for (auto& xf : obj_xforms) {
                    xf = compose_transform_trs(rinfo.parent_world_trs, xf);
                }
            }
        }
        if (obj_xforms.empty()) {
            obj_xforms.push_back(rinfo.world_trs);
        }

        const bool wrap_obj_arr =
            (obj_xforms.size() > 1u) &&
            (obj.array.blend_k_mm > 1e-4f || obj.array.blend_op != ArrayBlendOp::Union);
        if (wrap_obj_arr) {
            sdf::BrickInstruction ba{};
            ba.kind = sdf::BrickInstructionKind::Begin;
            out.instructions.push_back(ba);
            out.stats.max_depth = std::max(out.stats.max_depth, 1u);
        }

        auto count_geom = [&](const auto& self_fn, const std::vector<CsgOpNode>& ops) -> uint32_t {
            uint32_t c = 0u;
            for (const auto& op : ops) {
                if (op.type == "group") c += self_fn(self_fn, op.children);
                else if (op.type != "paint" && op.mode != "paint") ++c;
            }
            return c;
        };
        const uint32_t geom_ops = count_geom(count_geom, grp->ops);

        const uint32_t base_depth = wrap_obj_arr ? 1u : 0u;
        const float obj_arr_k = wrap_obj_arr ? std::clamp(obj.array.blend_k_mm, 0.0f, 64.0f) : 0.0f;

        for (size_t ai = 0; ai < obj_xforms.size(); ++ai) {
            if (out.world_edits.size() >= opts.max_compiled_edits ||
                out.stats.emitted_groups >= opts.max_compiled_groups) {
                ++out.stats.array_warnings;
                out.diagnostics.push_back({DiagnosticKind::ArrayLimitClamped, obj.id, 0u,
                                           "Scene edit/group cap reached during Object array"});
                break;
            }

            ObjectNode inst_obj = obj;
            inst_obj.parent_id = 0u;
            inst_obj.has_array = false;
            inst_obj.array = {};
            inst_obj.transform = obj_xforms[ai];
            inst_obj.has_t = inst_obj.has_r = inst_obj.has_s = true;

            ++out.stats.compiled_objects;
            const bool wrap_obj = ((opts.wrap_each_object || (geom_ops > 1u)) && (geom_ops > 0u) || wrap_obj_arr) &&
                                  (base_depth + 1u <= 7u);
            const size_t pm_start = out.pick_map.size();
            if (wrap_obj) {
                sdf::BrickInstruction b{};
                b.kind = sdf::BrickInstructionKind::Begin;
                out.instructions.push_back(b);
                out.stats.max_depth = std::max(out.stats.max_depth, base_depth + 1u);
            }

            for (const auto& op : grp->ops) {
                emit_op_recursive(doc, rig_ptr, op, inst_obj, *grp, doc.z_up_coords,
                                  wrap_obj || wrap_obj_arr,
                                  base_depth + (wrap_obj ? 1u : 0u),
                                  next_edit_id, opts, out, contour_dedup);
            }

            if (wrap_obj) {
                sdf::BrickInstruction e{};
                e.kind = sdf::BrickInstructionKind::End;
                const bool is_sub = wrap_obj_arr && (ai > 0u) &&
                    (obj.array.blend_op == ArrayBlendOp::Subtract || obj.array.blend_op == ArrayBlendOp::SmoothSubtract);
                e.op = is_sub ? sdf_engine::Operation::Difference : sdf_engine::Operation::Union;
                if (wrap_obj_arr && ai > 0u && obj_arr_k > 1e-4f) {
                    e.blend = (obj.array.blend_op == ArrayBlendOp::ChamferUnion)
                        ? sdf_engine::BlendMode::Chamfer
                        : sdf_engine::BlendMode::Smooth;
                    e.k = obj_arr_k;
                } else {
                    e.blend = sdf_engine::BlendMode::None;
                    e.k = 0.0f;
                }
                out.instructions.push_back(e);
                ++out.stats.emitted_groups;
            }

            if (obj.has_array && obj.array.is_active()) {
                for (size_t pj = pm_start; pj < out.pick_map.size(); ++pj) {
                    if (out.pick_map[pj].array_index == 0u) {
                        out.pick_map[pj].array_index = static_cast<uint32_t>(ai);
                        out.pick_map[pj].array_from_object = true;
                    }
                }
            }
        }

        if (wrap_obj_arr) {
            sdf::BrickInstruction ea{};
            ea.kind = sdf::BrickInstructionKind::End;
            ea.op = sdf_engine::Operation::Union;
            ea.blend = sdf_engine::BlendMode::None;
            ea.k = 0.0f;
            out.instructions.push_back(ea);
            ++out.stats.emitted_groups;
        }
    }

    return out;
}

} // namespace sdf_studio::doc
