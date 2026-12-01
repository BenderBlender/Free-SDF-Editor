#include "edit_bvh.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <utility>

namespace sdf {
namespace {
constexpr uint32_t leaf_capacity = 8;
constexpr int bin_count = 12;
constexpr uint32_t no_parent = UINT32_MAX;

void validate(const Bounds3& box) {
    for (int i = 0; i < 3; ++i)
        if (!(std::isfinite(box.lower[i]) && std::isfinite(box.upper[i]) && box.lower[i] <= box.upper[i]))
            throw std::invalid_argument("EditBVH requires finite ordered bounds");
}

Bounds3 joined(Bounds3 a, const Bounds3& b) {
    for (int i = 0; i < 3; ++i) {
        a.lower[i] = std::min(a.lower[i], b.lower[i]);
        a.upper[i] = std::max(a.upper[i], b.upper[i]);
    }
    return a;
}

bool overlaps(const Bounds3& a, const Bounds3& b) {
    for (int i = 0; i < 3; ++i)
        if (a.lower[i] > b.upper[i] || a.upper[i] < b.lower[i]) return false;
    return true;
}

bool same_bounds(const Bounds3& a, const Bounds3& b) {
    for (int i = 0; i < 3; ++i)
        if (a.lower[i] != b.lower[i] || a.upper[i] != b.upper[i]) return false;
    return true;
}

double center(const Bounds3& box, int axis) {
    return (static_cast<double>(box.lower[axis]) + box.upper[axis]) * 0.5;
}

struct Bin {
    Bounds3 box{};
    uint32_t count = 0;

    void add(const Bounds3& b, uint32_t n) {
        if (n == 0) return;
        box = count ? joined(box, b) : b;
        count += n;
    }

