#include "compute_readback.h"
#include "edit_bvh_query_bytecode.h"
#include "edit_bvh_upload.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
using sdf::Bounds3;

constexpr uint32_t grid_edits = 1024;
constexpr uint32_t far_edit = 31;
constexpr uint32_t other_far_edit = 32;
constexpr uint32_t inner_edit = grid_edits;
constexpr uint32_t query_count = 130;
constexpr uint32_t word_bits = 32;
constexpr uint32_t groups_per_batch = 1;

enum QueryIndex : size_t {
    initial_far_corner = 2,
    moved_far_corner = 4,
    moved_other_far_corner = 5,
    stack_corner = 6,
};

constexpr Bounds3 stack_bounds{{-41, -41, -41}, {-39, -39, -39}};
constexpr Bounds3 inner_bounds{{-40.5f, -40.5f, -40.5f}, {-39.5f, -39.5f, -39.5f}};
constexpr Bounds3 far_bounds{{300, 300, 300}, {302, 302, 302}};
constexpr Bounds3 other_far_bounds{{-302, -302, -302}, {-300, -300, -300}};

Bounds3 corner_query(const Bounds3& box) {
    return {{box.upper[0], box.upper[1], box.upper[2]}, {box.upper[0], box.upper[1], box.upper[2]}};
}

std::vector<Bounds3> make_edits() {
    std::vector<Bounds3> edits;
    edits.reserve(grid_edits + 4);
    for (uint32_t id = 0; id < grid_edits; ++id) {
        // Взаимно простой с размером сетки множитель меняет порядок ID без зависимости от генератора.
        const uint32_t cell = (id * 405) % grid_edits;
        const float x = 4.0f * static_cast<float>(cell % 16);
        const float y = 4.0f * static_cast<float>((cell / 16) % 8);
        const float z = 4.0f * static_cast<float>(cell / (16 * 8));
        edits.push_back({{x, y, z}, {x + 1.5f, y + 1.5f, z + 1.5f}});
    }
    edits.insert(edits.end(), 4, stack_bounds);
    return edits;
}

std::vector<Bounds3> make_queries(std::span<const Bounds3> edits) {
    // Касания углов изолируют ID 31 и 32 по разные стороны границы слов.
    std::vector<Bounds3> queries{
        {{-400, -400, -400}, {400, 400, 400}},
        {{100, 100, 100}, {101, 101, 101}},
        corner_query(edits[far_edit]),
        corner_query(edits[other_far_edit]),
        corner_query(far_bounds),
        corner_query(other_far_bounds),
        corner_query(stack_bounds),
        corner_query(inner_bounds),
        {{1.51f, 0, 0}, {3.99f, 1.5f, 1.5f}},
        {{0, 0, 0}, {12, 12, 12}},
    };
    for (uint32_t i = static_cast<uint32_t>(queries.size()); i < query_count; ++i) {
        const auto& cell = edits[(i * 173) % grid_edits];
        queries.push_back({{cell.upper[0], cell.lower[1], cell.lower[2]},
                           {cell.upper[0] + 4, cell.upper[1] + 3, cell.upper[2] + 3}});
    }
    return queries;
}

std::vector<uint32_t> brute_force(std::span<const Bounds3> edits, std::span<const Bounds3> queries,
                                  uint32_t words_per_query) {
    const size_t stride = words_per_query + 1;
    std::vector<uint32_t> bitmap(queries.size() * stride);
    for (size_t q = 0; q < queries.size(); ++q) {
        const auto& query = queries[q];
        for (size_t id = 0; id < edits.size(); ++id) {
            const auto& edit = edits[id];
            if (edit.lower[0] <= query.upper[0] && query.lower[0] <= edit.upper[0] &&
                edit.lower[1] <= query.upper[1] && query.lower[1] <= edit.upper[1] &&
                edit.lower[2] <= query.upper[2] && query.lower[2] <= edit.upper[2]) {
                bitmap[q * stride + id / word_bits] |= uint32_t{1} << (id % word_bits);
            }
        }
    }
    return bitmap;
}

struct Phase {
    const char* name;
    std::vector<sdf::EditBVHCopy> copies;
    std::vector<ComputePatch> patches;
    std::vector<uint32_t> expected;
    std::vector<float> output;
    size_t dirty_nodes = 0;
    size_t patch_bytes = 0;
    size_t changed_queries = 0;
    size_t changed_memberships = 0;
};

