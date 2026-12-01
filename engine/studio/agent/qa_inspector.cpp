#include "qa_inspector.h"

#include "brick_program.h"
#include "sdf_bounds.h"
#include "sdf_cpu_api.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <queue>
#include <set>
#include <unordered_map>

namespace sdf_studio::agent {
namespace {

constexpr unsigned kMaxGroupDepth = 8u;
constexpr float kSeed = 1.0e20f;

std::array<float, 3> norm3(std::array<float, 3> v) noexcept {
    const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (l > 1e-8f && std::isfinite(l)) {
        return {v[0] / l, v[1] / l, v[2] / l};
    }
    return {0.0f, 1.0f, 0.0f};
}

float dist3(const std::array<float, 3>& a, const std::array<float, 3>& b) noexcept {
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    const float dz = a[2] - b[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

bool bounds_overlap_expanded(const sdf::Bounds3& a, const sdf::Bounds3& b, float pad) noexcept {
    for (int k = 0; k < 3; ++k) {
        if (a.upper[k] + pad < b.lower[k] || b.upper[k] + pad < a.lower[k]) return false;
    }
    return true;
}

float bounds_min_distance(const sdf::Bounds3& a, const sdf::Bounds3& b) noexcept {
    float s = 0.0f;
    for (int k = 0; k < 3; ++k) {
        float d = 0.0f;
        if (a.upper[k] < b.lower[k]) d = b.lower[k] - a.upper[k];
        else if (b.upper[k] < a.lower[k]) d = a.lower[k] - b.upper[k];
        s += d * d;
    }
    return std::sqrt(s);
}

bool point_in_expanded_bounds(const std::array<float, 3>& p, const sdf::Bounds3& b, float pad) noexcept {
    return p[0] >= b.lower[0] - pad && p[0] <= b.upper[0] + pad &&
           p[1] >= b.lower[1] - pad && p[1] <= b.upper[1] + pad &&
           p[2] >= b.lower[2] - pad && p[2] <= b.upper[2] + pad;
}

// Filters an instruction stream by per-edit keep predicate, automatically collapsing empty Begin..End blocks
// and excluding Operation::Replace recolor-only edits from geometric evaluation.
template <typename KeepFn>
std::vector<sdf::BrickInstruction> filter_instructions(
    std::span<const sdf_engine::Edit> edits,
    std::span<const sdf::BrickInstruction> src,
    KeepFn&& keep_edit) {
    struct Frame {
        std::vector<sdf::BrickInstruction> ops;
        bool has_edit = false;
    };
    std::vector<Frame> stack(1);
    for (const auto& ins : src) {
        switch (ins.kind) {
        case sdf::BrickInstructionKind::Begin:
            stack.emplace_back();
            break;
        case sdf::BrickInstructionKind::ResetToPositiveBand:
            stack.back().ops.push_back(ins);
            break;
        case sdf::BrickInstructionKind::Edit:
            if (ins.edit_index < edits.size() &&
                edits[ins.edit_index].op != sdf_engine::Operation::Replace &&
                keep_edit(ins.edit_index)) {
                stack.back().ops.push_back(ins);
                stack.back().has_edit = true;
            }
            break;
        case sdf::BrickInstructionKind::End:
            if (stack.size() > 1u) {
                Frame top = std::move(stack.back());
                stack.pop_back();
                if (top.has_edit) {
                    sdf::BrickInstruction b{};
                    b.kind = sdf::BrickInstructionKind::Begin;
                    stack.back().ops.push_back(b);
                    for (auto& ci : top.ops) stack.back().ops.push_back(std::move(ci));
                    stack.back().ops.push_back(ins);
                    stack.back().has_edit = true;
                }
            }
            break;
        }
    }
    return std::move(stack[0].ops);
}

// Evaluates compiled SDF stack without [-band, band] clamping. Assumes ScopedContourTable is bound.
float eval_raw_sdf(std::span<const sdf_engine::Edit> edits,
                   std::span<const sdf::BrickInstruction> instructions,
                   const std::array<float, 3>& pt,
                   uint32_t* out_best_edit_idx = nullptr) noexcept {
    if (instructions.empty()) return kSeed;
    std::array<float, kMaxGroupDepth + 1u> fields{};
    unsigned depth = 0u;
    fields[0] = kSeed;
    float best_abs = 1e30f;
    uint32_t best_ei = UINT32_MAX;
    const sdf::Vec3 p(pt[0], pt[1], pt[2]);

    for (const auto& ins : instructions) {
        switch (ins.kind) {
        case sdf::BrickInstructionKind::Begin:
            if (depth < kMaxGroupDepth) fields[++depth] = kSeed;
            break;
        case sdf::BrickInstructionKind::ResetToPositiveBand:
            if (depth > 0u) fields[depth] = kSeed;
            break;
        case sdf::BrickInstructionKind::Edit: {
            const auto& e = edits[ins.edit_index];
            const float op_d = sdf::eval_primitive_world_edit(e.type, p, e.transform, e.params, e._pad[2]);
            const float ad = std::abs(op_d);
            if (e.op == sdf_engine::Operation::Union && ad < best_abs) {
                best_abs = ad;
                best_ei = ins.edit_index;
            }
            fields[depth] = sdf::apply_operation(e.op, e.blend, fields[depth], op_d, e.blend_radius_k);
            break;
        }
        case sdf::BrickInstructionKind::End:
            if (depth > 0u) {
                const float operand = fields[depth--];
                fields[depth] = sdf::apply_operation(ins.op, ins.blend, fields[depth], operand, ins.k);
            }
            break;
        }
    }
    if (out_best_edit_idx && best_ei != UINT32_MAX) *out_best_edit_idx = best_ei;
    return fields[0];
}

std::array<float, 3> eval_raw_grad(std::span<const sdf_engine::Edit> edits,
                                   std::span<const sdf::BrickInstruction> instructions,
                                   const std::array<float, 3>& p,
                                   float eps = 0.05f) noexcept {
    const float fx1 = eval_raw_sdf(edits, instructions, {p[0] + eps, p[1], p[2]});
    const float fx0 = eval_raw_sdf(edits, instructions, {p[0] - eps, p[1], p[2]});
    const float fy1 = eval_raw_sdf(edits, instructions, {p[0], p[1] + eps, p[2]});
    const float fy0 = eval_raw_sdf(edits, instructions, {p[0], p[1] - eps, p[2]});
    const float fz1 = eval_raw_sdf(edits, instructions, {p[0], p[1], p[2] + eps});
    const float fz0 = eval_raw_sdf(edits, instructions, {p[0], p[1], p[2] - eps});
    return norm3({fx1 - fx0, fy1 - fy0, fz1 - fz0});
}

bool compute_instruction_union_bounds(std::span<const sdf_engine::Edit> edits,
                                      std::span<const sdf::BrickInstruction> insts,
                                      sdf::Bounds3& out_b) {
    bool any = false;
    for (const auto& ins : insts) {
        if (ins.kind != sdf::BrickInstructionKind::Edit) continue;
        const auto& e = edits[ins.edit_index];
        if (e.op == sdf_engine::Operation::Difference || e.op == sdf_engine::Operation::Replace) continue;
        try {
            const auto gb = sdf::primitive_bounds(e.type, e.transform, e.params);
            const auto b = sdf::conservative_influence_bounds(e, gb, 0.0f);
            if (!b) continue;
            if (!any) {
                out_b = *b;
                any = true;
            } else {
                for (int k = 0; k < 3; ++k) {
                    out_b.lower[k] = std::min(out_b.lower[k], b->lower[k]);
                    out_b.upper[k] = std::max(out_b.upper[k], b->upper[k]);
                }
            }
        } catch (...) {
        }
    }
    return any;
}

bool intersect_ray_bounds(const std::array<float, 3>& ro,
                          const std::array<float, 3>& rd,
                          const sdf::Bounds3& b,
                          float t_max,
                          float& out_tmin,
                          float& out_tmax) noexcept {
    float t0 = 0.0f;
    float t1 = t_max;
    for (int a = 0; a < 3; ++a) {
        if (std::abs(rd[a]) < 1e-8f) {
            if (ro[a] < b.lower[a] || ro[a] > b.upper[a]) return false;
        } else {
            const float inv = 1.0f / rd[a];
            float ta = (b.lower[a] - ro[a]) * inv;
            float tb = (b.upper[a] - ro[a]) * inv;
            if (ta > tb) std::swap(ta, tb);
            t0 = std::max(t0, ta);
            t1 = std::min(t1, tb);
            if (t0 > t1) return false;
        }
    }
    out_tmin = t0;
    out_tmax = t1;
    return true;
}

bool project_point_to_surface(std::span<const sdf_engine::Edit> edits,
                              std::span<const sdf::BrickInstruction> insts,
                              std::array<float, 3>& io_p,
                              float eps_tol = 0.03f,
                              int max_steps = 8) noexcept {
    for (int it = 0; it < max_steps; ++it) {
        const float d = eval_raw_sdf(edits, insts, io_p);
        if (!std::isfinite(d) || std::abs(d) > 1e6f) return false;
        if (std::abs(d) <= eps_tol) return true;
        const auto g = eval_raw_grad(edits, insts, io_p, 0.04f);
        io_p[0] -= d * g[0];
        io_p[1] -= d * g[1];
        io_p[2] -= d * g[2];
    }
    return std::abs(eval_raw_sdf(edits, insts, io_p)) <= std::max(0.25f, eps_tol * 4.0f);
}

std::vector<std::array<float, 3>> sample_surface_points(
    std::span<const sdf_engine::Edit> edits,
    std::span<const sdf::BrickInstruction> insts,
    const sdf::Bounds3& approx_bounds,
    uint32_t target_count) {
    std::vector<std::array<float, 3>> raw;
    if (insts.empty()) return raw;
    const float dx = std::max(0.5f, approx_bounds.upper[0] - approx_bounds.lower[0]);
    const float dy = std::max(0.5f, approx_bounds.upper[1] - approx_bounds.lower[1]);
    const float dz = std::max(0.5f, approx_bounds.upper[2] - approx_bounds.lower[2]);
    const float diag = std::sqrt(dx * dx + dy * dy + dz * dz);

    // 1. Topology-safe 3D sign-change grid + bisection (catches thin plates, cavities, sub cutouts)
    constexpr int kN = 12;
    const float pad = std::clamp(0.03f * diag, 0.25f, 3.0f);
    const std::array<float, 3> b0{approx_bounds.lower[0] - pad, approx_bounds.lower[1] - pad, approx_bounds.lower[2] - pad};
    const std::array<float, 3> b1{approx_bounds.upper[0] + pad, approx_bounds.upper[1] + pad, approx_bounds.upper[2] + pad};
    const float sx = (b1[0] - b0[0]) / float(kN);
    const float sy = (b1[1] - b0[1]) / float(kN);
    const float sz = (b1[2] - b0[2]) / float(kN);

    const int stride_y = kN + 1;
    const int stride_z = (kN + 1) * (kN + 1);
    std::vector<float> vals(size_t(stride_z) * size_t(kN + 1), kSeed);
    for (int iz = 0; iz <= kN; ++iz) {
        for (int iy = 0; iy <= kN; ++iy) {
            for (int ix = 0; ix <= kN; ++ix) {
                const std::array<float, 3> pt{b0[0] + sx * ix, b0[1] + sy * iy, b0[2] + sz * iz};
                vals[size_t(iz) * stride_z + size_t(iy) * stride_y + size_t(ix)] = eval_raw_sdf(edits, insts, pt);
            }
        }
    }

    auto push_bisected = [&](std::array<float, 3> pa, float fa, std::array<float, 3> pb, float fb) {
        if (!std::isfinite(fa) || !std::isfinite(fb) || std::abs(fa) > 1e5f || std::abs(fb) > 1e5f) return;
        if ((fa <= 0.0f && fb <= 0.0f) || (fa > 0.0f && fb > 0.0f)) return;
        for (int b = 0; b < 5; ++b) {
            const std::array<float, 3> pm{0.5f * (pa[0] + pb[0]), 0.5f * (pa[1] + pb[1]), 0.5f * (pa[2] + pb[2])};
            const float fm = eval_raw_sdf(edits, insts, pm);
            if ((fa <= 0.0f) == (fm <= 0.0f)) {
                pa = pm; fa = fm;
            } else {
                pb = pm; fb = fm;
            }
        }
        std::array<float, 3> pm{0.5f * (pa[0] + pb[0]), 0.5f * (pa[1] + pb[1]), 0.5f * (pa[2] + pb[2])};
        if (project_point_to_surface(edits, insts, pm, 0.05f, 3)) {
            raw.push_back(pm);
        }
    };

    for (int iz = 0; iz <= kN; ++iz) {
        for (int iy = 0; iy <= kN; ++iy) {
            for (int ix = 0; ix <= kN; ++ix) {
                const size_t idx0 = size_t(iz) * stride_z + size_t(iy) * stride_y + size_t(ix);
                const float f0 = vals[idx0];
                const std::array<float, 3> p0{b0[0] + sx * ix, b0[1] + sy * iy, b0[2] + sz * iz};
                if (ix < kN) {
                    const float f1 = vals[idx0 + 1];
                    if ((f0 <= 0.0f) != (f1 <= 0.0f)) push_bisected(p0, f0, {p0[0] + sx, p0[1], p0[2]}, f1);
                }
                if (iy < kN) {
                    const float f1 = vals[idx0 + stride_y];
                    if ((f0 <= 0.0f) != (f1 <= 0.0f)) push_bisected(p0, f0, {p0[0], p0[1] + sy, p0[2]}, f1);
                }
                if (iz < kN) {
                    const float f1 = vals[idx0 + stride_z];
                    if ((f0 <= 0.0f) != (f1 <= 0.0f)) push_bisected(p0, f0, {p0[0], p0[1], p0[2] + sz}, f1);
                }
            }
        }
    }

    // 2. Stratified inward Fibonacci rays around center (catches small cylinders/bolts missed by coarse grid)
    const std::array<float, 3> ctr{0.5f * (b0[0] + b1[0]), 0.5f * (b0[1] + b1[1]), 0.5f * (b0[2] + b1[2])};
    const float sph_r = 0.6f * diag + 2.0f;
    constexpr int kRays = 48;
    constexpr float kGolden = 2.399963229728653f;
    for (int ri = 0; ri < kRays; ++ri) {
        const float y = 1.0f - (2.0f * (float(ri) + 0.5f) / float(kRays));
        const float rr = std::sqrt(std::max(0.0f, 1.0f - y * y));
        const float phi = float(ri) * kGolden;
        const std::array<float, 3> dir{-std::cos(phi) * rr, -y, -std::sin(phi) * rr};
        std::array<float, 3> p{ctr[0] - dir[0] * sph_r, ctr[1] - dir[1] * sph_r, ctr[2] - dir[2] * sph_r};
        float t = 0.0f;
        const float t_end = 2.0f * sph_r;
        for (int st = 0; st < 40 && t < t_end; ++st) {
            const std::array<float, 3> cur{p[0] + dir[0] * t, p[1] + dir[1] * t, p[2] + dir[2] * t};
            const float d = eval_raw_sdf(edits, insts, cur);
            if (d <= 0.02f) {
                std::array<float, 3> hit = cur;
                if (project_point_to_surface(edits, insts, hit, 0.03f, 4)) raw.push_back(hit);
                break;
            }
            t += std::clamp(d * 0.8f, 0.15f, sph_r * 0.5f);
        }
    }

    // Also probe around individual additive edit centers if tiny sub-features exist
    for (const auto& ins : insts) {
        if (ins.kind != sdf::BrickInstructionKind::Edit) continue;
        const auto& e = edits[ins.edit_index];
        if (e.op == sdf_engine::Operation::Difference || e.op == sdf_engine::Operation::Replace) continue;
        try {
            const auto gb = sdf::primitive_bounds(e.type, e.transform, e.params);
            const auto eb = sdf::conservative_influence_bounds(e, gb, 0.0f);
            if (!eb) continue;
            const std::array<float, 3> ec{
                0.5f * (eb->lower[0] + eb->upper[0]),
                0.5f * (eb->lower[1] + eb->upper[1]),
                0.5f * (eb->lower[2] + eb->upper[2]),
            };
            const float er = std::max(0.5f, 0.5f * dist3(
                {eb->lower[0], eb->lower[1], eb->lower[2]},
                {eb->upper[0], eb->upper[1], eb->upper[2]}));
            static constexpr std::array<float, 3> kAxes[6]{
                {1,0,0}, {-1,0,0}, {0,1,0}, {0,-1,0}, {0,0,1}, {0,0,-1}
            };
            for (const auto& ax : kAxes) {
                std::array<float, 3> sp{ec[0] + ax[0] * er, ec[1] + ax[1] * er, ec[2] + ax[2] * er};
                if (project_point_to_surface(edits, insts, sp, 0.04f, 6) &&
                    std::abs(eval_raw_sdf(edits, insts, sp)) <= 0.15f) {
                    raw.push_back(sp);
                }
            }
        } catch (...) {
        }
    }

    if (raw.empty()) return raw;

    // Spatial hash thinning to well-distributed surface sample budget while preserving extremes!
    std::vector<std::array<float, 3>> out;
    out.reserve(target_count + 8u);
    std::vector<size_t> extremes;
    int min_idx[3]{0, 0, 0}, max_idx[3]{0, 0, 0};
    for (size_t i = 1; i < raw.size(); ++i) {
        for (int a = 0; a < 3; ++a) {
            if (raw[i][a] < raw[min_idx[a]][a]) min_idx[a] = int(i);
            if (raw[i][a] > raw[max_idx[a]][a]) max_idx[a] = int(i);
        }
    }
    std::set<size_t> keep_first;
    for (int a = 0; a < 3; ++a) {
        keep_first.insert(static_cast<size_t>(min_idx[a]));
        keep_first.insert(static_cast<size_t>(max_idx[a]));
    }
    for (const size_t idx : keep_first) out.push_back(raw[idx]);

    const float min_sep = std::max(0.4f, diag / (std::sqrt(float(std::max<uint32_t>(32u, target_count))) * 1.15f));
    const float min_sep2 = min_sep * min_sep;
    for (size_t i = 0; i < raw.size() && out.size() < target_count; ++i) {
        if (keep_first.contains(i)) continue;
        bool too_close = false;
        const auto& p = raw[i];
        for (const auto& q : out) {
            const float ddx = p[0] - q[0], ddy = p[1] - q[1], ddz = p[2] - q[2];
            if (ddx * ddx + ddy * ddy + ddz * ddz < min_sep2) {
                too_close = true;
                break;
            }
        }
        if (!too_close) out.push_back(p);
    }
    return out;
}

std::array<float, 9> mat3_mul9(const std::array<float, 9>& a, const std::array<float, 9>& b) noexcept {
    std::array<float, 9> r{};
    for (int c = 0; c < 3; ++c) {
        for (int row = 0; row < 3; ++row) {
            r[c * 3 + row] = a[0 * 3 + row] * b[c * 3 + 0] +
                             a[1 * 3 + row] * b[c * 3 + 1] +
                             a[2 * 3 + row] * b[c * 3 + 2];
        }
    }
    return r;
}

std::array<float, 3> mat3_mul_vec9(const std::array<float, 9>& m, const std::array<float, 3>& v) noexcept {
    return {
        m[0] * v[0] + m[3] * v[1] + m[6] * v[2],
        m[1] * v[0] + m[4] * v[1] + m[7] * v[2],
        m[2] * v[0] + m[5] * v[1] + m[8] * v[2],
    };
}

struct TubeOpRef {
    const doc::ObjectNode* obj = nullptr;
    const doc::GroupDef* grp = nullptr;
    const doc::CsgOpNode* op = nullptr;
    std::vector<const doc::CsgOpNode*> group_ancestors;
};

void collect_tube_ops_rec(const doc::ObjectNode& obj,
                          const doc::GroupDef& grp,
                          const std::vector<doc::CsgOpNode>& ops,
                          std::vector<const doc::CsgOpNode*>& anc,
                          std::vector<TubeOpRef>& out) {
    for (const auto& op : ops) {
        if (op.type == "group") {
            anc.push_back(&op);
            collect_tube_ops_rec(obj, grp, op.children, anc, out);
            anc.pop_back();
        } else if ((op.type == "tube" || op.type == "pipe") && !op.closed) {
            out.push_back({&obj, &grp, &op, anc});
        }
    }
}

void collect_mirror_ops_rec(const doc::ObjectNode& obj,
                            const doc::GroupDef& grp,
                            const std::vector<doc::CsgOpNode>& ops,
                            std::vector<TubeOpRef>& out) {
    for (const auto& op : ops) {
        if (op.type == "group") {
            if (op.has_m_flag && (op.m_flag & 7) != 0) out.push_back({&obj, &grp, &op, {}});
            collect_mirror_ops_rec(obj, grp, op.children, out);
        } else if (op.has_m_flag && (op.m_flag & 7) != 0) {
            out.push_back({&obj, &grp, &op, {}});
        }
    }
}

std::array<float, 3> op_point_to_world_yup(const TubeOpRef& ref,
                                           const std::array<float, 3>& pt_curve_local,
                                           bool z_up_coords,
                                           uint8_t m_copy_mask) noexcept {
    std::array<float, 3> p = pt_curve_local;
    p = mat3_mul_vec9(ref.op->transform.r, p);
    p[0] += ref.op->transform.t[0];
    p[1] += ref.op->transform.t[1];
    p[2] += ref.op->transform.t[2];
    for (int a = 0; a < 3; ++a) {
        if ((m_copy_mask & (1u << a)) != 0u) p[a] = -p[a];
    }
    for (auto it = ref.group_ancestors.rbegin(); it != ref.group_ancestors.rend(); ++it) {
        const auto* g = *it;
        p[0] *= g->transform.s[0];
        p[1] *= g->transform.s[1];
        p[2] *= g->transform.s[2];
        p = mat3_mul_vec9(g->transform.r, p);
        p[0] += g->transform.t[0];
        p[1] += g->transform.t[1];
        p[2] += g->transform.t[2];
    }
    p[0] *= ref.obj->transform.s[0];
    p[1] *= ref.obj->transform.s[1];
    p[2] *= ref.obj->transform.s[2];
    p = mat3_mul_vec9(ref.obj->transform.r, p);
    p[0] += ref.obj->transform.t[0];
    p[1] += ref.obj->transform.t[1];
    p[2] += ref.obj->transform.t[2];
    if (z_up_coords) {
        return {p[0], p[2], -p[1]};
    }
    return p;
}

} // namespace

bool SceneEvalContext::build(const doc::SceneDocument& doc) {
    doc_ = &doc;
    compiled_ = doc::compile_document(doc);
    geom_all_.edit_indices.clear();
    geom_all_.instructions = filter_instructions(
        compiled_.world_edits, compiled_.instructions,
        [](uint32_t) { return true; });
    geom_all_.valid = compute_instruction_union_bounds(
        compiled_.world_edits, geom_all_.instructions, geom_all_.bounds);
    return true;
}

float SceneEvalContext::eval_world_sdf(const std::array<float, 3>& p_yup,
                                       const std::vector<uint32_t>& exclude_object_ids,
                                       uint32_t exclude_op_id,
                                       uint32_t* out_hit_object_id,
                                       uint32_t* out_hit_op_id,
                                       uint32_t* out_hit_array_idx,
                                       uint8_t* out_hit_mirror_mask) const {
    sdf::ScopedContourTable contour_scope(compiled_.contours);
    uint32_t best_ei = UINT32_MAX;
    float d = kSeed;
    if (exclude_object_ids.empty() && exclude_op_id == 0u) {
        d = eval_raw_sdf(compiled_.world_edits, geom_all_.instructions, p_yup, &best_ei);
    } else {
        auto filtered = filter_instructions(
            compiled_.world_edits, compiled_.instructions,
            [&](uint32_t ei) {
                if (ei >= compiled_.pick_map.size()) return true;
                const auto& pm = compiled_.pick_map[ei];
                if (exclude_op_id != 0u && pm.op_id == exclude_op_id) return false;
                for (uint32_t ex : exclude_object_ids) {
                    if (pm.object_id == ex) return false;
                }
                return true;
            });
        d = eval_raw_sdf(compiled_.world_edits, filtered, p_yup, &best_ei);
    }
    if (best_ei < compiled_.pick_map.size()) {
        const auto& pm = compiled_.pick_map[best_ei];
        if (out_hit_object_id) *out_hit_object_id = pm.object_id;
        if (out_hit_op_id) *out_hit_op_id = pm.op_id;
        if (out_hit_array_idx) *out_hit_array_idx = pm.array_index;
        if (out_hit_mirror_mask) *out_hit_mirror_mask = pm.mirror_copy_mask;
    }
    return d;
}

std::array<float, 3> SceneEvalContext::eval_normal(const std::array<float, 3>& p_yup,
                                                   const std::vector<uint32_t>& exclude_object_ids,
                                                   uint32_t exclude_op_id) const {
    constexpr float eps = 0.05f;
    const float fx1 = eval_world_sdf({p_yup[0] + eps, p_yup[1], p_yup[2]}, exclude_object_ids, exclude_op_id);
    const float fx0 = eval_world_sdf({p_yup[0] - eps, p_yup[1], p_yup[2]}, exclude_object_ids, exclude_op_id);
    const float fy1 = eval_world_sdf({p_yup[0], p_yup[1] + eps, p_yup[2]}, exclude_object_ids, exclude_op_id);
    const float fy0 = eval_world_sdf({p_yup[0], p_yup[1] - eps, p_yup[2]}, exclude_object_ids, exclude_op_id);
    const float fz1 = eval_world_sdf({p_yup[0], p_yup[1], p_yup[2] + eps}, exclude_object_ids, exclude_op_id);
    const float fz0 = eval_world_sdf({p_yup[0], p_yup[1], p_yup[2] - eps}, exclude_object_ids, exclude_op_id);
    return norm3({fx1 - fx0, fy1 - fy0, fz1 - fz0});
}

SurfaceProbeHit SceneEvalContext::probe(const SurfaceProbeQuery& q) const {
    SurfaceProbeHit out{};
    sdf::ScopedContourTable contour_scope(compiled_.contours);

    auto resolve_insts = [&]() -> std::vector<sdf::BrickInstruction> {
        if (q.exclude_object_ids.empty() && q.exclude_op_id == 0u) return geom_all_.instructions;
        return filter_instructions(
            compiled_.world_edits, compiled_.instructions,
            [&](uint32_t ei) {
                if (ei >= compiled_.pick_map.size()) return true;
                const auto& pm = compiled_.pick_map[ei];
                if (q.exclude_op_id != 0u && pm.op_id == q.exclude_op_id) return false;
                for (uint32_t ex : q.exclude_object_ids) {
                    if (pm.object_id == ex) return false;
                }
                return true;
            });
    };

    const auto insts = resolve_insts();
    if (insts.empty()) return out;

    sdf::Bounds3 scene_b{};
    if (!compute_instruction_union_bounds(compiled_.world_edits, insts, scene_b)) return out;
    // Pad slightly for smooth blends
    for (int k = 0; k < 3; ++k) {
        scene_b.lower[k] -= 8.0f;
        scene_b.upper[k] += 8.0f;
    }

    auto fill_hit_id = [&](const std::array<float, 3>& hp) {
        uint32_t best_ei = UINT32_MAX;
        (void)eval_raw_sdf(compiled_.world_edits, insts, hp, &best_ei);
        if (best_ei < compiled_.pick_map.size()) {
            const auto& pm = compiled_.pick_map[best_ei];
            out.object_id = pm.object_id;
            out.op_id = pm.op_id;
            out.array_index = pm.array_index;
            out.mirror_copy_mask = pm.mirror_copy_mask;
            if (doc_) {
                if (const auto* o = doc::find_object(*doc_, pm.object_id)) {
                    out.object_name = o->name;
                }
            }
        }
    };

    if (q.kind == SurfaceProbeQuery::Kind::SdfEval) {
        out.point_yup = q.point_yup;
        uint32_t best_ei = UINT32_MAX;
        out.signed_distance_mm = eval_raw_sdf(compiled_.world_edits, insts, q.point_yup, &best_ei);
        out.distance_mm = std::abs(out.signed_distance_mm);
        out.normal_yup = eval_raw_grad(compiled_.world_edits, insts, q.point_yup);
        out.hit = (out.signed_distance_mm <= 0.0f);
        fill_hit_id(q.point_yup);
        return out;
    }

    if (q.kind == SurfaceProbeQuery::Kind::ClosestPoint) {
        std::array<float, 3> p = q.point_yup;
        out.signed_distance_mm = eval_raw_sdf(compiled_.world_edits, insts, p);
        (void)project_point_to_surface(compiled_.world_edits, insts, p, 0.02f, 16);
        out.point_yup = p;
        out.distance_mm = dist3(q.point_yup, p);
        out.normal_yup = eval_raw_grad(compiled_.world_edits, insts, (out.signed_distance_mm <= 0.0f && std::abs(eval_raw_sdf(compiled_.world_edits, insts, p)) > 1.5f) ? q.point_yup : p);
        const float after_d = eval_raw_sdf(compiled_.world_edits, insts, p);
        out.hit = (out.signed_distance_mm <= 0.0f) || (std::abs(after_d) <= 1.5f);
        if (out.hit) {
            fill_hit_id((out.signed_distance_mm <= 0.0f) ? q.point_yup : p);
        }
        return out;
    }

    // Ray trace sphere-tracing + bisection polish
    const std::array<float, 3> rd = norm3(q.dir_yup);
    float tmin = 0.0f, tmax = q.max_dist_mm;
    if (!intersect_ray_bounds(q.origin_yup, rd, scene_b, q.max_dist_mm, tmin, tmax)) {
        return out;
    }

    float t = std::max(0.0f, tmin - 0.5f);
    float prev_t = t;
    float prev_d = eval_raw_sdf(compiled_.world_edits, insts, {
        q.origin_yup[0] + rd[0] * t,
        q.origin_yup[1] + rd[1] * t,
        q.origin_yup[2] + rd[2] * t});
    for (int step = 0; step < 192 && t <= tmax + 0.5f; ++step) {
        const std::array<float, 3> p{
            q.origin_yup[0] + rd[0] * t,
            q.origin_yup[1] + rd[1] * t,
            q.origin_yup[2] + rd[2] * t};
        const float d = eval_raw_sdf(compiled_.world_edits, insts, p);
        if (d <= 0.02f) {
            if (prev_d > 0.0f && d < 0.0f) {
                float a = prev_t, b = t;
                for (int bi = 0; bi < 6; ++bi) {
                    const float m = 0.5f * (a + b);
                    const std::array<float, 3> pm{
                        q.origin_yup[0] + rd[0] * m,
                        q.origin_yup[1] + rd[1] * m,
                        q.origin_yup[2] + rd[2] * m};
                    if (eval_raw_sdf(compiled_.world_edits, insts, pm) > 0.0f) a = m;
                    else b = m;
                }
                t = 0.5f * (a + b);
            }
            out.hit = true;
            out.distance_mm = t;
            out.point_yup = {
                q.origin_yup[0] + rd[0] * t,
                q.origin_yup[1] + rd[1] * t,
                q.origin_yup[2] + rd[2] * t};
            out.signed_distance_mm = eval_raw_sdf(compiled_.world_edits, insts, out.point_yup);
            out.normal_yup = eval_raw_grad(compiled_.world_edits, insts, out.point_yup);
            fill_hit_id(out.point_yup);
            return out;
        }
        prev_t = t;
        prev_d = d;
        t += std::clamp(d * 0.85f, 0.08f, 40.0f);
    }
    return out;
}

StudioQaReport run_studio_qa(const doc::SceneDocument& doc, const QaOptions& opts) {
    StudioQaReport rep{};

    struct BodyEval {
        uint32_t object_id = 0u;
        uint32_t array_index = 0u;
        uint8_t mirror_copy_mask = 0u;
        std::string object_name;
        std::string label;
        doc::CompiledStudioScene comp{};
        std::vector<sdf::BrickInstruction> insts;
        std::vector<std::array<float, 3>> surface_pts;
        sdf::Bounds3 approx_bounds{};
        sdf::Bounds3 true_bounds{};
        bool empty_after_csg = false;
        float min_dim_mm = 10.0f;
    };

    std::vector<BodyEval> bodies;
    // Compile each visible object individually so we preserve clean group CSG / subtraction semantics per body,
    // and split mirror/array copies into independent bodies whenever they are geometrically disjoint.
    const doc::ObjectHierarchyTable hierarchy = doc::resolve_object_hierarchy(doc);
    for (size_t oi = 0; oi < doc.objects.size(); ++oi) {
        const auto& obj = doc.objects[oi];
        if (obj.is_folder()) continue;
        const auto& rinfo = hierarchy[oi];
        if (!rinfo.eff_visible) continue;
        doc::SceneDocument single = doc::make_blank_studio_document();
        single.z_up_coords = doc.z_up_coords;
        single.materials = doc.materials;
        single.rig = doc.rig;
        single.objects.clear();
        single.groups.clear();
        const auto* grp = doc::find_group_by_cid(doc, obj.cid);
        if (!grp) continue;
        doc::ObjectNode wobj = obj;
        wobj.parent_id = 0u;
        wobj.transform = rinfo.world_trs;
        wobj.has_t = wobj.has_r = wobj.has_s = true;
        single.objects.push_back(std::move(wobj));
        single.groups.push_back(*grp);

        auto comp = doc::compile_document(single);
        if (comp.world_edits.empty() || comp.instructions.empty()) continue;

        sdf::ScopedContourTable contour_scope(comp.contours);

        struct BranchKey {
            uint32_t arr = 0u;
            uint8_t mir = 0u;
            bool operator<(const BranchKey& o) const noexcept {
                if (arr != o.arr) return arr < o.arr;
                return mir < o.mir;
            }
        };
        std::set<BranchKey> branch_keys;
        std::vector<uint32_t> sym_shared_edits;
        for (size_t ei = 0; ei < comp.pick_map.size(); ++ei) {
            if (comp.world_edits[ei].op == sdf_engine::Operation::Replace) continue;
            branch_keys.insert({comp.pick_map[ei].array_index, comp.pick_map[ei].mirror_copy_mask});
        }
        if (branch_keys.empty()) continue;

        std::vector<BranchKey> keys(branch_keys.begin(), branch_keys.end());
        auto build_branch = [&](const BranchKey& bk, bool whole_object) -> BodyEval {
            BodyEval b{};
            b.object_id = obj.id;
            b.array_index = whole_object ? 0u : bk.arr;
            b.mirror_copy_mask = whole_object ? 0u : bk.mir;
            b.object_name = obj.name.empty() ? ("Obj_" + std::to_string(obj.id)) : obj.name;
            b.label = b.object_name;
            if (!whole_object && keys.size() > 1u) {
                if (bk.arr > 0u) b.label += "[a=" + std::to_string(bk.arr) + "]";
                if (bk.mir != 0u) {
                    b.label += "[m=";
                    if (bk.mir & 1u) b.label += "X";
                    if (bk.mir & 2u) b.label += "Y";
                    if (bk.mir & 4u) b.label += "Z";
                    b.label += "]";
                }
            }
            b.comp = comp;
            b.insts = filter_instructions(
                b.comp.world_edits, b.comp.instructions,
                [&](uint32_t ei) {
                    if (whole_object) return true;
                    const auto& pm = b.comp.pick_map[ei];
                    if (pm.array_index != bk.arr) return false;
                    const auto op_type = b.comp.world_edits[ei].op;
                    const bool shared_cut = (pm.mirror_copy_mask == 0u && op_type != sdf_engine::Operation::Union);
                    return (pm.mirror_copy_mask == bk.mir) || shared_cut;
                });
            if (!compute_instruction_union_bounds(b.comp.world_edits, b.insts, b.approx_bounds)) {
                b.empty_after_csg = true;
                return b;
            }
            b.surface_pts = sample_surface_points(
                b.comp.world_edits, b.insts, b.approx_bounds, opts.samples_per_body);
            if (b.surface_pts.empty()) {
                b.empty_after_csg = true;
                b.true_bounds = b.approx_bounds;
            } else {
                for (int k = 0; k < 3; ++k) {
                    b.true_bounds.lower[k] = b.surface_pts[0][k];
                    b.true_bounds.upper[k] = b.surface_pts[0][k];
                }
                for (const auto& p : b.surface_pts) {
                    for (int k = 0; k < 3; ++k) {
                        b.true_bounds.lower[k] = std::min(b.true_bounds.lower[k], p[k]);
                        b.true_bounds.upper[k] = std::max(b.true_bounds.upper[k], p[k]);
                    }
                }
                b.min_dim_mm = std::min({
                    std::max(0.5f, b.true_bounds.upper[0] - b.true_bounds.lower[0]),
                    std::max(0.5f, b.true_bounds.upper[1] - b.true_bounds.lower[1]),
                    std::max(0.5f, b.true_bounds.upper[2] - b.true_bounds.lower[2])});
            }
            return b;
        };

        if (keys.size() <= 1u) {
            bodies.push_back(build_branch(keys[0], true));
        } else {
            // Check whether sub-branches inside this object actually touch/merge via CSG union/blend.
            std::vector<BodyEval> sub;
            sub.reserve(keys.size());
            for (const auto& bk : keys) sub.push_back(build_branch(bk, false));
            bool any_touch = false;
            for (size_t i = 0; i < sub.size() && !any_touch; ++i) {
                for (size_t j = i + 1; j < sub.size(); ++j) {
                    if (bounds_overlap_expanded(sub[i].true_bounds, sub[j].true_bounds, opts.gap_tol_mm)) {
                        for (const auto& p : sub[i].surface_pts) {
                            if (eval_raw_sdf(sub[j].comp.world_edits, sub[j].insts, p) <= opts.gap_tol_mm) {
                                any_touch = true;
                                break;
                            }
                        }
                    }
                    if (any_touch) break;
                }
            }
            if (any_touch) {
                // Branches weld into one unified physical part (e.g., centered housing + mirrored lugs)
                bodies.push_back(build_branch(keys[0], true));
            } else {
                for (auto& sb : sub) bodies.push_back(std::move(sb));
            }
        }
    }

    const size_t n = bodies.size();
    rep.bodies.resize(n);
    std::set<uint32_t> explicit_ground(opts.grounded_object_ids.begin(), opts.grounded_object_ids.end());

    for (size_t i = 0; i < n; ++i) {
        const auto& b = bodies[i];
        auto& bs = rep.bodies[i];
        bs.body_index = static_cast<uint32_t>(i);
        bs.object_id = b.object_id;
        bs.array_index = b.array_index;
        bs.mirror_copy_mask = b.mirror_copy_mask;
        bs.label = b.label;
        bs.bounds_min_yup = {b.true_bounds.lower[0], b.true_bounds.lower[1], b.true_bounds.lower[2]};
        bs.bounds_max_yup = {b.true_bounds.upper[0], b.true_bounds.upper[1], b.true_bounds.upper[2]};
        bs.center_yup = {
            0.5f * (bs.bounds_min_yup[0] + bs.bounds_max_yup[0]),
            0.5f * (bs.bounds_min_yup[1] + bs.bounds_max_yup[1]),
            0.5f * (bs.bounds_min_yup[2] + bs.bounds_max_yup[2])};
        bs.empty_after_csg = b.empty_after_csg;
        bs.surface_sample_count = static_cast<uint32_t>(b.surface_pts.size());
        bs.floor_clearance_mm = bs.bounds_min_yup[1] - opts.floor_y_mm;
        bs.floor_penetration = (!b.empty_after_csg && bs.bounds_min_yup[1] < opts.floor_y_mm - opts.floor_tol_mm);
        bs.grounded = (!b.empty_after_csg) &&
            (explicit_ground.contains(b.object_id) ||
             (bs.bounds_min_yup[1] <= opts.floor_y_mm + opts.floor_tol_mm && !bs.floor_penetration));
        if (bs.floor_penetration) {
            ++rep.floor_penetration_count;
            bs.grounded = explicit_ground.contains(b.object_id) || (bs.bounds_min_yup[1] <= opts.floor_y_mm + opts.floor_tol_mm);
        }
        if (bs.empty_after_csg) {
            ++rep.empty_csg_count;
            rep.warnings.push_back("Empty geometry after CSG subtraction: " + b.label);
        } else {
            if (!rep.has_scene_bounds) {
                rep.scene_bounds_min_yup = bs.bounds_min_yup;
                rep.scene_bounds_max_yup = bs.bounds_max_yup;
                rep.has_scene_bounds = true;
            } else {
                for (int k = 0; k < 3; ++k) {
                    rep.scene_bounds_min_yup[k] = std::min(rep.scene_bounds_min_yup[k], bs.bounds_min_yup[k]);
                    rep.scene_bounds_max_yup[k] = std::max(rep.scene_bounds_max_yup[k], bs.bounds_max_yup[k]);
                }
            }
        }
    }

    // Track pairwise distance and BFS connectivity graph
    std::vector<std::vector<size_t>> adj(n);
    std::vector<float> best_gap_to_other(n, 1e30f);
    std::vector<size_t> best_neighbor(n, n);
    std::vector<std::array<float, 3>> best_delta(n, {0.0f, 0.0f, 0.0f});

    for (size_t i = 0; i < n; ++i) {
        if (bodies[i].empty_after_csg) continue;
        for (size_t j = i + 1; j < n; ++j) {
            if (bodies[j].empty_after_csg) continue;

            const float broad_pad = std::max(opts.gap_tol_mm + 8.0f, 20.0f);
            if (!bounds_overlap_expanded(bodies[i].true_bounds, bodies[j].true_bounds, broad_pad)) {
                // Still track coarse best neighbor distance for floating correction vectors
                const float bd = bounds_min_distance(bodies[i].true_bounds, bodies[j].true_bounds);
                if (bd < best_gap_to_other[i] || bd < best_gap_to_other[j]) {
                    std::array<float, 3> pi_b = bodies[i].surface_pts[0], pj_b = bodies[j].surface_pts[0];
                    float min_d = 1e30f;
                    for (const auto& pa : bodies[i].surface_pts) {
                        for (const auto& pb : bodies[j].surface_pts) {
                            const float d = dist3(pa, pb);
                            if (d < min_d) { min_d = d; pi_b = pa; pj_b = pb; }
                        }
                    }
                    if (min_d < best_gap_to_other[i]) {
                        best_gap_to_other[i] = min_d;
                        best_neighbor[i] = j;
                        best_delta[i] = {pj_b[0] - pi_b[0], pj_b[1] - pi_b[1], pj_b[2] - pi_b[2]};
                    }
                    if (min_d < best_gap_to_other[j]) {
                        best_gap_to_other[j] = min_d;
                        best_neighbor[j] = i;
                        best_delta[j] = {pi_b[0] - pj_b[0], pi_b[1] - pj_b[1], pi_b[2] - pj_b[2]};
                    }
                }
                continue;
            }

            // Fine exact surface-to-surface evaluation using full CSG stack SDFs
            float min_signed_ab = 1e30f;
            float min_signed_ba = 1e30f;
            std::array<float, 3> witness_ab{0, 0, 0};
            std::array<float, 3> witness_ba{0, 0, 0};
            std::array<float, 3> nearest_surf_a = bodies[i].surface_pts[0];
            std::array<float, 3> nearest_surf_b = bodies[j].surface_pts[0];

            uint32_t inside_count_a = 0u;
            uint32_t inside_count_b = 0u;
            const float seat_limit = std::min(
                opts.collision_tol_mm,
                std::max(1.5f, 0.45f * std::min(bodies[i].min_dim_mm, bodies[j].min_dim_mm)));

            {
                sdf::ScopedContourTable cj(bodies[j].comp.contours);
                for (const auto& pa : bodies[i].surface_pts) {
                    const float d = eval_raw_sdf(bodies[j].comp.world_edits, bodies[j].insts, pa);
                    if (d < min_signed_ab) {
                        min_signed_ab = d;
                        witness_ab = pa;
                        nearest_surf_a = pa;
                    }
                    if (d < -seat_limit) ++inside_count_a;
                }
            }
            {
                sdf::ScopedContourTable ci(bodies[i].comp.contours);
                for (const auto& pb : bodies[j].surface_pts) {
                    const float d = eval_raw_sdf(bodies[i].comp.world_edits, bodies[i].insts, pb);
                    if (d < min_signed_ba) {
                        min_signed_ba = d;
                        witness_ba = pb;
                        nearest_surf_b = pb;
                    }
                    if (d < -seat_limit) ++inside_count_b;
                }
            }

            float min_overlap_max = 1e30f;
            std::array<float, 3> witness_ov{0, 0, 0};
            if (bounds_overlap_expanded(bodies[i].true_bounds, bodies[j].true_bounds, 0.0f)) {
                sdf::Bounds3 ov{};
                for (int k = 0; k < 3; ++k) {
                    ov.lower[k] = std::max(bodies[i].true_bounds.lower[k], bodies[j].true_bounds.lower[k]);
                    ov.upper[k] = std::min(bodies[i].true_bounds.upper[k], bodies[j].true_bounds.upper[k]);
                }
                constexpr int kG = 7;
                for (int gz = 0; gz < kG; ++gz) {
                    const float uz = (float(gz) + 0.5f) / float(kG);
                    const float pz = ov.lower[2] + (ov.upper[2] - ov.lower[2]) * uz;
                    for (int gy = 0; gy < kG; ++gy) {
                        const float uy = (float(gy) + 0.5f) / float(kG);
                        const float py = ov.lower[1] + (ov.upper[1] - ov.lower[1]) * uy;
                        for (int gx = 0; gx < kG; ++gx) {
                            const float ux = (float(gx) + 0.5f) / float(kG);
                            const float px = ov.lower[0] + (ov.upper[0] - ov.lower[0]) * ux;
                            const std::array<float, 3> p{px, py, pz};
                            float fi = 0.0f, fj = 0.0f;
                            {
                                sdf::ScopedContourTable ci(bodies[i].comp.contours);
                                fi = eval_raw_sdf(bodies[i].comp.world_edits, bodies[i].insts, p);
                            }
                            if (fi > min_overlap_max) continue;
                            {
                                sdf::ScopedContourTable cj(bodies[j].comp.contours);
                                fj = eval_raw_sdf(bodies[j].comp.world_edits, bodies[j].insts, p);
                            }
                            const float mx = std::max(fi, fj);
                            if (mx < min_overlap_max) {
                                min_overlap_max = mx;
                                witness_ov = p;
                            }
                        }
                    }
                }
            }

            const float min_s = std::min({min_signed_ab, min_signed_ba, min_overlap_max});
            const float gap_mm = std::max(0.0f, std::min(min_signed_ab, min_signed_ba));
            const float pen_mm = std::max(0.0f, -min_s);
            const float deep_frac = std::max(
                float(inside_count_a) / float(std::max<size_t>(1u, bodies[i].surface_pts.size())),
                float(inside_count_b) / float(std::max<size_t>(1u, bodies[j].surface_pts.size())));

            if (gap_mm < best_gap_to_other[i]) {
                best_gap_to_other[i] = gap_mm;
                best_neighbor[i] = j;
                std::array<float, 3> tpt = nearest_surf_a;
                {
                    sdf::ScopedContourTable cj(bodies[j].comp.contours);
                    (void)project_point_to_surface(bodies[j].comp.world_edits, bodies[j].insts, tpt, 0.05f, 6);
                }
                best_delta[i] = {tpt[0] - nearest_surf_a[0], tpt[1] - nearest_surf_a[1], tpt[2] - nearest_surf_a[2]};
            }
            if (gap_mm < best_gap_to_other[j]) {
                best_gap_to_other[j] = gap_mm;
                best_neighbor[j] = i;
                std::array<float, 3> tpt = nearest_surf_b;
                {
                    sdf::ScopedContourTable ci(bodies[i].comp.contours);
                    (void)project_point_to_surface(bodies[i].comp.world_edits, bodies[i].insts, tpt, 0.05f, 6);
                }
                best_delta[j] = {tpt[0] - nearest_surf_b[0], tpt[1] - nearest_surf_b[1], tpt[2] - nearest_surf_b[2]};
            }

            std::array<float, 3> w_pt = (min_overlap_max <= min_signed_ab && min_overlap_max <= min_signed_ba)
                ? witness_ov : ((min_signed_ab <= min_signed_ba) ? witness_ab : witness_ba);

            if (gap_mm <= opts.gap_tol_mm) {
                adj[i].push_back(j);
                adj[j].push_back(i);

                QaPairIssue p{};
                p.body_a = static_cast<uint32_t>(i);
                p.body_b = static_cast<uint32_t>(j);
                p.label_a = bodies[i].label;
                p.label_b = bodies[j].label;
                p.gap_mm = gap_mm;
                p.penetration_mm = pen_mm;
                p.deep_fraction = deep_frac;
                p.witness_yup = w_pt;

                if (pen_mm <= 0.35f) {
                    p.kind = "clean_touch";
                    ++rep.clean_touch_count;
                    rep.contacts.push_back(std::move(p));
                } else if (pen_mm > seat_limit && (deep_frac >= 0.22f || pen_mm > opts.collision_tol_mm * 2.0f)) {
                    p.kind = "excessive_collision";
                    ++rep.excessive_collision_count;
                    rep.issues.push_back(std::move(p));
                } else {
                    p.kind = "seating_contact";
                    ++rep.seating_contact_count;
                    rep.contacts.push_back(std::move(p));
                }
            } else if (gap_mm <= 5.0f) {
                QaPairIssue p{};
                p.kind = "near_miss_gap";
                p.body_a = static_cast<uint32_t>(i);
                p.body_b = static_cast<uint32_t>(j);
                p.label_a = bodies[i].label;
                p.label_b = bodies[j].label;
                p.gap_mm = gap_mm;
                p.penetration_mm = 0.0f;
                p.deep_fraction = 0.0f;
                p.witness_yup = witness_ab;
                ++rep.near_miss_gap_count;
                rep.issues.push_back(std::move(p));
            }
        }
    }

    // Grounded BFS connectivity check
    std::vector<bool> visited(n, false);
    std::queue<size_t> q;
    for (size_t i = 0; i < n; ++i) {
        if (rep.bodies[i].grounded) {
            visited[i] = true;
            q.push(i);
        }
    }
    if (q.empty() && n > 0u) {
        // Fallback: anchor lowest non-empty body and still warn
        size_t lowest = n;
        float min_y = 1e30f;
        for (size_t i = 0; i < n; ++i) {
            if (!bodies[i].empty_after_csg && rep.bodies[i].bounds_min_yup[1] < min_y) {
                min_y = rep.bodies[i].bounds_min_yup[1];
                lowest = i;
            }
        }
        if (lowest < n) {
            rep.warnings.push_back("No body within floor tolerance Y=" + std::to_string(opts.floor_y_mm) +
                                   "; lowest body is " + bodies[lowest].label + " at Y=" + std::to_string(min_y));
            visited[lowest] = true;
            q.push(lowest);
        }
    }
    while (!q.empty()) {
        const size_t cur = q.front();
        q.pop();
        rep.bodies[cur].connected_to_ground = true;
        for (const size_t nxt : adj[cur]) {
            if (!visited[nxt]) {
                visited[nxt] = true;
                q.push(nxt);
            }
        }
    }

    for (size_t i = 0; i < n; ++i) {
        if (bodies[i].empty_after_csg || visited[i]) continue;
        QaFloatingIssue fi{};
        fi.body_index = static_cast<uint32_t>(i);
        fi.object_id = bodies[i].object_id;
        fi.label = bodies[i].label;
        // Prefer nearest ALREADY-CONNECTED body if possible
        float best_c_gap = 1e30f;
        size_t best_c_idx = best_neighbor[i];
        std::array<float, 3> best_c_delta = best_delta[i];
        for (size_t j = 0; j < n; ++j) {
            if (!visited[j] || bodies[j].empty_after_csg) continue;
            for (const auto& pa : bodies[i].surface_pts) {
                sdf::ScopedContourTable cj(bodies[j].comp.contours);
                const float d = std::max(0.0f, eval_raw_sdf(bodies[j].comp.world_edits, bodies[j].insts, pa));
                if (d < best_c_gap) {
                    best_c_gap = d;
                    best_c_idx = j;
                    std::array<float, 3> tp = pa;
                    (void)project_point_to_surface(bodies[j].comp.world_edits, bodies[j].insts, tp, 0.05f, 6);
                    best_c_delta = {tp[0] - pa[0], tp[1] - pa[1], tp[2] - pa[2]};
                }
            }
        }
        if (best_c_idx < n) {
            fi.nearest_connected_body = static_cast<uint32_t>(best_c_idx);
            fi.nearest_connected_label = bodies[best_c_idx].label;
            fi.nearest_gap_mm = best_c_gap;
            fi.correction_delta_yup = best_c_delta;
        }
        rep.floating.push_back(std::move(fi));
        ++rep.floating_count;
    }

    // Tube endpoint seating & mirror seam checks
    if (opts.check_tube_endpoints || opts.check_mirror_seams) {
        SceneEvalContext full_ctx;
        full_ctx.build(doc);

        for (const auto& obj : doc.objects) {
            if (!obj.visible) continue;
            const auto* grp = doc::find_group_by_cid(doc, obj.cid);
            if (!grp) continue;

            if (opts.check_tube_endpoints) {
                std::vector<TubeOpRef> tubes;
                std::vector<const doc::CsgOpNode*> anc;
                collect_tube_ops_rec(obj, *grp, grp->ops, anc, tubes);
                for (const auto& tref : tubes) {
                    std::vector<std::array<float, 3>> lpts;
                    std::vector<float> lrad;
                    bool closed = false;
                    if (!doc::evaluate_curve_polyline_for_op(*tref.op, lpts, lrad, closed, 8u) ||
                        closed || lpts.size() < 2u) {
                        continue;
                    }
                    const uint8_t req_m = tref.op->has_m_flag ? static_cast<uint8_t>(tref.op->m_flag & 7) : 0u;
                    for (uint8_t mm = 0u; mm < 8u; ++mm) {
                        if ((mm & ~req_m) != 0u) continue;
                        if (mm != 0u && doc::is_axis_self_symmetric(*tref.op, 0) && (mm & 1u)) continue;
                        for (int end_idx = 0; end_idx < 2; ++end_idx) {
                            const std::array<float, 3> lp = (end_idx == 0) ? lpts.front() : lpts.back();
                            const float end_r = (end_idx == 0) ? lrad.front() : lrad.back();
                            const std::array<float, 3> wp = op_point_to_world_yup(tref, lp, doc.z_up_coords, mm);
                            SurfaceProbeQuery pq{};
                            pq.kind = SurfaceProbeQuery::Kind::ClosestPoint;
                            pq.point_yup = wp;
                            pq.exclude_op_id = tref.op->id;
                            const auto hit = full_ctx.probe(pq);
                            // Check SDF clearance factoring end radius: surface around endpoint touches target
                            const float sd_target = hit.signed_distance_mm;
                            const float gap = std::max(0.0f, sd_target - end_r);
                            const float pen = std::max(0.0f, -sd_target);
                            const bool is_seated = hit.hit && (gap <= opts.gap_tol_mm + 1.5f);

                            QaTubeEndpointIssue ti{};
                            ti.object_id = obj.id;
                            ti.op_id = tref.op->id;
                            ti.object_name = obj.name;
                            ti.op_name = tref.op->name.empty() ? tref.op->type : tref.op->name;
                            ti.end_name = (end_idx == 0) ? "start" : "end";
                            ti.endpoint_yup = wp;
                            ti.seated = is_seated;
                            ti.gap_mm = gap;
                            ti.penetration_mm = pen;
                            ti.nearest_target_label = hit.object_name;
                            ti.correction_delta_yup = {
                                hit.point_yup[0] - wp[0],
                                hit.point_yup[1] - wp[1],
                                hit.point_yup[2] - wp[2]};
                            if (!is_seated) ++rep.unseated_tube_endpoint_count;
                            rep.tube_endpoints.push_back(std::move(ti));
                        }
                    }
                }
            }

            if (opts.check_mirror_seams) {
                std::vector<TubeOpRef> mops;
                collect_mirror_ops_rec(obj, *grp, grp->ops, mops);
                // Inspect compiled object mirror pairs near symmetry plane
                for (const auto& mop : mops) {
                    const uint8_t m = mop.op->has_m_flag ? static_cast<uint8_t>(mop.op->m_flag & 7) : 0u;
                    for (int ax = 0; ax < 3; ++ax) {
                        if ((m & (1u << ax)) == 0u) continue;
                        if (doc::is_axis_self_symmetric(*mop.op, ax)) continue;
                        // Distance of op local center to mirror plane (approx half-gap around plane=0)
                        const float offset = std::abs(mop.op->transform.t[ax]);
                        const float half_s = std::max(0.1f, mop.op->transform.s[ax]);
                        const float plane_gap = offset - half_s;
                        if (plane_gap > 0.05f && plane_gap < 2.0f) {
                            QaMirrorSeamIssue ms{};
                            ms.object_id = obj.id;
                            ms.op_id = mop.op->id;
                            ms.object_name = obj.name;
                            ms.op_name = mop.op->name.empty() ? mop.op->type : mop.op->name;
                            ms.axis = ax;
                            ms.kind = "mirror_near_gap_sliver";
                            ms.seam_dist_mm = plane_gap;
                            rep.mirror_seams.push_back(std::move(ms));
                            ++rep.mirror_seam_warning_count;
                        }
                    }
                }
            }
        }
    }

    rep.ok = (rep.empty_csg_count == 0u) &&
             (rep.floating_count == 0u) &&
             (rep.floor_penetration_count == 0u) &&
             (rep.excessive_collision_count == 0u) &&
             (rep.unseated_tube_endpoint_count == 0u) &&
             (rep.mirror_seam_warning_count == 0u);
    return rep;
}

JsonValue StudioQaReport::to_json() const {
    JsonValue j = JsonValue::object();
    j.set("ok", JsonValue::boolean(ok));
    j.set("has_scene_bounds", JsonValue::boolean(has_scene_bounds));
    j.set("scene_bounds_min_yup", JsonValue::vec3(scene_bounds_min_yup));
    j.set("scene_bounds_max_yup", JsonValue::vec3(scene_bounds_max_yup));

    JsonValue summary = JsonValue::object();
    summary.set("body_count", JsonValue::integer(static_cast<int64_t>(bodies.size())));
    summary.set("empty_csg_count", JsonValue::integer(empty_csg_count));
    summary.set("floating_count", JsonValue::integer(floating_count));
    summary.set("floor_penetration_count", JsonValue::integer(floor_penetration_count));
    summary.set("clean_touch_count", JsonValue::integer(clean_touch_count));
    summary.set("seating_contact_count", JsonValue::integer(seating_contact_count));
    summary.set("excessive_collision_count", JsonValue::integer(excessive_collision_count));
    summary.set("near_miss_gap_count", JsonValue::integer(near_miss_gap_count));
    summary.set("unseated_tube_endpoint_count", JsonValue::integer(unseated_tube_endpoint_count));
    summary.set("mirror_seam_warning_count", JsonValue::integer(mirror_seam_warning_count));
    j.set("summary", std::move(summary));

    JsonValue jb = JsonValue::array();
    for (const auto& b : bodies) {
        JsonValue o = JsonValue::object();
        o.set("body_index", JsonValue::integer(b.body_index));
        o.set("object_id", JsonValue::integer(b.object_id));
        o.set("array_index", JsonValue::integer(b.array_index));
        o.set("mirror_copy_mask", JsonValue::integer(b.mirror_copy_mask));
        o.set("label", JsonValue::string(b.label));
        o.set("bounds_min_yup", JsonValue::vec3(b.bounds_min_yup));
        o.set("bounds_max_yup", JsonValue::vec3(b.bounds_max_yup));
        o.set("center_yup", JsonValue::vec3(b.center_yup));
        o.set("empty_after_csg", JsonValue::boolean(b.empty_after_csg));
        o.set("grounded", JsonValue::boolean(b.grounded));
        o.set("floor_penetration", JsonValue::boolean(b.floor_penetration));
        o.set("connected_to_ground", JsonValue::boolean(b.connected_to_ground));
        o.set("floor_clearance_mm", JsonValue::number(b.floor_clearance_mm));
        jb.push(std::move(o));
    }
    j.set("bodies", std::move(jb));

    auto ser_pairs = [](const std::vector<QaPairIssue>& vec) {
        JsonValue arr = JsonValue::array();
        for (const auto& p : vec) {
            JsonValue o = JsonValue::object();
            o.set("kind", JsonValue::string(p.kind));
            o.set("body_a", JsonValue::integer(p.body_a));
            o.set("body_b", JsonValue::integer(p.body_b));
            o.set("label_a", JsonValue::string(p.label_a));
            o.set("label_b", JsonValue::string(p.label_b));
            o.set("gap_mm", JsonValue::number(p.gap_mm));
            o.set("penetration_mm", JsonValue::number(p.penetration_mm));
            o.set("deep_fraction", JsonValue::number(p.deep_fraction));
            o.set("witness_yup", JsonValue::vec3(p.witness_yup));
            arr.push(std::move(o));
        }
        return arr;
    };
    j.set("contacts", ser_pairs(contacts));
    j.set("issues", ser_pairs(issues));

    JsonValue jf = JsonValue::array();
    for (const auto& f : floating) {
        JsonValue o = JsonValue::object();
        o.set("body_index", JsonValue::integer(f.body_index));
        o.set("object_id", JsonValue::integer(f.object_id));
        o.set("label", JsonValue::string(f.label));
        o.set("nearest_connected_body", JsonValue::integer(f.nearest_connected_body));
        o.set("nearest_connected_label", JsonValue::string(f.nearest_connected_label));
        o.set("nearest_gap_mm", JsonValue::number(f.nearest_gap_mm));
        o.set("correction_delta_yup", JsonValue::vec3(f.correction_delta_yup));
        jf.push(std::move(o));
    }
    j.set("floating", std::move(jf));

    JsonValue jte = JsonValue::array();
    for (const auto& t : tube_endpoints) {
        JsonValue o = JsonValue::object();
        o.set("object_id", JsonValue::integer(t.object_id));
        o.set("op_id", JsonValue::integer(t.op_id));
        o.set("object_name", JsonValue::string(t.object_name));
        o.set("op_name", JsonValue::string(t.op_name));
        o.set("end", JsonValue::string(t.end_name));
        o.set("endpoint_yup", JsonValue::vec3(t.endpoint_yup));
        o.set("seated", JsonValue::boolean(t.seated));
        o.set("gap_mm", JsonValue::number(t.gap_mm));
        o.set("penetration_mm", JsonValue::number(t.penetration_mm));
        o.set("nearest_target_label", JsonValue::string(t.nearest_target_label));
        o.set("correction_delta_yup", JsonValue::vec3(t.correction_delta_yup));
        jte.push(std::move(o));
    }
    j.set("tube_endpoints", std::move(jte));

    JsonValue jms = JsonValue::array();
    for (const auto& m : mirror_seams) {
        JsonValue o = JsonValue::object();
        o.set("object_id", JsonValue::integer(m.object_id));
        o.set("op_id", JsonValue::integer(m.op_id));
        o.set("object_name", JsonValue::string(m.object_name));
        o.set("op_name", JsonValue::string(m.op_name));
        o.set("axis", JsonValue::integer(m.axis));
        o.set("kind", JsonValue::string(m.kind));
        o.set("seam_dist_mm", JsonValue::number(m.seam_dist_mm));
        jms.push(std::move(o));
    }
    j.set("mirror_seams", std::move(jms));

    JsonValue jw = JsonValue::array();
    for (const auto& w : warnings) jw.push(JsonValue::string(w));
    j.set("warnings", std::move(jw));
    return j;
}

} // namespace sdf_studio::agent
