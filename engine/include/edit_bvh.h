#pragma once

#include "sdf_bounds.h"

#include <cstdint>
#include <span>
#include <vector>

namespace sdf {
struct EditBVHNode {
    Bounds3 bounds;
    uint32_t child_or_edit;
    uint32_t count;
    static constexpr uint32_t leaf_bit = uint32_t{1} << 31;
};
static_assert(sizeof(EditBVHNode) == 32);

class EditBVH {
public:
    // Индекс входной рамки остаётся номером правки в упорядоченном стеке.
    void build(std::span<const Bounds3> bounds);
    std::vector<uint32_t> query(const Bounds3& region) const;

    // Возвращает индексы узлов, у которых изменились данные для передачи на GPU.
    std::vector<uint32_t> refit(uint32_t edit, const Bounds3& bounds);
    const std::vector<EditBVHNode>& nodes() const { return nodes_; }
    const std::vector<uint32_t>& edit_indices() const { return indices_; }
    const std::vector<Bounds3>& edit_bounds() const { return bounds_; }

private:
    void build_node(uint32_t node, uint32_t first, uint32_t end, unsigned sah_levels);
    std::vector<EditBVHNode> nodes_;
    std::vector<uint32_t> indices_, parents_, leaves_;
    std::vector<Bounds3> bounds_;
};
}