void verify_and_prepare_patches(Phase& phase, const sdf::EditBVHLayout& layout, uint32_t edit,
                                std::span<const uint32_t> dirty, std::span<const std::byte> before,
                                std::span<const std::byte> after) {
    std::vector<uint8_t> expected_coverage(layout.byte_size);
    constexpr size_t node_size = sizeof(sdf::EditBVHNode);
    for (uint32_t node : dirty) {
        if (node >= layout.node_count)
            throw std::runtime_error("EditBVH refit returned an invalid node");
        const size_t offset = node * node_size;
        const auto old_node = before.subspan(offset, node_size);
        const auto new_node = after.subspan(offset, node_size);
        if (expected_coverage[offset] || std::equal(old_node.begin(), old_node.end(), new_node.begin()))
            throw std::runtime_error("EditBVH reported a duplicate or unchanged dirty node");
        std::fill_n(expected_coverage.data() + offset, node_size, uint8_t{1});
    }
    const size_t bounds_offset = layout.bounds_offset + edit * sizeof(Bounds3);
    if (bounds_offset > after.size() || sizeof(Bounds3) > after.size() - bounds_offset)
        throw std::runtime_error("Moved edit bounds exceed the packed EditBVH input");
    std::fill_n(expected_coverage.data() + bounds_offset, sizeof(Bounds3), uint8_t{1});

    auto patched = std::vector<std::byte>(before.begin(), before.end());
    for (const auto& copy : phase.copies) {
        if (copy.bytes.empty() || copy.offset > patched.size() || copy.bytes.size() > patched.size() - copy.offset)
            throw std::runtime_error("EditBVH patch exceeds input bounds");
        for (size_t i = copy.offset; i < copy.offset + copy.bytes.size(); ++i) {
            if (expected_coverage[i] != 1)
                throw std::runtime_error("EditBVH patch overlaps another patch or touches immutable bytes");
            expected_coverage[i] = 0;
        }
        std::copy(copy.bytes.begin(), copy.bytes.end(), patched.data() + copy.offset);
        phase.patches.push_back({copy.offset, copy.bytes});
        phase.patch_bytes += copy.bytes.size();
    }
    if (std::any_of(expected_coverage.begin(), expected_coverage.end(), [](uint8_t byte) { return byte != 0; }) ||
        !std::equal(patched.begin(), patched.end(), after.begin(), after.end())) {
        throw std::runtime_error("EditBVH patches must update all dirty nodes and the moved bounds");
    }
}

void verify_change(Phase& phase, const Phase& previous, uint32_t stride, uint32_t edit,
                   size_t must_change_query) {
    for (size_t q = 0; q < phase.expected.size(); q += stride) {
        size_t changed = 0;
        for (size_t w = 0; w + 1 < stride; ++w)
            changed += std::popcount(phase.expected[q + w] ^ previous.expected[q + w]);
        phase.changed_queries += changed != 0;
        phase.changed_memberships += changed;
    }
    const size_t word = must_change_query * stride + edit / word_bits;
    const uint32_t mask = uint32_t{1} << (edit % word_bits);
    if (((phase.expected[word] ^ previous.expected[word]) & mask) == 0)
        throw std::runtime_error("EditBVH move fixture did not change the designated candidate");
}

double run_phases(BenchGpuBudget& budget, const sdf::EditBVHLayout& layout, std::vector<std::byte> input,
                  std::span<const Bounds3> queries, std::span<Phase> phases) {
    if (input.size() != layout.byte_size)
        throw std::runtime_error("EditBVH input size differs from the layout");
    const auto query_bytes = std::as_bytes(queries);
    input.insert(input.end(), query_bytes.begin(), query_bytes.end());
    const uint32_t words = (layout.edit_count + word_bits - 1) / word_bits;
    const auto lanes = static_cast<uint32_t>(queries.size());
    const std::array constants{
        layout.node_count, layout.edit_count, layout.indices_offset, layout.bounds_offset,
        layout.byte_size, lanes, words,
    };
    std::vector<ComputePhase> dispatches;
    for (auto& phase : phases) {
        phase.output.resize(phase.expected.size());
        dispatches.push_back({phase.patches, phase.output});
    }
    return compute_readback_phases(budget, edit_bvh_query_bytecode, input, dispatches, constants,
                                   lanes, groups_per_batch);
}

bool verify_readback(const Phase& phase, uint32_t words_per_query) {
    const uint32_t stride = words_per_query + 1;
    for (size_t i = 0; i < phase.output.size(); ++i) {
        const uint32_t actual = std::bit_cast<uint32_t>(phase.output[i]);
        if (actual == phase.expected[i]) continue;
        std::fprintf(stderr, "EDIT_BVH_GPU_MISMATCH phase=%s query=%zu %s=%zu expected=%08x actual=%08x\n",
                     phase.name, i / stride, i % stride == words_per_query ? "status_word" : "bitmap_word",
                     i % stride, phase.expected[i], actual);
        return false;
    }
    return true;
}