    double cost() const {
        const double x = static_cast<double>(box.upper[0]) - box.lower[0];
        const double y = static_cast<double>(box.upper[1]) - box.lower[1];
        const double z = static_cast<double>(box.upper[2]) - box.lower[2];
        return count * (x * y + x * z + y * z);
    }
};

int bin_for(double value, double origin, double scale) {
    return std::clamp(static_cast<int>((value - origin) * scale), 0, bin_count - 1);
}

uint32_t split_sah(std::span<uint32_t> ids, const std::vector<Bounds3>& boxes) {
    double best_cost = std::numeric_limits<double>::infinity();
    uint32_t best_imbalance = UINT32_MAX;
    int best_axis = -1, best_cut = 0;
    double best_origin = 0, best_scale = 0;
    for (int axis = 0; axis < 3; ++axis) {
        double lo = center(boxes[ids.front()], axis), hi = lo;
        for (auto id : ids) {
            const double c = center(boxes[id], axis);
            lo = std::min(lo, c);
            hi = std::max(hi, c);
        }
        if (lo == hi) continue;
        const double scale = bin_count / (hi - lo);
        std::array<Bin, bin_count> bins{};
        for (auto id : ids)
            bins[bin_for(center(boxes[id], axis), lo, scale)].add(boxes[id], 1);
        std::array<Bin, bin_count> suffix = bins;
        for (int i = bin_count - 2; i >= 0; --i)
            suffix[i].add(suffix[i + 1].box, suffix[i + 1].count);
        Bin left;
        for (int i = 0; i < bin_count - 1; ++i) {
            left.add(bins[i].box, bins[i].count);
            const auto& right = suffix[i + 1];
            if (!left.count || !right.count) continue;
            const double cost = left.cost() + right.cost();
            const auto imbalance = std::max(left.count, right.count);
            if (cost < best_cost || (cost == best_cost && imbalance < best_imbalance)) {
                best_cost = cost;
                best_imbalance = imbalance;
                best_axis = axis;
                best_cut = i;
                best_origin = lo;
                best_scale = scale;
            }
        }
    }
    if (best_axis < 0) return static_cast<uint32_t>(ids.size() / 2);
    auto cut = std::partition(ids.begin(), ids.end(), [&](uint32_t id) {
        return bin_for(center(boxes[id], best_axis), best_origin, best_scale) <= best_cut;
    });
    return static_cast<uint32_t>(cut - ids.begin());
}
}

void EditBVH::build(std::span<const Bounds3> bounds) {
    if (bounds.size() > EditBVHNode::leaf_bit / 2)
        throw std::length_error("EditBVH node indices would exceed 31 bits");
    for (const auto& box : bounds) validate(box);
    EditBVH next;
    if (!bounds.empty()) {
        const auto n = static_cast<uint32_t>(bounds.size());
        next.bounds_.assign(bounds.begin(), bounds.end());
        next.indices_.resize(n);
        std::iota(next.indices_.begin(), next.indices_.end(), uint32_t{0});
        next.leaves_.resize(n);
        next.nodes_.resize(1);
        next.parents_.push_back(no_parent);
        next.build_node(0, 0, n, 2 * std::bit_width(n));
    }
    *this = std::move(next);
}

void EditBVH::build_node(uint32_t node, uint32_t first, uint32_t end, unsigned sah_levels) {
    const uint32_t count = end - first;
    if (count <= leaf_capacity) {
        auto box = bounds_[indices_[first]];
        for (uint32_t i = first; i < end; ++i) {
            leaves_[indices_[i]] = node;
            box = joined(box, bounds_[indices_[i]]);
        }
        nodes_[node] = {box, first | EditBVHNode::leaf_bit, count};
        return;
    }
    auto ids = std::span(indices_).subspan(first, count);
    const uint32_t mid = first + (sah_levels ? split_sah(ids, bounds_) : count / 2);
    const auto child = static_cast<uint32_t>(nodes_.size());
    nodes_.resize(child + 2);
    parents_.insert(parents_.end(), 2, node);
    const unsigned remaining = sah_levels ? sah_levels - 1 : 0;
    build_node(child, first, mid, remaining);
    build_node(child + 1, mid, end, remaining);
    nodes_[node] = {joined(nodes_[child].bounds, nodes_[child + 1].bounds), child, 0};
}

std::vector<uint32_t> EditBVH::query(const Bounds3& region) const {
    validate(region);
    std::vector<uint32_t> result;
    auto visit = [&](auto&& self, uint32_t index) -> void {
        const auto& node = nodes_[index];
        if (!overlaps(node.bounds, region)) return;
        if (node.child_or_edit & EditBVHNode::leaf_bit) {
            const uint32_t first = node.child_or_edit & ~EditBVHNode::leaf_bit;
            for (uint32_t i = first; i < first + node.count; ++i)
                if (overlaps(bounds_[indices_[i]], region)) result.push_back(indices_[i]);
        } else {
            self(self, node.child_or_edit);
            self(self, node.child_or_edit + 1);
        }
    };
    if (!nodes_.empty()) visit(visit, 0);
    std::sort(result.begin(), result.end());
    return result;
}

std::vector<uint32_t> EditBVH::refit(uint32_t edit, const Bounds3& bounds) {
    if (edit >= bounds_.size()) throw std::out_of_range("Unknown EditBVH edit index");
    validate(bounds);
    if (same_bounds(bounds_[edit], bounds)) return {};
    uint32_t node = leaves_[edit];
    std::vector<uint32_t> changed;
    // Резервируем путь до изменения данных: ошибка выделения памяти сохраняет старое дерево.
    size_t depth = 0;
    for (uint32_t i = node; i != no_parent; i = parents_[i]) ++depth;
    changed.reserve(depth);
    bounds_[edit] = bounds;
    const uint32_t first = nodes_[node].child_or_edit & ~EditBVHNode::leaf_bit;
    Bounds3 box = bounds_[indices_[first]];
    for (uint32_t i = first + 1; i < first + nodes_[node].count; ++i)
        box = joined(box, bounds_[indices_[i]]);
    while (!same_bounds(nodes_[node].bounds, box)) {
        nodes_[node].bounds = box;
        changed.push_back(node);
        node = parents_[node];
        if (node == no_parent) break;
        const uint32_t child = nodes_[node].child_or_edit;
        box = joined(nodes_[child].bounds, nodes_[child + 1].bounds);
    }
    return changed;
}
}
