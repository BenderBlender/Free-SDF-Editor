#include "brick_program.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <stdexcept>

namespace sdf {
namespace {
using sdf_engine::BlendMode;
using sdf_engine::Edit;
using sdf_engine::Operation;
using sdf_engine::PrimitiveType;

// Запас по порядку величин для float-вычисления length: квадрат доказанного
// зазора остаётся нормальным при FTZ, а сумма квадратов не переполняется.
constexpr float max_cull_value = 0x1p50f;
constexpr float min_cull_value = 0x1p-40f;
constexpr double max_conservative_ortho_err = 1e-3;

void validate_operation(Operation op, BlendMode blend, float k) {
    if (op >= Operation::COUNT || blend >= BlendMode::COUNT || !std::isfinite(k) || k < 0) {
        throw std::invalid_argument("Invalid operation in brick program");
    }
}

void validate_operation_scope(Operation op, unsigned depth) {
    if (depth == 0 && (op == Operation::Intersect || op == Operation::Inset)) {
        throw std::invalid_argument("Intersect and Inset require a group");
    }
}

std::optional<Bounds3> validated_edit_bounds(const Edit& edit) {
    validate_operation(edit.op, edit.blend, edit.blend_radius_k);
    const auto& transform = edit.transform;
    constexpr float min_scale = std::numeric_limits<float>::min();
    if (!std::isfinite(transform.uniform_scale) || transform.uniform_scale < min_scale ||
        !std::isfinite(transform.to_local[0][3]) || transform.to_local[0][3] < min_scale) {
        throw std::invalid_argument("Invalid scale in brick program edit");
    }
    for (int axis = 0; axis < 3; ++axis) {
        if (!std::isfinite(transform.position[axis])) {
            throw std::invalid_argument("Invalid position in brick program edit");
        }
        for (int column = 0; column < 3; ++column) {
            if (!std::isfinite(transform.to_local[axis][column])) {
                throw std::invalid_argument("Invalid transform in brick program edit");
            }
        }
    }
    try {
        return primitive_bounds(edit.type, edit.transform, edit.params);
    } catch (const std::overflow_error&) {
        // Параметры прошли проверку. Непредставимая рамка исключает отсев,
        // но сама правка может вычисляться в координатах своего примитива.
        return std::nullopt;
    }
}

bool can_query_influence_bounds(const Bounds3& region) {
    bool supported = true;
    for (int axis = 0; axis < 3; ++axis) {
        const float lo = region.lower[axis], hi = region.upper[axis];
        if (!std::isfinite(lo) || !std::isfinite(hi) || lo > hi) {
            throw std::invalid_argument("Brick program requires finite ordered bounds");
        }
        supported &= lo >= -max_cull_value && hi <= max_cull_value;
    }
    return supported;
}

std::optional<Bounds3> exact_influence_bounds(const Edit& edit, Bounds3 bounds, float band) {
    const double threshold = static_cast<double>(band) + edit.blend_radius_k;
    if (edit.transform.uniform_scale != 1 || edit.transform.to_local[0][3] != 1 ||
        threshold < min_cull_value || threshold > max_cull_value) {
        return std::nullopt;
    }

    // Для точного расстояния до тела AABB даёт нижнюю оценку снаружи.
    // Общая бикапсула и остальные формы пока не имеют этой float-проверки.
    std::array<double, 3> dimensions;
    if (edit.type == PrimitiveType::Box) {
        dimensions = {edit.params[0], edit.params[1], edit.params[2]};
    } else if (edit.type == PrimitiveType::Cylinder) {
        dimensions = {2.0 * edit.params[0], edit.params[1], 2.0 * edit.params[0]};
    } else if (edit.type == PrimitiveType::Bicapsule && edit.params[2] == 0 &&
               edit.params[0] == edit.params[1]) {
        dimensions.fill(2.0 * edit.params[0]);
    } else {
        return std::nullopt;
    }

    // Только точные знаковые перестановки: округлённое произвольное вращение
    // не имеет того же доказательства нижней оценки расстояния.
    std::array<unsigned, 3> columns{};
    double width = 0;
    for (int axis = 0; axis < 3; ++axis) {
        if (!(std::abs(edit.transform.position[axis]) <= max_cull_value &&
              dimensions[axis] >= min_cull_value && dimensions[axis] <= max_cull_value)) {
            return std::nullopt;
        }
        unsigned nonzero = 0;
        for (int column = 0; column < 3; ++column) {
            const float value = edit.transform.to_local[axis][column];
            if (value == 0) continue;
            if (value != 1 && value != -1) return std::nullopt;
            ++nonzero;
            ++columns[column];
        }
        if (nonzero != 1) return std::nullopt;
        width = std::max(width, dimensions[axis]);
    }
    if (std::any_of(columns.begin(), columns.end(), [](unsigned count) { return count != 1; }))
        return std::nullopt;

    // Отделяющая координата даёт нижнюю оценку length; запас покрывает также
    // радиальный и внешний length цилиндра. См. s4_oracle_culling_spec_review.md.
    // Грани дополнительно округляются наружу, исходная геометрическая рамка уже консервативна.
    const double padding = threshold + 32 * std::numeric_limits<float>::epsilon() * (width + threshold);
    constexpr float infinity = std::numeric_limits<float>::infinity();
    for (int axis = 0; axis < 3; ++axis) {
        bounds.lower[axis] = std::nextafter(static_cast<float>(bounds.lower[axis] - padding), -infinity);
        bounds.upper[axis] = std::nextafter(static_cast<float>(bounds.upper[axis] + padding), infinity);
    }
    return bounds;
}

double matrix_ortho_error(const sdf_engine::Transform& tr, bool& valid) {
    valid = true;
    const double s = static_cast<double>(tr.uniform_scale);
    const double inv_s = static_cast<double>(tr.to_local[0][3]);
    if (!(std::isfinite(s) && std::isfinite(inv_s) && s > 0.0 && inv_s > 0.0)) {
        valid = false;
        return 0.0;
    }
    double max_err = std::abs(s * inv_s - 1.0);
    std::array<std::array<double, 3>, 3> r{};
    for (int i = 0; i < 3; ++i) {
        double row_len2 = 0.0;
        for (int j = 0; j < 3; ++j) {
            r[i][j] = static_cast<double>(tr.to_local[i][j]);
            if (!std::isfinite(r[i][j])) {
                valid = false;
                return 0.0;
            }
            row_len2 += r[i][j] * r[i][j];
        }
        max_err = std::max(max_err, std::abs(std::sqrt(row_len2) - 1.0));
    }
    // Check orthogonality between rows
    for (int i = 0; i < 3; ++i) {
        for (int j = i + 1; j < 3; ++j) {
            const double dot = r[i][0] * r[j][0] + r[i][1] * r[j][1] + r[i][2] * r[j][2];
            max_err = std::max(max_err, std::abs(dot));
        }
    }
    if (max_err > max_conservative_ortho_err) {
        valid = false;
    }
    return max_err;
}

Bounds3 expand_bounds_margin(const Bounds3& src, double margin) {
    Bounds3 out = src;
    constexpr float inf = std::numeric_limits<float>::infinity();
    for (int a = 0; a < 3; ++a) {
        const float lo = static_cast<float>(static_cast<double>(src.lower[a]) - margin);
        const float hi = static_cast<float>(static_cast<double>(src.upper[a]) + margin);
        out.lower[a] = std::nextafter(lo, -inf);
        out.upper[a] = std::nextafter(hi, inf);
    }
    return out;
}

bool bounds_overlap(const Bounds3& a, const Bounds3& b) {
    for (int i = 0; i < 3; ++i) {
        if (a.lower[i] > b.upper[i] || a.upper[i] < b.lower[i]) return false;
    }
    return true;
}

Bounds3 join_bounds(const Bounds3& a, const Bounds3& b) {
    Bounds3 out{};
    for (int i = 0; i < 3; ++i) {
        out.lower[i] = std::min(a.lower[i], b.lower[i]);
        out.upper[i] = std::max(a.upper[i], b.upper[i]);
    }
    return out;
}
} // namespace

std::optional<Bounds3> conservative_influence_bounds(const sdf_engine::Edit& edit,
                                                     const Bounds3& geometry_bounds,
                                                     float threshold_band) {
    if (!std::isfinite(threshold_band) || threshold_band < 0.0f) return std::nullopt;
    bool valid_rot = false;
    const double rot_err = matrix_ortho_error(edit.transform, valid_rot);
    if (!valid_rot) return std::nullopt;

    double max_abs = 0.0;
    double extent = 0.0;
    for (int a = 0; a < 3; ++a) {
        const double lo = static_cast<double>(geometry_bounds.lower[a]);
        const double hi = static_cast<double>(geometry_bounds.upper[a]);
        if (!std::isfinite(lo) || !std::isfinite(hi) || lo > hi ||
            std::abs(lo) > max_cull_value || std::abs(hi) > max_cull_value) {
            return std::nullopt;
        }
        max_abs = std::max(max_abs, std::max(std::abs(lo), std::abs(hi)));
        extent = std::max(extent, hi - lo);
    }

    const double threshold = static_cast<double>(threshold_band) + static_cast<double>(edit.blend_radius_k);
    if (threshold > max_cull_value) return std::nullopt;

    const double eps = static_cast<double>(std::numeric_limits<float>::epsilon());
    const double scale_guard = (rot_err > 0.0) ? (3.05 * rot_err) : 0.0;
    const double margin = threshold * (1.0 + scale_guard) +
                          (scale_guard + 64.0 * eps) * (max_abs + extent) +
                          (rot_err > 0.0 ? 1e-5 : 1e-4);
    Bounds3 expanded = expand_bounds_margin(geometry_bounds, margin);
    for (int a = 0; a < 3; ++a) {
        if (!std::isfinite(expanded.lower[a]) || !std::isfinite(expanded.upper[a])) {
            return std::nullopt;
        }
    }
    return expanded;
}

BrickProgram::BrickProgram(std::span<const Edit> edits, std::span<const BrickInstruction> instructions,
                           float band, CullingMode mode)
    : mode_(mode), edits_(edits.begin(), edits.end()),
      instructions_(instructions.begin(), instructions.end()),
      band_(band), evaluation_band_(band),
      has_influence_bounds_(edits_.size()),
      has_local_bounds_(edits_.size()),
      all_local_bounds_(edits_.size(), Bounds3{{-1e20f, -1e20f, -1e20f}, {1e20f, 1e20f, 1e20f}}),
      edit_to_seqs_(edits_.size()),
      seq_to_group_(instructions.size(), UINT32_MAX) {
    if (!std::isfinite(band_) || band_ <= 0) {
        throw std::invalid_argument("Brick program requires a finite positive band");
    }

    std::vector<std::optional<Bounds3>> geometry;
    geometry.reserve(edits_.size());
    for (const auto& edit : edits_) geometry.push_back(validated_edit_bounds(edit));

    std::vector<Bounds3> local_bounds;
    local_bounds.reserve(edits_.size());
    for (std::size_t i = 0; i < edits_.size(); ++i) {
        if (!geometry[i]) continue;
        const auto local_infl = (mode_ == CullingMode::StrictExact)
            ? exact_influence_bounds(edits_[i], *geometry[i], 0.0f)
            : conservative_influence_bounds(edits_[i], *geometry[i], 0.0f);
        if (local_infl) {
            has_local_bounds_[i] = true;
            all_local_bounds_[i] = *local_infl;
            local_indexed_edits_.push_back(static_cast<uint32_t>(i));
            local_bounds.push_back(*local_infl);
        }
    }
    local_bvh_.build(local_bounds);

    unsigned depth = 0;
    std::vector<uint32_t> group_stack;
    group_stack.reserve(max_group_depth);
    for (uint32_t seq = 0; seq < static_cast<uint32_t>(instructions_.size()); ++seq) {
        const auto& instruction = instructions_[seq];
        switch (instruction.kind) {
        case BrickInstructionKind::Begin: {
            if (++depth > max_group_depth) {
                throw std::invalid_argument("Brick program exceeds the maximum group depth");
            }
            const uint32_t gid = static_cast<uint32_t>(groups_.size());
            GroupSpan g{};
            g.begin_seq = seq;
            g.parent_idx = group_stack.empty() ? UINT32_MAX : group_stack.back();
            groups_.push_back(g);
            group_stack.push_back(gid);
            seq_to_group_[seq] = gid;
            break;
        }
        case BrickInstructionKind::Edit: {
            const uint32_t ei = instruction.edit_index;
            if (ei >= edits_.size()) {
                throw std::invalid_argument("Unknown edit index in brick program");
            }
            validate_operation_scope(edits_[ei].op, depth);
            edit_to_seqs_[ei].push_back(seq);
            const uint32_t parent_gid = group_stack.empty() ? UINT32_MAX : group_stack.back();
            seq_to_group_[seq] = parent_gid;
            if (has_local_bounds_[ei]) {
                if (edits_[ei].op == Operation::Intersect) {
                    intersect_seqs_.emplace_back(seq, parent_gid);
                }
                if (parent_gid != UINT32_MAX) {
                    auto& cur = groups_[parent_gid];
                    cur.bounds = cur.has_bounds
                        ? join_bounds(cur.bounds, all_local_bounds_[ei])
                        : all_local_bounds_[ei];
                    cur.has_bounds = true;
                }
            } else {
                unindexed_seqs_.push_back(seq);
                if (parent_gid != UINT32_MAX) {
                    groups_[parent_gid].unbounded = true;
                }
            }
            break;
        }
        case BrickInstructionKind::End: {
            if (depth == 0) {
                throw std::invalid_argument("Unmatched group end in brick program");
            }
            validate_operation(instruction.op, instruction.blend, instruction.k);
            validate_operation_scope(instruction.op, --depth);
            const uint32_t gid = group_stack.back();
            group_stack.pop_back();
            groups_[gid].end_seq = seq;
            groups_[gid].is_intersect = (instruction.op == Operation::Intersect);
            groups_[gid].end_k = instruction.k;
            seq_to_group_[seq] = gid;
            if (!group_stack.empty()) {
                auto& parent = groups_[group_stack.back()];
                const auto& child = groups_[gid];
                if (child.unbounded) parent.unbounded = true;
                if (child.has_bounds) {
                    parent.bounds = parent.has_bounds
                        ? join_bounds(parent.bounds, child.bounds)
                        : child.bounds;
                    parent.has_bounds = true;
                }
            }
            break;
        }
        default:
            throw std::invalid_argument("Invalid source instruction in brick program");
        }
    }
    if (depth != 0) {
        throw std::invalid_argument("Unclosed group in brick program");
    }

    // Полоса хранения не может ограничивать промежуточное поле: следующий
    // профиль сочтёт дальнюю грань близкой и изменит форму. Резервируем каждый
    // исходный Edit/End, включая повторные ссылки, от конца к началу.
    // Однократное округление суммы не покрывает цепочку float-сложений Inset.
    for (auto it = instructions_.rbegin(); it != instructions_.rend(); ++it) {
        const float k = it->kind == BrickInstructionKind::Edit
            ? edits_[it->edit_index].blend_radius_k
            : it->kind == BrickInstructionKind::End ? it->k : 0;
        if (k == 0) continue;
        evaluation_band_ = std::nextafter(
            static_cast<float>(static_cast<double>(evaluation_band_) + static_cast<double>(k)),
            std::numeric_limits<float>::infinity());
        if (!std::isfinite(evaluation_band_)) {
            throw std::overflow_error("Brick program evaluation band exceeds float range");
        }
    }
}

void BrickProgram::ensure_global_bvh() const {
    std::call_once(bvh_once_, [&]() {
        std::vector<Bounds3> global_bounds;
        global_bounds.reserve(edits_.size());
        for (std::size_t i = 0; i < edits_.size(); ++i) {
            const auto geometry = validated_edit_bounds(edits_[i]);
            if (!geometry) continue;
            const auto global_infl = (mode_ == CullingMode::StrictExact)
                ? exact_influence_bounds(edits_[i], *geometry, evaluation_band_)
                : conservative_influence_bounds(edits_[i], *geometry, evaluation_band_);
            if (global_infl) {
                has_influence_bounds_[i] = true;
                indexed_edits_.push_back(static_cast<uint32_t>(i));
                global_bounds.push_back(*global_infl);
            }
        }
        bvh_.build(global_bounds);
    });
}

std::vector<BrickInstruction> BrickProgram::select(const Bounds3& region) const {
    if (!can_query_influence_bounds(region)) {
        return instructions_;
    }
    ensure_global_bvh();
    if (indexed_edits_.empty()) {
        return instructions_;
    }
    std::vector<bool> candidates(edits_.size());
    for (const auto index : bvh_.query(region)) {
        candidates[indexed_edits_[index]] = true;
    }

    std::vector<BrickInstruction> selected;
    for (const auto& instruction : instructions_) {
        if (instruction.kind != BrickInstructionKind::Edit ||
            !has_influence_bounds_[instruction.edit_index] || candidates[instruction.edit_index]) {
            selected.push_back(instruction);
        } else if (edits_[instruction.edit_index].op == Operation::Intersect) {
            // Дальний Intersect сбрасывает только текущую группу. Следующие правки
            // и её End по-прежнему участвуют в вычислении, включая смешивание End.
            selected.push_back({BrickInstructionKind::ResetToPositiveBand});
        }
    }
    return selected;
}

namespace {

inline float bp_next_up2(float x) noexcept {
    if (!std::isfinite(x)) return x;
    constexpr float inf = std::numeric_limits<float>::infinity();
    return std::nextafter(std::nextafter(x, inf), inf);
}

inline float bp_next_dn2(float x) noexcept {
    if (!std::isfinite(x)) return x;
    constexpr float inf = std::numeric_limits<float>::infinity();
    return std::nextafter(std::nextafter(x, -inf), -inf);
}

inline void apply_interval_op(Operation op, BlendMode blend, float& a_lo, float& a_hi,
                              float b_lo, float b_hi, float k) noexcept {
    if (op == Operation::Replace) return;
    float nlo = a_lo;
    float nhi = a_hi;
    if (op == Operation::Union || op == Operation::Intersect) {
        nlo = apply_operation(op, blend, a_lo, b_lo, k);
        nhi = apply_operation(op, blend, a_hi, b_hi, k);
    } else {
        nlo = apply_operation(op, blend, a_lo, b_hi, k);
        nhi = apply_operation(op, blend, a_hi, b_lo, k);
    }
    a_lo = std::clamp(bp_next_dn2(std::min(nlo, nhi)), -1.0e20f, 1.0e20f);
    a_hi = std::clamp(bp_next_up2(std::max(nlo, nhi)), -1.0e20f, 1.0e20f);
}

inline float box_box_l2_dist(const Bounds3& a, const Bounds3& b) noexcept {
    const float dx = std::max({b.lower[0] - a.upper[0], a.lower[0] - b.upper[0], 0.0f});
    const float dy = std::max({b.lower[1] - a.upper[1], a.lower[1] - b.upper[1], 0.0f});
    const float dz = std::max({b.lower[2] - a.upper[2], a.lower[2] - b.upper[2], 0.0f});
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

} // namespace

SelectedBrickProgram BrickProgram::select_local(const Bounds3& region) const {
    if (!can_query_influence_bounds(region) || local_indexed_edits_.empty()) {
        return {instructions_, evaluation_band_};
    }

    double region_abs = 0.0;
    for (int a = 0; a < 3; ++a) {
        region_abs = std::max(region_abs, std::max(std::abs(double(region.lower[a])), std::abs(double(region.upper[a]))));
    }

    const float cell[3]{
        (region.upper[0] - region.lower[0]) * 0.25f,
        (region.upper[1] - region.lower[1]) * 0.25f,
        (region.upper[2] - region.lower[2]) * 0.25f,
    };
    const float r_S = 0.5f * std::sqrt(cell[0] * cell[0] + cell[1] * cell[1] + cell[2] * cell[2]);

    struct CandTok {
        uint32_t sort_key;
        BrickInstruction ins;
        uint32_t group_idx;
        bool overlaps_q;
    };

    float w_pos_cur = band_;
    float w_neg_cur = band_;
    float w_query_cur = band_;
    const double eps = static_cast<double>(std::numeric_limits<float>::epsilon());
    const float ortho_scale = 1.0f + 3.05f * static_cast<float>(max_conservative_ortho_err);

    std::vector<uint8_t> cand_edit_hit(edits_.size(), 0u);
    std::vector<uint32_t> hit_edit_list;
    std::vector<CandTok> cands;

    for (int iter = 0; iter < 8; ++iter) {
        const float w_query = std::max(w_query_cur, std::max(w_pos_cur, w_neg_cur));
        const double q_margin = static_cast<double>(w_query) * (1.0 + 3.05 * max_conservative_ortho_err) +
                                64.0 * eps * (region_abs + static_cast<double>(w_query)) + 1e-4;
        const Bounds3 q = expand_bounds_margin(region, q_margin);
        if (!can_query_influence_bounds(q)) {
            return {instructions_, evaluation_band_};
        }

        for (const uint32_t ei : hit_edit_list) cand_edit_hit[ei] = 0u;
        hit_edit_list.clear();
        cands.clear();

        for (const auto idx : local_bvh_.query(q)) {
            const uint32_t ei = local_indexed_edits_[idx];
            if (!cand_edit_hit[ei]) {
                cand_edit_hit[ei] = 1u;
                hit_edit_list.push_back(ei);
                for (const uint32_t seq : edit_to_seqs_[ei]) {
                    cands.push_back({(seq << 2) | 1u, instructions_[seq], seq_to_group_[seq], true});
                }
            }
        }
        for (const uint32_t seq : unindexed_seqs_) {
            cands.push_back({(seq << 2) | 1u, instructions_[seq], seq_to_group_[seq], true});
        }

        auto grp_overlaps_q = [&](const GroupSpan& g) -> bool {
            if (g.unbounded) return true;
            if (!g.has_bounds) return false;
            if (g.end_k <= 0.0f) {
                return bounds_overlap(g.bounds, q);
            }
            const double ek = static_cast<double>(g.end_k) * static_cast<double>(ortho_scale) + 1e-4;
            return bounds_overlap(expand_bounds_margin(g.bounds, ek), q);
        };
        auto grp_is_kept = [&](uint32_t gid) -> bool {
            uint32_t cur = gid;
            for (unsigned d = 0; d < max_group_depth && cur != UINT32_MAX; ++d) {
                const auto& g = groups_[cur];
                if (grp_overlaps_q(g)) return true;
                const auto& end_ins = instructions_[g.end_seq];
                if (!(g.end_k > 0.0f && (end_ins.op == Operation::Difference || end_ins.op == Operation::Inset))) {
                    return false;
                }
                cur = g.parent_idx;
            }
            return (cur == UINT32_MAX);
        };

        for (uint32_t gid = 0; gid < static_cast<uint32_t>(groups_.size()); ++gid) {
            const auto& g = groups_[gid];
            const bool overlaps = grp_overlaps_q(g);
            bool emit_pair = overlaps;
            bool emit_reset = false;
            if (!overlaps) {
                const bool p_kept = grp_is_kept(g.parent_idx);
                const auto& end_ins = instructions_[g.end_seq];
                if (g.is_intersect && p_kept) {
                    emit_reset = true;
                } else if (g.end_k > 0.0f && p_kept &&
                           (end_ins.op == Operation::Difference || end_ins.op == Operation::Inset)) {
                    emit_pair = true;
                }
            }
            if (emit_pair) {
                cands.push_back({(g.begin_seq << 2) | 0u, instructions_[g.begin_seq], gid, overlaps});
                cands.push_back({(g.end_seq << 2) | 2u, instructions_[g.end_seq], gid, overlaps});
            } else if (emit_reset) {
                cands.push_back({(g.begin_seq << 2) | 3u, {BrickInstructionKind::ResetToPositiveBand}, gid, false});
            }
        }

        for (const auto& [iseq, pgid] : intersect_seqs_) {
            const uint32_t ei = instructions_[iseq].edit_index;
            if (!cand_edit_hit[ei] && grp_is_kept(pgid)) {
                cands.push_back({(iseq << 2) | 3u, {BrickInstructionKind::ResetToPositiveBand}, pgid, false});
            }
        }

        std::sort(cands.begin(), cands.end(), [](const CandTok& a, const CandTok& b) {
            return a.sort_key < b.sort_key;
        });

        const size_t M = cands.size();
        std::vector<uint8_t> global_alive(M, 0u);
        std::vector<uint8_t> global_reset(M, 0u);
        std::vector<uint8_t> local_alive(M, 0u);
        std::vector<uint8_t> local_reset(M, 0u);
        std::vector<uint8_t> grow_pos(M, 0u);
        std::vector<uint8_t> grow_neg(M, 0u);
        std::vector<uint8_t> empty_grp_expand(M, 0u);
        std::vector<float> tok_b_lo(M, -1.0e20f);
        std::vector<float> tok_b_hi(M, 1.0e20f);

        float w_pos_next = band_;
        float w_neg_next = band_;
        float w_query_next = band_;

        for (uint32_t gi = 0; gi < 64u; ++gi) {
            const uint32_t gx = gi & 3u;
            const uint32_t gy = (gi >> 2) & 3u;
            const uint32_t gz = gi >> 4;
            const Bounds3 sub{
                {region.lower[0] + float(gx) * cell[0],
                 region.lower[1] + float(gy) * cell[1],
                 region.lower[2] + float(gz) * cell[2]},
                {region.lower[0] + float(gx + 1u) * cell[0],
                 region.lower[1] + float(gy + 1u) * cell[1],
                 region.lower[2] + float(gz + 1u) * cell[2]}
            };
            const Vec3 s_center(
                0.5f * (sub.lower[0] + sub.upper[0]),
                0.5f * (sub.lower[1] + sub.upper[1]),
                0.5f * (sub.lower[2] + sub.upper[2]));
            float max_abs_s = 0.0f;
            for (int a = 0; a < 3; ++a) {
                max_abs_s = std::max(max_abs_s, std::max(std::abs(sub.lower[a]), std::abs(sub.upper[a])));
            }
            const float guard_s = std::max(1e-4f, 64.0f * float(eps) * max_abs_s);
            const float lip_err = bp_next_up2(r_S * ortho_scale + guard_s);

            std::fill(local_alive.begin(), local_alive.end(), 0u);
            std::fill(local_reset.begin(), local_reset.end(), 0u);
            std::fill(grow_pos.begin(), grow_pos.end(), 0u);
            std::fill(grow_neg.begin(), grow_neg.end(), 0u);
            std::fill(empty_grp_expand.begin(), empty_grp_expand.end(), 0u);
            std::fill(tok_b_lo.begin(), tok_b_lo.end(), -1.0e20f);
            std::fill(tok_b_hi.begin(), tok_b_hi.end(), 1.0e20f);

            std::array<float, max_group_depth + 1> a_lo{};
            std::array<float, max_group_depth + 1> a_hi{};
            std::array<float, max_group_depth + 1> wpos_d{};
            std::array<float, max_group_depth + 1> wneg_d{};
            std::array<size_t, max_group_depth + 1> begin_tok{};
            std::array<uint8_t, max_group_depth + 1> grp_live{};
            std::array<uint8_t, max_group_depth + 1> grp_reset{};

            unsigned d = 0;
            a_lo[0] = 1.0e20f;
            a_hi[0] = 1.0e20f;
            wpos_d[0] = w_pos_cur;
            wneg_d[0] = w_neg_cur;

            for (size_t i = 0; i < M; ++i) {
                const auto& tok = cands[i];
                if (tok.ins.kind == BrickInstructionKind::Begin) {
                    if (d < max_group_depth) {
                        ++d;
                        a_lo[d] = 1.0e20f;
                        a_hi[d] = 1.0e20f;
                        begin_tok[d] = i;
                        grp_live[d] = 0u;
                        grp_reset[d] = 0u;
                        const auto& g = groups_[tok.group_idx];
                        const auto& end_ins = instructions_[g.end_seq];
                        if (end_ins.op == Operation::Difference || end_ins.op == Operation::Inset) {
                            wpos_d[d] = bp_next_up2(wneg_d[d - 1] + g.end_k);
                            wneg_d[d] = bp_next_up2(wpos_d[d - 1] + g.end_k);
                        } else {
                            wpos_d[d] = bp_next_up2(wpos_d[d - 1] + g.end_k);
                            wneg_d[d] = bp_next_up2(wneg_d[d - 1] + g.end_k);
                        }
                    }
                } else if (tok.ins.kind == BrickInstructionKind::ResetToPositiveBand) {
                    a_lo[d] = 1.0e20f;
                    a_hi[d] = 1.0e20f;
                    grp_reset[d] = 1u;
                    local_reset[i] = 1u;
                    global_reset[i] = 1u;
                } else if (tok.ins.kind == BrickInstructionKind::Edit) {
                    const uint32_t ei = tok.ins.edit_index;
                    const auto& e = edits_[ei];
                    const float ek = e.blend_radius_k;
                    float L2 = 0.0f;
                    float b_lo = -1.0e20f;
                    if (has_local_bounds_[ei]) {
                        L2 = box_box_l2_dist(sub, all_local_bounds_[ei]);
                        if (L2 > guard_s) {
                            b_lo = bp_next_dn2(ek + std::max(0.0f, (L2 - guard_s) / ortho_scale));
                        }
                    }

                    if (e.op == Operation::Union) {
                        if (b_lo >= bp_next_up2(std::min(a_hi[d], wpos_d[d]) + ek)) continue;
                    } else if (e.op == Operation::Difference) {
                        if (b_lo >= bp_next_up2(std::min(-a_lo[d], wneg_d[d]) + ek)) continue;
                    } else if (e.op == Operation::Inset) {
                        if (ek <= 0.0f || b_lo >= bp_next_up2(std::min(-a_lo[d], wneg_d[d]) + ek)) continue;
                    } else if (e.op == Operation::Replace) {
                        continue;
                    } else { // Intersect
                        if (b_lo >= bp_next_up2(std::max(a_hi[d], wpos_d[d]) + ek)) {
                            a_lo[d] = 1.0e20f;
                            a_hi[d] = 1.0e20f;
                            local_reset[i] = 1u;
                            global_reset[i] = 1u;
                            grp_reset[d] = 1u;
                            continue;
                        }
                    }

                    float b_lo_eval = -1.0e20f;
                    float b_hi = 1.0e20f;
                    if (has_local_bounds_[ei]) {
                        const float d_c = eval_primitive_world_edit(e.type, s_center, e.transform, e.params, e._pad[2]);
                        b_hi = std::min(1.0e20f, bp_next_up2(d_c + lip_err));
                        b_lo_eval = std::max(b_lo, bp_next_dn2(d_c - lip_err));
                        if ((e._pad[2] & sdf_engine::SDF_EDIT_SHELL_MASK) == 0u &&
                            (e.type == PrimitiveType::Box || e.type == PrimitiveType::RoundedBox) &&
                            L2 <= guard_s && b_hi > band_) {
                            float mx8 = -1.0e20f;
                            for (int c = 0; c < 8; ++c) {
                                const Vec3 pt(
                                    (c & 1) ? sub.upper[0] : sub.lower[0],
                                    (c & 2) ? sub.upper[1] : sub.lower[1],
                                    (c & 4) ? sub.upper[2] : sub.lower[2]);
                                mx8 = std::max(mx8, eval_primitive_world(e.type, pt, e.transform, e.params));
                            }
                            b_hi = std::min(b_hi, bp_next_up2(mx8 + guard_s));
                        }
                        if (e.op == Operation::Intersect && b_hi <= bp_next_dn2(a_lo[d] - ek)) {
                            continue;
                        }
                    }

                    local_alive[i] = 1u;
                    global_alive[i] = 1u;
                    grp_live[d] = 1u;
                    tok_b_lo[i] = b_lo_eval;
                    tok_b_hi[i] = b_hi;
                    if (ek > 0.0f) {
                        if (e.op == Operation::Union) {
                            grow_pos[i] = (d == 0) ? (a_hi[0] > -band_ ? 1u : 0u) : 1u;
                        } else {
                            grow_neg[i] = (d == 0) ? (a_lo[0] < band_ ? 1u : 0u) : 1u;
                        }
                    }
                    apply_interval_op(e.op, e.blend, a_lo[d], a_hi[d], b_lo_eval, b_hi, ek);
                } else if (tok.ins.kind == BrickInstructionKind::End) {
                    if (d == 0) continue;
                    const float op_lo = a_lo[d];
                    const float op_hi = a_hi[d];
                    const bool has_content = (grp_live[d] != 0u) || (grp_reset[d] != 0u);
                    const size_t btok = begin_tok[d];
                    --d;

                    if (!has_content) {
                        if (tok.ins.op == Operation::Intersect) {
                            a_lo[d] = 1.0e20f;
                            a_hi[d] = 1.0e20f;
                            local_reset[i] = 1u;
                            global_reset[i] = 1u;
                            grp_reset[d] = 1u;
                        } else {
                            const auto& g = groups_[tok.group_idx];
                            if (g.has_bounds && g.end_k > 0.0f && tok.overlaps_q) {
                                empty_grp_expand[i] = 1u;
                            }
                        }
                        continue;
                    }

                    const Operation op_g = tok.ins.op;
                    const float kg = tok.ins.k;
                    if (op_g == Operation::Union) {
                        if (op_lo >= bp_next_up2(std::min(a_hi[d], wpos_d[d]) + kg)) continue;
                    } else if (op_g == Operation::Difference) {
                        if (op_lo >= bp_next_up2(std::min(-a_lo[d], wneg_d[d]) + kg)) continue;
                    } else if (op_g == Operation::Inset) {
                        if (kg <= 0.0f || op_lo >= bp_next_up2(std::min(-a_lo[d], wneg_d[d]) + kg)) continue;
                    } else if (op_g == Operation::Replace) {
                        continue;
                    } else { // Intersect
                        if (op_lo >= bp_next_up2(std::max(a_hi[d], wpos_d[d]) + kg)) {
                            a_lo[d] = 1.0e20f;
                            a_hi[d] = 1.0e20f;
                            local_reset[i] = 1u;
                            global_reset[i] = 1u;
                            grp_reset[d] = 1u;
                            continue;
                        }
                        if (op_hi <= bp_next_dn2(a_lo[d] - kg)) continue;
                    }

                    local_alive[btok] = 1u;
                    local_alive[i] = 1u;
                    global_alive[btok] = 1u;
                    global_alive[i] = 1u;
                    grp_live[d] = 1u;
                    tok_b_lo[i] = op_lo;
                    tok_b_hi[i] = op_hi;
                    if (kg > 0.0f) {
                        if (op_g == Operation::Union) {
                            grow_pos[i] = (d == 0) ? (a_hi[0] > -band_ ? 1u : 0u) : 1u;
                        } else {
                            grow_neg[i] = (d == 0) ? (a_lo[0] < band_ ? 1u : 0u) : 1u;
                        }
                    }
                    apply_interval_op(op_g, tok.ins.blend, a_lo[d], a_hi[d], op_lo, op_hi, kg);
                }
            }

            // Backward sensitivity pass for (w_pos, w_neg) on S_gi
            std::array<float, max_group_depth + 1> wp{};
            std::array<float, max_group_depth + 1> wn{};
            wp[0] = band_;
            wn[0] = band_;
            float wp_peak = band_;
            float wn_peak = band_;
            float q_peak = band_;
            float stack_k = 0.0f;
            uint32_t swap_bits = 0u;
            uint32_t swap_parity = 0u;
            unsigned bd = 0;
            unsigned skip_d = 0;

            for (size_t ri = M; ri-- > 0;) {
                const auto& tok = cands[ri];
                if (tok.ins.kind == BrickInstructionKind::End) {
                    if (skip_d > 0) {
                        ++skip_d;
                        continue;
                    }
                    if (!local_alive[ri]) {
                        if (empty_grp_expand[ri]) {
                            const float kg = tok.ins.k;
                            if (tok.ins.op == Operation::Union) {
                                const float lim = bp_next_up2(wp[bd] + kg);
                                if (lim > wp[bd]) {
                                    if (bd > 0u) {
                                        q_peak = std::max(q_peak, lim);
                                        const float p_need = bp_next_up2(std::max(band_, lim - stack_k) + std::max(0.0f, lim) * 1e-6f);
                                        if (swap_parity != 0u) wn_peak = std::max(wn_peak, p_need);
                                        else wp_peak = std::max(wp_peak, p_need);
                                    }
                                    wp[bd] = lim;
                                }
                            } else {
                                const float lim = bp_next_up2(wn[bd] + kg);
                                if (lim > wn[bd]) {
                                    if (bd > 0u) {
                                        q_peak = std::max(q_peak, lim);
                                        const float p_need = bp_next_up2(std::max(band_, lim - stack_k) + std::max(0.0f, lim) * 1e-6f);
                                        if (swap_parity != 0u) wp_peak = std::max(wp_peak, p_need);
                                        else wn_peak = std::max(wn_peak, p_need);
                                    }
                                    wn[bd] = lim;
                                }
                            }
                        }
                        skip_d = 1;
                        continue;
                    }
                    if (bd < max_group_depth) {
                        const float wp_p = wp[bd];
                        const float wn_p = wn[bd];
                        const float kg = tok.ins.k;
                        const Operation op_g = tok.ins.op;
                        if (kg > 0.0f) {
                            if (op_g == Operation::Union) {
                                if (grow_pos[ri] && tok_b_lo[ri] < bp_next_up2(wp[bd] + kg)) {
                                    const float cap = (tok.ins.blend != BlendMode::InvertedRound && tok_b_hi[ri] < 1.0e19f)
                                        ? std::min(bp_next_up2(wp[bd] + kg), bp_next_up2(tok_b_hi[ri] + kg))
                                        : bp_next_up2(wp[bd] + kg);
                                    if (cap > wp[bd]) {
                                        if (bd > 0u) {
                                            q_peak = std::max(q_peak, cap);
                                            const float p_need = bp_next_up2(std::max(band_, cap - stack_k) + std::max(0.0f, cap) * 1e-6f);
                                            if (swap_parity != 0u) wn_peak = std::max(wn_peak, p_need);
                                            else wp_peak = std::max(wp_peak, p_need);
                                        }
                                        wp[bd] = cap;
                                    }
                                }
                            } else if (op_g != Operation::Replace) {
                                if ((grow_neg[ri] && tok_b_lo[ri] < bp_next_up2(wn[bd] + kg)) || op_g == Operation::Inset) {
                                    const float cap = (op_g != Operation::Inset && op_g != Operation::Intersect &&
                                                       tok.ins.blend != BlendMode::InvertedRound && tok_b_hi[ri] < 1.0e19f)
                                        ? std::min(bp_next_up2(wn[bd] + kg), bp_next_up2(tok_b_hi[ri] + kg))
                                        : bp_next_up2(wn[bd] + kg);
                                    if (cap > wn[bd]) {
                                        if (bd > 0u) {
                                            q_peak = std::max(q_peak, cap);
                                            const float p_need = bp_next_up2(std::max(band_, cap - stack_k) + std::max(0.0f, cap) * 1e-6f);
                                            if (swap_parity != 0u) wp_peak = std::max(wp_peak, p_need);
                                            else wn_peak = std::max(wn_peak, p_need);
                                        }
                                        wn[bd] = cap;
                                    }
                                }
                            }
                        }
                        ++bd;
                        stack_k += std::max(0.0f, kg);
                        if (op_g == Operation::Difference || op_g == Operation::Inset) {
                            wp[bd] = bp_next_up2(wn_p + kg);
                            wn[bd] = bp_next_up2(wp_p + kg);
                            swap_bits |= (1u << bd);
                            swap_parity ^= 1u;
                        } else {
                            wp[bd] = bp_next_up2(wp_p + kg);
                            wn[bd] = bp_next_up2(wn_p + kg);
                            swap_bits &= ~(1u << bd);
                        }
                    }
                } else if (tok.ins.kind == BrickInstructionKind::Begin) {
                    if (skip_d > 0) {
                        --skip_d;
                        continue;
                    }
                    if (bd > 0) {
                        const float kg = std::max(0.0f, groups_[tok.group_idx].end_k);
                        stack_k = std::max(0.0f, stack_k - kg);
                        if ((swap_bits & (1u << bd)) != 0u) {
                            swap_bits &= ~(1u << bd);
                            swap_parity ^= 1u;
                        }
                        --bd;
                    }
                } else if (tok.ins.kind == BrickInstructionKind::Edit) {
                    if (skip_d > 0 || !local_alive[ri]) continue;
                    const auto& e = edits_[tok.ins.edit_index];
                    const float ek = e.blend_radius_k;
                    if (ek > 0.0f) {
                        if (e.op == Operation::Union) {
                            if (grow_pos[ri] && tok_b_lo[ri] < bp_next_up2(wp[bd] + ek)) {
                                const float cap = (e.blend != BlendMode::InvertedRound && tok_b_hi[ri] < 1.0e19f)
                                    ? std::min(bp_next_up2(wp[bd] + ek), bp_next_up2(tok_b_hi[ri] + ek))
                                    : bp_next_up2(wp[bd] + ek);
                                if (cap > wp[bd]) {
                                    if (bd > 0u) {
                                        q_peak = std::max(q_peak, cap);
                                        const float p_need = bp_next_up2(std::max(band_, cap - stack_k) + std::max(0.0f, cap) * 1e-6f);
                                        if (swap_parity != 0u) wn_peak = std::max(wn_peak, p_need);
                                        else wp_peak = std::max(wp_peak, p_need);
                                    }
                                    wp[bd] = cap;
                                }
                            }
                        } else if (e.op != Operation::Replace) {
                            if ((grow_neg[ri] && tok_b_lo[ri] < bp_next_up2(wn[bd] + ek)) || e.op == Operation::Inset) {
                                const float cap = (e.op != Operation::Inset && e.op != Operation::Intersect &&
                                                   e.blend != BlendMode::InvertedRound && tok_b_hi[ri] < 1.0e19f)
                                    ? std::min(bp_next_up2(wn[bd] + ek), bp_next_up2(tok_b_hi[ri] + ek))
                                    : bp_next_up2(wn[bd] + ek);
                                if (cap > wn[bd]) {
                                    if (bd > 0u) {
                                        q_peak = std::max(q_peak, cap);
                                        const float p_need = bp_next_up2(std::max(band_, cap - stack_k) + std::max(0.0f, cap) * 1e-6f);
                                        if (swap_parity != 0u) wp_peak = std::max(wp_peak, p_need);
                                        else wn_peak = std::max(wn_peak, p_need);
                                    }
                                    wn[bd] = cap;
                                }
                            }
                        }
                    }
                }
            }

            wp_peak = std::max(wp_peak, wp[0]);
            wn_peak = std::max(wn_peak, wn[0]);
            q_peak = std::max(q_peak, std::max(wp_peak, wn_peak));
            w_pos_next = std::max(w_pos_next, wp_peak);
            w_neg_next = std::max(w_neg_next, wn_peak);
            w_query_next = std::max(w_query_next, q_peak);
        }

        if (w_pos_next <= w_pos_cur && w_neg_next <= w_neg_cur && w_query_next <= w_query_cur) {
            std::vector<BrickInstruction> selected;
            selected.reserve(M);
            std::array<uint8_t, max_group_depth + 1> grp_kept{};
            unsigned sd = 0;
            for (size_t i = 0; i < M; ++i) {
                const auto kind = cands[i].ins.kind;
                if (kind == BrickInstructionKind::Begin) {
                    const bool keep = (global_alive[i] != 0u) && (sd == 0u || grp_kept[sd - 1u] != 0u);
                    if (sd < max_group_depth) grp_kept[sd++] = keep ? 1u : 0u;
                    if (keep) selected.push_back(cands[i].ins);
                } else if (kind == BrickInstructionKind::End) {
                    if (sd > 0u) --sd;
                    const bool parent_ok = (sd == 0u || grp_kept[sd - 1u] != 0u);
                    if (parent_ok) {
                        if (global_alive[i]) {
                            selected.push_back(cands[i].ins);
                        } else if (global_reset[i] && sd > 0u) {
                            selected.push_back({BrickInstructionKind::ResetToPositiveBand});
                        }
                    }
                } else if (kind == BrickInstructionKind::Edit) {
                    if (sd == 0u || grp_kept[sd - 1u] != 0u) {
                        if (global_alive[i]) {
                            selected.push_back(cands[i].ins);
                        } else if (global_reset[i] && sd > 0u) {
                            selected.push_back({BrickInstructionKind::ResetToPositiveBand});
                        }
                    }
                } else if (kind == BrickInstructionKind::ResetToPositiveBand) {
                    if (sd > 0u && grp_kept[sd - 1u] != 0u && global_reset[i]) {
                        selected.push_back({BrickInstructionKind::ResetToPositiveBand});
                    }
                }
            }
            return {std::move(selected), std::max(w_query_cur, std::max(w_pos_cur, w_neg_cur))};
        }
        w_pos_cur = std::max(w_pos_cur, w_pos_next);
        w_neg_cur = std::max(w_neg_cur, w_neg_next);
        w_query_cur = std::max(w_query_cur, w_query_next);
    }

    return {instructions_, evaluation_band_};
}

float BrickProgram::eval_full(Vec3 point) const {
    return eval_selected_with_band(instructions_, evaluation_band_, point);
}

float BrickProgram::eval_selected(std::span<const BrickInstruction> selected, Vec3 point) const {
    return eval_selected_with_band(selected, evaluation_band_, point);
}

float BrickProgram::eval_selected_with_band(std::span<const BrickInstruction> selected, float eval_band, Vec3 point) const {
    if (!std::isfinite(eval_band) || eval_band < band_) {
        throw std::invalid_argument("Evaluation band must be finite and >= output band");
    }
    const float seed = std::max(1.0e20f, eval_band);
    std::array<float, max_group_depth + 1> fields;
    unsigned depth = 0;
    fields[depth] = seed;
    const auto apply = [this, &fields, &depth](Operation op, BlendMode blend, float operand, float k) {
        const float result = apply_operation(op, blend, fields[depth], operand, k);
        if (std::isnan(operand) || std::isnan(result)) {
            throw std::domain_error("NaN in brick program evaluation");
        }
        fields[depth] = result;
    };

    for (const auto& instruction : selected) {
        switch (instruction.kind) {
        case BrickInstructionKind::Begin:
            if (depth == max_group_depth) {
                throw std::invalid_argument("Brick program exceeds the maximum group depth");
            }
            fields[++depth] = seed;
            break;
        case BrickInstructionKind::Edit: {
            if (instruction.edit_index >= edits_.size()) {
                throw std::invalid_argument("Unknown edit index in brick program");
            }
            const auto& edit = edits_[instruction.edit_index];
            validate_operation_scope(edit.op, depth);
            const float operand = eval_primitive_world_edit(edit.type, point, edit.transform, edit.params, edit._pad[2]);
            apply(edit.op, edit.blend, operand, edit.blend_radius_k);
            break;
        }
        case BrickInstructionKind::End: {
            if (depth == 0) {
                throw std::invalid_argument("Unmatched group end in brick program");
            }
            validate_operation(instruction.op, instruction.blend, instruction.k);
            const float operand = fields[depth--];
            validate_operation_scope(instruction.op, depth);
            apply(instruction.op, instruction.blend, operand, instruction.k);
            break;
        }
        case BrickInstructionKind::ResetToPositiveBand:
            if (depth == 0) {
                throw std::invalid_argument("Intersect reset requires a group");
            }
            fields[depth] = seed;
            break;
        default:
            throw std::invalid_argument("Invalid selected instruction in brick program");
        }
    }
    if (depth != 0) {
        throw std::invalid_argument("Unclosed group in brick program");
    }
    return std::clamp(fields[0], -band_, band_);
}

} // namespace sdf