int run(BenchGpuBudget& budget) {
    auto edits = make_edits();
    const auto queries = make_queries(edits);
    sdf::EditBVH tree;
    tree.build(edits);
    const auto layout = sdf::edit_bvh_layout(tree);
    const uint32_t words = (layout.edit_count + word_bits - 1) / word_bits;
    if (layout.edit_count != edits.size() || layout.node_count != tree.nodes().size() ||
        tree.nodes().size() * sizeof(sdf::EditBVHNode) > layout.byte_size)
        throw std::runtime_error("EditBVH layout differs from the scene");
    auto initial = sdf::pack_edit_bvh(tree);
    auto previous = initial;

    struct Move {
        const char* name;
        uint32_t edit;
        Bounds3 bounds;
        size_t must_change_query;
        bool changes_nodes;
    };
    const Move moves[] = {
        {"far", far_edit, far_bounds, moved_far_corner, true},
        {"far_other", other_far_edit, other_far_bounds, moved_other_far_corner, true},
        {"inner", inner_edit, inner_bounds, stack_corner, false},
        {"move_back", far_edit, edits[far_edit], initial_far_corner, true},
    };
    std::array<Phase, 1 + std::size(moves)> phases{};
    phases.front().name = "initial";
    phases.front().expected = brute_force(edits, queries, words);
    for (size_t i = 0; i < std::size(moves); ++i) {
        const auto& move = moves[i];
        auto& phase = phases[i + 1];
        phase.name = move.name;
        const auto dirty = tree.refit(move.edit, move.bounds);
        const bool has_dirty_nodes = !dirty.empty();
        if (has_dirty_nodes != move.changes_nodes || dirty.size() >= layout.node_count)
            throw std::runtime_error("EditBVH move fixture did not exercise the expected sparse refit");
        edits[move.edit] = move.bounds;
        phase.dirty_nodes = dirty.size();
        phase.copies = sdf::edit_bvh_patches(tree, move.edit, dirty);
        auto packed = sdf::pack_edit_bvh(tree);
        if (previous.size() != layout.byte_size || packed.size() != layout.byte_size)
            throw std::runtime_error("EditBVH refit changed the size of the packed input");
        verify_and_prepare_patches(phase, layout, move.edit, dirty, previous, packed);
        previous = std::move(packed);
        phase.expected = brute_force(edits, queries, words);
        verify_change(phase, phases[i], words + 1, move.edit, move.must_change_query);
    }

    const double seconds = run_phases(budget, layout, std::move(initial), queries, phases);
    for (const auto& phase : phases)
        if (!verify_readback(phase, words)) return 1;

    const sdf::EditBVH empty_tree;
    const auto empty_layout = sdf::edit_bvh_layout(empty_tree);
    if (empty_layout.node_count != 0 || empty_layout.edit_count != 0 || empty_layout.byte_size != 0)
        throw std::runtime_error("Empty EditBVH produced a non-empty layout");
    Phase empty{};
    empty.name = "empty";
    const auto empty_queries = std::span(queries).first(3);
    empty.expected = brute_force({}, empty_queries, 0);
    const double empty_seconds = run_phases(budget, empty_layout, sdf::pack_edit_bvh(empty_tree),
                                            empty_queries, std::span(&empty, 1));
    if (!verify_readback(empty, 0)) return 1;

    std::printf("EDIT_BVH_GPU_SCENE edits=%u nodes=%u queries=%u words_per_query=%u initial_input_bytes=%zu\n",
                layout.edit_count, layout.node_count, query_count, words,
                layout.byte_size + queries.size() * sizeof(Bounds3));
    for (const auto& phase : std::span(phases).subspan(1)) {
        std::printf("EDIT_BVH_GPU_UPDATE phase=%s dirty_nodes=%zu bulk_bytes=%u sparse_bytes=%zu copies=%zu "
                    "changed_queries=%zu changed_memberships=%zu\n",
                    phase.name, phase.dirty_nodes, layout.byte_size, phase.patch_bytes, phase.copies.size(),
                    phase.changed_queries, phase.changed_memberships);
    }
    std::printf("EDIT_BVH_GPU_PASS phases=%zu query_results=%zu empty_queries=%zu gpu_ms=%.6f empty_gpu_ms=%.6f\n",
                phases.size(), phases.size() * queries.size(), empty_queries.size(),
                1000.0 * seconds, 1000.0 * empty_seconds);
    return 0;
}
} // namespace

int main(int argc, char**) {
    if (argc == 1) return run_guarded_bench(run);
    std::fprintf(stderr, "Usage: edit_bvh_gpu_bench\n");
    return 1;
}
