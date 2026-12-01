#include "edit_bvh.h"
#include "edit_bvh_upload.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <vector>

namespace {
using sdf::Bounds3;
using sdf::EditBVH;

constexpr size_t node_bytes = 32;
constexpr size_t index_bytes = 4;
constexpr size_t bounds_bytes = 24;
constexpr Bounds3 box{{-1, -2, -3}, {1, 2, 3}};
constexpr Bounds3 inner_box{{0, 0, 0}, {1, 1, 1}};

std::vector<Bounds3> descending_edits() {
    std::vector<Bounds3> edits;
    for (int i = 31; i >= 0; --i) {
        const float x = static_cast<float>(i) * 4;
        edits.push_back({{x, -2, -3}, {x + 1, 2, 3}});
    }
    return edits;
}

void check_refit_upload(EditBVH& tree, uint32_t edit, const Bounds3& moved,
                        bool expect_dirty_nodes) {
    const auto layout = sdf::edit_bvh_layout(tree);
    auto uploaded = sdf::pack_edit_bvh(tree);
    const auto dirty_nodes = tree.refit(edit, moved);
    REQUIRE(dirty_nodes.empty() == !expect_dirty_nodes);
    const auto patches = sdf::edit_bvh_patches(tree, edit, dirty_nodes);

    std::vector<bool> written(uploaded.size());
    size_t copied_bytes = 0;
    for (const auto& patch : patches) {
        CAPTURE(patch.offset, patch.bytes.size());
        REQUIRE(patch.offset <= uploaded.size());
        REQUIRE(patch.bytes.size() <= uploaded.size() - patch.offset);
        REQUIRE_FALSE(patch.bytes.empty());
        const size_t end = patch.offset + patch.bytes.size();
        CHECK((end <= layout.indices_offset || patch.offset >= layout.bounds_offset));
        for (size_t byte = patch.offset; byte < end; ++byte) {
            REQUIRE_FALSE(written[byte]);
            written[byte] = true;
        }
        std::ranges::copy(patch.bytes, uploaded.begin() + patch.offset);
        copied_bytes += patch.bytes.size();
    }
    CHECK(copied_bytes == node_bytes * dirty_nodes.size() + bounds_bytes);
    for (const auto node : dirty_nodes) {
        const size_t offset = node * node_bytes;
        for (size_t byte = offset; byte < offset + node_bytes; ++byte) {
            REQUIRE(written[byte]);
        }
    }
    const size_t moved_offset = layout.bounds_offset + edit * bounds_bytes;
    for (size_t byte = moved_offset; byte < moved_offset + bounds_bytes; ++byte) {
        REQUIRE(written[byte]);
    }
    const auto moved_record = std::span(uploaded).subspan(moved_offset, bounds_bytes);
    CHECK(std::ranges::equal(moved_record, std::as_bytes(std::span(&moved, 1))));
    CHECK(uploaded == sdf::pack_edit_bvh(tree));
}
} // namespace

TEST_CASE("EditBVH upload packs nodes, permuted indices and edit bounds", "[edit_bvh][upload]") {
    const auto edits = descending_edits();
    EditBVH tree;
    tree.build(edits);
    REQUIRE_FALSE(std::ranges::is_sorted(tree.edit_indices()));
    const auto layout = sdf::edit_bvh_layout(tree);
    REQUIRE(layout.node_count == tree.nodes().size());
    REQUIRE(layout.edit_count == edits.size());
    REQUIRE(layout.indices_offset == node_bytes * layout.node_count);
    REQUIRE(layout.bounds_offset == layout.indices_offset + index_bytes * layout.edit_count);
    REQUIRE(layout.byte_size == layout.bounds_offset + bounds_bytes * layout.edit_count);

    const auto packed = sdf::pack_edit_bvh(tree);
    REQUIRE(packed.size() == layout.byte_size);
    const std::span<const std::byte> bytes(packed);
    CHECK(std::ranges::equal(bytes.first(layout.indices_offset), std::as_bytes(std::span(tree.nodes()))));
    CHECK(std::ranges::equal(bytes.subspan(layout.indices_offset, index_bytes * layout.edit_count),
                             std::as_bytes(std::span(tree.edit_indices()))));
    CHECK(std::ranges::equal(bytes.subspan(layout.bounds_offset), std::as_bytes(std::span(edits))));
}

TEST_CASE("EditBVH upload refit patches reproduce a full upload", "[edit_bvh][upload]") {
    EditBVH tree;
    SECTION("Move changes the leaf and ancestor bounds") {
        tree.build(descending_edits());
        const Bounds3 moved{{500, 501, 502}, {503, 504, 505}};
        check_refit_upload(tree, 17, moved, true);
    }
    SECTION("Move changes only the individual edit bounds") {
        std::vector<Bounds3> edits(2, box);
        tree.build(edits);
        check_refit_upload(tree, 1, inner_box, false);
    }
}

TEST_CASE("EditBVH upload rejects unknown edit and node indices", "[edit_bvh][upload]") {
    const std::array edits{box};
    EditBVH tree;
    tree.build(edits);
    const auto layout = sdf::edit_bvh_layout(tree);
    const std::array invalid_dirty{layout.node_count};
    CHECK_THROWS_AS(sdf::edit_bvh_patches(tree, layout.edit_count, {}), std::out_of_range);
    CHECK_THROWS_AS(sdf::edit_bvh_patches(tree, 0, invalid_dirty), std::out_of_range);
}

TEST_CASE("Empty EditBVH has a zero-byte upload", "[edit_bvh][upload]") {
    EditBVH tree;
    tree.build({});
    const auto layout = sdf::edit_bvh_layout(tree);
    CHECK(layout.node_count == 0);
    CHECK(layout.edit_count == 0);
    CHECK(layout.indices_offset == 0);
    CHECK(layout.bounds_offset == 0);
    CHECK(layout.byte_size == 0);
    CHECK(sdf::pack_edit_bvh(tree).empty());
    CHECK_THROWS_AS(sdf::edit_bvh_patches(tree, 0, {}), std::out_of_range);
}
