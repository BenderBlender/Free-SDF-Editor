#include "edit_bvh.h"
#include "sdf_cpu_api.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <random>
#include <stdexcept>
#include <vector>

namespace {
using sdf::Bounds3;
using sdf::EditBVH;

constexpr uint32_t leaf_bit = sdf::EditBVHNode::leaf_bit;

bool same_bounds(const Bounds3& first, const Bounds3& second) {
    for (int axis = 0; axis < 3; ++axis) {
        if (first.lower[axis] != second.lower[axis] || first.upper[axis] != second.upper[axis]) {
            return false;
        }
    }
    return true;
}

Bounds3 enclosing_bounds(Bounds3 result, const Bounds3& other) {
    for (int axis = 0; axis < 3; ++axis) {
        result.lower[axis] = std::min(result.lower[axis], other.lower[axis]);
        result.upper[axis] = std::max(result.upper[axis], other.upper[axis]);
    }
    return result;
}

std::vector<uint32_t> linear_query(const std::vector<Bounds3>& edits, const Bounds3& region) {
    std::vector<uint32_t> result;
    for (uint32_t edit = 0; edit < edits.size(); ++edit) {
        const auto& bounds = edits[edit];
        if (bounds.lower[0] <= region.upper[0] && bounds.upper[0] >= region.lower[0] &&
            bounds.lower[1] <= region.upper[1] && bounds.upper[1] >= region.lower[1] &&
            bounds.lower[2] <= region.upper[2] && bounds.upper[2] >= region.lower[2]) {
            result.push_back(edit);
        }
    }
    return result;
}

Bounds3 check_subtree(const EditBVH& tree, const std::vector<Bounds3>& edits, uint32_t node_id,
                      std::vector<bool>& visited_nodes, std::vector<bool>& visited_edits) {
    CAPTURE(node_id);
    REQUIRE(node_id < tree.nodes().size());
    REQUIRE_FALSE(visited_nodes[node_id]);
    visited_nodes[node_id] = true;
    const auto& node = tree.nodes()[node_id];
    const uint32_t first = node.child_or_edit & ~leaf_bit;
    Bounds3 expected{};
    if (node.child_or_edit & leaf_bit) {
        REQUIRE(node.count >= 1);
        REQUIRE(node.count <= 8);
        REQUIRE(first < tree.edit_indices().size());
        REQUIRE(node.count <= tree.edit_indices().size() - first);
        for (uint32_t offset = 0; offset < node.count; ++offset) {
            const uint32_t edit = tree.edit_indices()[first + offset];
            CAPTURE(edit);
            REQUIRE(edit < edits.size());
            REQUIRE_FALSE(visited_edits[edit]);
            visited_edits[edit] = true;
            expected = offset == 0 ? edits[edit] : enclosing_bounds(expected, edits[edit]);
        }
    } else {
        const auto left = check_subtree(tree, edits, first, visited_nodes, visited_edits);
        const auto right = check_subtree(tree, edits, first + 1, visited_nodes, visited_edits);
        expected = enclosing_bounds(left, right);
    }
    CHECK(same_bounds(node.bounds, expected));
    return expected;
}

void check_tree(const EditBVH& tree, const std::vector<Bounds3>& edits) {
    REQUIRE(tree.edit_indices().size() == edits.size());
    std::vector<bool> visited_nodes(tree.nodes().size());
    std::vector<bool> visited_edits(edits.size());
    check_subtree(tree, edits, 0, visited_nodes, visited_edits);
    CHECK(std::all_of(visited_nodes.begin(), visited_nodes.end(), [](bool visited) { return visited; }));
    CHECK(std::all_of(visited_edits.begin(), visited_edits.end(), [](bool visited) { return visited; }));
}

Bounds3 random_box(std::mt19937& generator, int max_extent) {
    std::uniform_int_distribution<int> coordinate(-32, 32);
    std::uniform_int_distribution<int> extent(0, max_extent);
    Bounds3 box{};
    for (int axis = 0; axis < 3; ++axis) {
        box.lower[axis] = static_cast<float>(coordinate(generator));
        box.upper[axis] = box.lower[axis] + static_cast<float>(extent(generator));
    }
    return box;
}
} // namespace

TEST_CASE("EditBVH builds bounded leaves with coincident edit centers", "[edit_bvh]") {
    EditBVH tree;
    const Bounds3 origin{{0, 0, 0}, {0, 0, 0}};
    std::vector<Bounds3> edits(37, origin);
    edits[12] = {{-2, 0, -3}, {2, 0, 3}};
    edits[31] = {{-1, -2, -1}, {1, 2, 1}};
    tree.build(edits);
    check_tree(tree, edits);
    CHECK(tree.query(origin) == linear_query(edits, origin));

    // Касание плоской рамки по ребру считается пересечением.
    const Bounds3 touching{{2, 0, 3}, {4, 1, 4}};
    CHECK(tree.query(touching) == std::vector<uint32_t>{12});
    tree.build({});
    CHECK(tree.nodes().empty());
    CHECK(tree.edit_indices().empty());
    CHECK(tree.query(origin).empty());
}

