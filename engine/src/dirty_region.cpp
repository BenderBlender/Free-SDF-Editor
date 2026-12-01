#include "dirty_region.h"
#include "brick_program.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace sdf {
namespace {

bool valid_finite_box(const Bounds3& b) noexcept {
    for (int a = 0; a < 3; ++a) {
        if (!std::isfinite(b.lower[a]) || !std::isfinite(b.upper[a]) || b.lower[a] > b.upper[a]) {
            return false;
        }
    }
    return true;
}

bool boxes_overlap_or_touch(const Bounds3& a, const Bounds3& b, float slack = 0.0f) noexcept {
    return a.upper[0] + slack >= b.lower[0] && b.upper[0] + slack >= a.lower[0] &&
           a.upper[1] + slack >= b.lower[1] && b.upper[1] + slack >= a.lower[1] &&
           a.upper[2] + slack >= b.lower[2] && b.upper[2] + slack >= a.lower[2];
}

Bounds3 merge_boxes(const Bounds3& a, const Bounds3& b) noexcept {
    Bounds3 out;
    for (int i = 0; i < 3; ++i) {
        out.lower[i] = std::min(a.lower[i], b.lower[i]);
        out.upper[i] = std::max(a.upper[i], b.upper[i]);
    }
    return out;
}

double box_volume(const Bounds3& b) noexcept {
    const double dx = std::max(0.0, static_cast<double>(b.upper[0]) - static_cast<double>(b.lower[0]));
    const double dy = std::max(0.0, static_cast<double>(b.upper[1]) - static_cast<double>(b.lower[1]));
    const double dz = std::max(0.0, static_cast<double>(b.upper[2]) - static_cast<double>(b.lower[2]));
    return dx * dy * dz;
}

} // namespace

std::optional<Bounds3> edit_influence_bounds0(const sdf_engine::Edit& edit) {
    try {
        const Bounds3 geom = primitive_bounds(edit.type, edit.transform, edit.params);
        return conservative_influence_bounds(edit, geom, 0.0f);
    } catch (const std::invalid_argument&) {
        return std::nullopt;
    } catch (const std::overflow_error&) {
        return std::nullopt;
    }
}

void DirtyRegion::clear() noexcept {
    full_dirty_ = false;
    boxes_.clear();
}

void DirtyRegion::mark_full_dirty() noexcept {
    full_dirty_ = true;
    boxes_.clear();
}

void DirtyRegion::add_box(const Bounds3& box) {
    if (full_dirty_) return;
    if (!valid_finite_box(box)) {
        mark_full_dirty();
        return;
    }

    Bounds3 cur = box;
    bool merged_any = true;
    while (merged_any) {
        merged_any = false;
        for (size_t i = 0; i < boxes_.size(); ++i) {
            if (boxes_overlap_or_touch(cur, boxes_[i], 1e-3f)) {
                const Bounds3 merged = merge_boxes(cur, boxes_[i]);
                const double v_cur = box_volume(cur);
                const double v_other = box_volume(boxes_[i]);
                const double v_merged = box_volume(merged);
                const bool contains = (v_merged <= std::max(v_cur, v_other) * (1.0 + 1e-6) + 1e-9);
                const bool efficient = contains || (v_merged <= 1.50 * (v_cur + v_other) + 1e-4);
                if (efficient) {
                    cur = merged;
                    boxes_[i] = boxes_.back();
                    boxes_.pop_back();
                    merged_any = true;
                    break;
                }
            }
        }
    }
    boxes_.push_back(cur);

    // Ограничиваем число боксов через слияние пары с минимальным увеличением объёма.
    while (boxes_.size() > max_coalesced_boxes) {
        size_t best_a = 0;
        size_t best_b = 1;
        double best_waste = std::numeric_limits<double>::infinity();
        for (size_t i = 0; i < boxes_.size(); ++i) {
            const double va = box_volume(boxes_[i]);
            for (size_t j = i + 1; j < boxes_.size(); ++j) {
                const Bounds3 m = merge_boxes(boxes_[i], boxes_[j]);
                const double waste = box_volume(m) - va - box_volume(boxes_[j]);
                if (waste < best_waste) {
                    best_waste = waste;
                    best_a = i;
                    best_b = j;
                }
            }
        }
        boxes_[best_a] = merge_boxes(boxes_[best_a], boxes_[best_b]);
        boxes_[best_b] = boxes_.back();
        boxes_.pop_back();
    }
}

void DirtyRegion::add_edit_change(const std::optional<Bounds3>& old_bounds,
                                  const std::optional<Bounds3>& new_bounds,
                                  bool involves_intersect,
                                  const std::optional<Bounds3>& parent_group_bounds) {
    if (full_dirty_) return;
    if (!old_bounds && !new_bounds) {
        mark_full_dirty();
        return;
    }
    // Если одна из версий правки неограниченная или это Intersect без ограниченной родительской рамки,
    // область влияния охватывает всю сцену.
    if ((!old_bounds && new_bounds) || (old_bounds && !new_bounds)) {
        mark_full_dirty();
        return;
    }
    if (old_bounds) add_box(*old_bounds);
    if (new_bounds) add_box(*new_bounds);
    if (involves_intersect) {
        if (!parent_group_bounds) {
            mark_full_dirty();
            return;
        }
        add_box(*parent_group_bounds);
    }
}

float DirtyRegion::dirty_volume_ratio(const Bounds3& domain_bounds) const noexcept {
    if (full_dirty_) return 1.0f;
    if (boxes_.empty()) return 0.0f;
    if (!valid_finite_box(domain_bounds)) return 1.0f;
    const double dom_vol = box_volume(domain_bounds);
    if (!(dom_vol > 0.0)) return 1.0f;

    double dirty_sum = 0.0;
    for (const auto& b : boxes_) {
        Bounds3 clipped;
        bool non_empty = true;
        for (int a = 0; a < 3; ++a) {
            clipped.lower[a] = std::max(b.lower[a], domain_bounds.lower[a]);
            clipped.upper[a] = std::min(b.upper[a], domain_bounds.upper[a]);
            if (clipped.lower[a] >= clipped.upper[a]) non_empty = false;
        }
        if (non_empty) dirty_sum += box_volume(clipped);
    }
    return static_cast<float>(std::min(1.0, dirty_sum / dom_vol));
}

} // namespace sdf
