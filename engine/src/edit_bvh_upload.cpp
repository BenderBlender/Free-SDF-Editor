#include "edit_bvh_upload.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <type_traits>

namespace sdf {
static_assert(std::is_trivially_copyable_v<EditBVHNode> && std::is_trivially_copyable_v<Bounds3>);
static_assert(offsetof(EditBVHNode, bounds) == 0 && offsetof(Bounds3, upper) == 12);
static_assert(offsetof(EditBVHNode, child_or_edit) == 24 && offsetof(EditBVHNode, count) == 28);

EditBVHLayout edit_bvh_layout(const EditBVH& tree) {
    const uint64_t node_count = tree.nodes().size(), edit_count = tree.edit_indices().size();
    const uint64_t indices = node_count * sizeof(EditBVHNode);
    const uint64_t bounds = indices + edit_count * sizeof(uint32_t);
    const uint64_t end = bounds + edit_count * sizeof(Bounds3);
    if (end > std::numeric_limits<uint32_t>::max())
        throw std::length_error("EditBVH exceeds 32-bit shader address range");
    return {static_cast<uint32_t>(node_count), static_cast<uint32_t>(edit_count),
            static_cast<uint32_t>(indices), static_cast<uint32_t>(bounds), static_cast<uint32_t>(end)};
}

std::vector<std::byte> pack_edit_bvh(const EditBVH& tree) {
    const auto layout = edit_bvh_layout(tree);
    std::vector<std::byte> result;
    result.reserve(layout.byte_size);
    auto append = [&](const auto& section) {
        const auto bytes = std::as_bytes(std::span(section));
        result.insert(result.end(), bytes.begin(), bytes.end());
    };
    append(tree.nodes());
    append(tree.edit_indices());
    append(tree.edit_bounds());
    return result;
}

std::vector<EditBVHCopy> edit_bvh_patches(const EditBVH& tree, uint32_t edit,
                                          std::span<const uint32_t> dirty_nodes) {
    const auto layout = edit_bvh_layout(tree);
    if (edit >= layout.edit_count) throw std::out_of_range("EditBVH edit index out of range");
    std::vector<uint32_t> nodes(dirty_nodes.begin(), dirty_nodes.end());
    std::sort(nodes.begin(), nodes.end());
    nodes.erase(std::unique(nodes.begin(), nodes.end()), nodes.end());
    if (!nodes.empty() && nodes.back() >= layout.node_count)
        throw std::out_of_range("EditBVH dirty node out of range");
    std::vector<EditBVHCopy> copies;
    for (size_t i = 0; i < nodes.size();) {
        const size_t first = i++;
        while (i < nodes.size() && nodes[i] == nodes[i - 1] + 1) ++i;
        const auto range = std::span(tree.nodes()).subspan(nodes[first], i - first);
        const auto bytes = std::as_bytes(range);
        copies.push_back({nodes[first] * sizeof(EditBVHNode), {bytes.begin(), bytes.end()}});
    }
    const auto bytes = std::as_bytes(std::span(tree.edit_bounds()).subspan(edit, 1));
    copies.push_back({layout.bounds_offset + edit * sizeof(Bounds3), {bytes.begin(), bytes.end()}});
    return copies;
}
}