TEST_CASE("EditBVH queries match a linear scan before and after moving an edit", "[edit_bvh]") {
    std::mt19937 generator(0x5DF);
    std::vector<Bounds3> edits(173);
    for (auto& edit : edits) {
        edit = random_box(generator, 8);
    }
    constexpr uint32_t moved_edit = 42;
    const Bounds3 old_box = edits[moved_edit];
    const Bounds3 new_box{{100, 101, 102}, {103, 104, 105}};
    std::vector<Bounds3> regions{old_box, new_box, {{-50, -50, -50}, {110, 110, 110}}};
    for (int i = 0; i < 300; ++i) {
        regions.push_back(random_box(generator, 24));
    }

    EditBVH tree;
    tree.build(edits);
    for (const auto& region : regions) {
        REQUIRE(tree.query(region) == linear_query(edits, region));
    }

    const auto before = tree.nodes();
    auto changed = tree.refit(moved_edit, new_box);
    edits[moved_edit] = new_box;
    REQUIRE(tree.nodes().size() == before.size());
    std::vector<uint32_t> expected_changes;
    for (uint32_t i = 0; i < before.size(); ++i) {
        if (!same_bounds(before[i].bounds, tree.nodes()[i].bounds)) {
            expected_changes.push_back(i);
        }
    }
    REQUIRE_FALSE(expected_changes.empty());
    CHECK(expected_changes.front() == 0);
    std::sort(changed.begin(), changed.end());
    CHECK(changed == expected_changes);
    check_tree(tree, edits);
    for (const auto& region : regions) {
        REQUIRE(tree.query(region) == linear_query(edits, region));
    }
    CHECK(tree.refit(moved_edit, new_box).empty());
}

TEST_CASE("EditBVH rejects invalid bounds and preserves state after a failed refit", "[edit_bvh]") {
    const Bounds3 box{{-1, -1, -1}, {1, 1, 1}};
    const auto infinity = std::numeric_limits<float>::infinity();
    const auto nan = std::numeric_limits<float>::quiet_NaN();
    const Bounds3 invalid_boxes[] = {
        {{-1, 2, -1}, {1, 1, 1}},
        {{-1, -1, -1}, {1, 1, infinity}},
        {{nan, -1, -1}, {1, 1, 1}},
    };
    const std::vector<Bounds3> edits(17, box);
    EditBVH tree;
    tree.build(edits);
    const auto before = tree.nodes();
    const auto indices = tree.edit_indices();
    for (const auto& invalid : invalid_boxes) {
        auto invalid_edits = edits;
        invalid_edits[9] = invalid;
        CHECK_THROWS_AS(tree.build(invalid_edits), std::invalid_argument);
        CHECK_THROWS_AS(tree.query(invalid), std::invalid_argument);
        CHECK_THROWS_AS(tree.refit(9, invalid), std::invalid_argument);
    }
    CHECK_THROWS_AS(tree.refit(17, box), std::out_of_range);
    REQUIRE(tree.nodes().size() == before.size());
    CHECK(tree.edit_indices() == indices);
    for (uint32_t i = 0; i < before.size(); ++i) {
        CAPTURE(i);
        CHECK(tree.nodes()[i].child_or_edit == before[i].child_or_edit);
        CHECK(tree.nodes()[i].count == before[i].count);
        CHECK(same_bounds(tree.nodes()[i].bounds, before[i].bounds));
    }
    check_tree(tree, edits);
    CHECK(tree.query(box) == linear_query(edits, box));

    // Рамка отдельной правки изменилась внутри прежних рамок узлов.
    const Bounds3 origin{{0, 0, 0}, {0, 0, 0}};
    CHECK(tree.refit(9, origin).empty());
    const Bounds3 corner{{1, 1, 1}, {1, 1, 1}};
    auto narrowed = edits;
    narrowed[9] = origin;
    CHECK(tree.query(corner) == linear_query(narrowed, corner));
}

TEST_CASE("EditBVH indexes transformed primitives and large finite bounds", "[edit_bvh]") {
    constexpr float params[8] = {3, 8};
    constexpr float sin45 = 0.70710678118f;
    const auto pose = sdf::make_transform(sdf::Vec3(20, -7, 12),
                                         hlslpp::float4(0, 0, sin45, sin45), 1);
    const auto cone = sdf::primitive_bounds(sdf_engine::PrimitiveType::Cone, pose, params);
    std::vector<Bounds3> edits{cone};

    // Размах корня и площади рамок не помещаются во float, хотя все границы конечны.
    constexpr float far = std::numeric_limits<float>::max() * 0.75f;
    for (int i = 0; i < 12; ++i) {
        const float y = i * (far / 16);
        const float next_y = y + far / 32;
        edits.push_back({{-far, y, -far}, {-far / 2, next_y, far}});
        edits.push_back({{far / 2, y, -far}, {far, next_y, far}});
    }
    EditBVH tree;
    tree.build(edits);
    check_tree(tree, edits);

    const Bounds3 inside_rotated_cone{{15, -7, 12}, {15, -7, 12}};
    CHECK(tree.query(inside_rotated_cone) == std::vector<uint32_t>{0});
    const Bounds3 both_extremes{{-far, 0, 0}, {far, 0, 0}};
    CHECK(tree.query(both_extremes) == linear_query(edits, both_extremes));
    for (const auto& region : edits) {
        CHECK(tree.query(region) == linear_query(edits, region));
    }
}
