#include "brick_program.h"
#include "brick_program_gpu_bytecode.h"
#include "compute_readback.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace {
using sdf::BrickInstruction;
using sdf::BrickInstructionKind;
using sdf_engine::BlendMode;
using sdf_engine::Edit;
using sdf_engine::Operation;
using sdf_engine::PrimitiveType;
using Point = std::array<float, 3>;

constexpr uint32_t side = 8;
constexpr uint32_t point_count = side * side * side;
constexpr uint32_t groups_per_batch = 4;
constexpr float band = 3.0f;
constexpr float tolerance_mm = 1.0e-4f;

static_assert(sizeof(Point) == 12);
static_assert(std::is_trivially_copyable_v<Edit> && std::is_standard_layout_v<Edit>);
static_assert(sizeof(Edit) == 128 && offsetof(Edit, transform) == 16 && offsetof(Edit, params) == 80);

sdf::Vec3 as_vec3(const Point& p) {
    return {p[0], p[1], p[2]};
}

struct Probe {
    Point local;
    float expected;
};

struct Scene {
    const char* name;
    Point center;
    size_t expected_culled;
    size_t expected_resets;
    sdf::CullingMode culling = sdf::CullingMode::ConservativeAll;
    std::vector<Edit> edits;
    std::vector<BrickInstruction> full;
    std::vector<uint32_t> fallback_ids;
    std::vector<Probe> probes;

    Point world(const Point& p) const {
        return {center[0] + p[0], center[1] + p[1], center[2] + p[2]};
    }

    void add(PrimitiveType type, const Point& local, const Point& params, Operation op = Operation::Union,
             BlendMode blend = BlendMode::None, float k = 0, bool rotated = false) {
        Edit edit{};
        edit.type = type;
        edit.op = op;
        edit.blend = blend;
        edit.blend_radius_k = k;
        std::copy(params.begin(), params.end(), edit.params);
        const Point origin = world(local);
        const auto id = static_cast<uint32_t>(edits.size());
        if (rotated) {
            edit.transform = sdf::make_transform(as_vec3(origin), hlslpp::float4(0, 0, 0.195090322f, 0.980785280f), 1);
        } else {
            // Оставляем исходные биты единичной матрицы: отбор проверяет их перед построением BVH.
            std::copy(origin.begin(), origin.end(), edit.transform.position);
        }
        const bool sphere = type == PrimitiveType::Bicapsule && params[0] == params[1] && params[2] == 0;
        if (rotated || !(type == PrimitiveType::Box || type == PrimitiveType::Cylinder || sphere))
            fallback_ids.push_back(id);
        edits.push_back(edit);
        full.push_back({BrickInstructionKind::Edit, id});
    }

    void box(const Point& local, const Point& half_extents, Operation op = Operation::Union,
             BlendMode blend = BlendMode::None, float k = 0, bool rotated = false) {
        const Point dimensions{2 * half_extents[0], 2 * half_extents[1], 2 * half_extents[2]};
        add(PrimitiveType::Box, local, dimensions, op, blend, k, rotated);
    }

    void begin() {
        full.push_back({BrickInstructionKind::Begin});
    }

    void end(Operation op = Operation::Union, BlendMode blend = BlendMode::None, float k = 0) {
        full.push_back({BrickInstructionKind::End, 0, op, blend, k});
    }
};

void add_far_boxes(Scene& scene, size_t count, float origin, Operation op = Operation::Union) {
    for (size_t i = 0; i < count; ++i) {
        const float shift = origin + 4.0f * static_cast<float>(i);
        scene.box({shift, 32, -16}, {1.25f, 0.75f, 0.625f},
                  op, BlendMode::Smooth, 0.5f);
    }
}

Scene make_remote_intersect() {
    Scene scene{"remote_intersect", {0, 0, 0}, 13, 1};
    scene.box({-2.5f, -2.5f, -1.5f}, {1.0f, 0.75f, 0.75f});
    scene.begin();
    scene.box({-2.5f, 1.5f, 1.5f}, {0.875f, 0.875f, 0.875f});
    scene.box({96, 0, 0}, {1, 1, 1}, Operation::Intersect, BlendMode::Smooth, 0.625f);
    scene.box({2.5f, -0.5f, 0.5f}, {1.25f, 0.75f, 1.0f});
    scene.end();
    add_far_boxes(scene, 12, 32);
    // Первый образец проверяет сброс группы, второй проверяет Union после сброса.
    scene.probes = {{{-2.5f, 1.5f, 1.5f}, band}, {{2.5f, -0.5f, 0.5f}, -0.75f},
                    {{-2.5f, -2.5f, -1.5f}, -0.75f}};
    return scene;
}

Scene make_nested_smooth() {
    Scene scene{"nested_smooth", {12, -4, 3}, 16, 0};
    scene.box({-0.5f, 2.5f, 0.5f}, {1.375f, 0.75f, 1.25f});
    scene.begin();
    scene.box({-0.5f, -2.5f, 0.5f}, {1.75f, 1.0f, 1.25f});
    scene.begin();
    scene.box({-1.5f, 0.5f, 0.5f}, {1.75f, 1.0f, 1.25f});
    scene.box({0.5f, 0.5f, 0.5f}, {1.75f, 1.0f, 1.25f},
              Operation::Union, BlendMode::Smooth, 1.0f);
    scene.box({2.5f, 0.5f, 0.5f}, {0.625f, 0.625f, 0.625f},
              Operation::Difference, BlendMode::Smooth, 0.25f);
    add_far_boxes(scene, 8, 48, Operation::Difference);
    scene.end(Operation::Union, BlendMode::Smooth, 0.75f);
    scene.end(Operation::Union, BlendMode::Smooth, 0.625f);
    add_far_boxes(scene, 8, -96);
    // В точке перекрытия оба примитива дают -0.75 мм, smooth Union смещает поле до -1 мм.
    scene.probes = {{{-0.5f, 0.5f, 0.5f}, -1.0f}};
    return scene;
}

Scene make_fallback() {
    Scene scene{"fallback", {-18, 9, -5}, 10, 0, sdf::CullingMode::StrictExact};
    scene.box({-1.5f, 0.5f, -0.5f}, {1.25f, 0.625f, 1.25f},
              Operation::Union, BlendMode::None, 0, true);
    scene.add(PrimitiveType::Torus, {1.5f, -0.5f, 0.5f}, {2.0f, 0.625f, 0});
    scene.box({-2.5f, -2.5f, -2.5f}, {0.75f, 0.75f, 0.75f});
    // Удалённые формы без доказанной рамки влияния должны остаться в программе.
    scene.box({64, -64, 64}, {1, 1, 1}, Operation::Union, BlendMode::None, 0, true);
    scene.add(PrimitiveType::Torus, {-64, 64, -64}, {2, 1, 0});
    add_far_boxes(scene, 10, 56);
    scene.probes = {{{-1.5f, 0.5f, -0.5f}, -0.625f}, {{3.5f, -0.5f, 0.5f}, -0.625f}};
    return scene;
}

Scene make_round_culling() {
    Scene scene{"round_culling", {0, 0, 0}, 13, 1};
    const auto cylinder_z = [&](const Point& local, Operation op = Operation::Union,
                                BlendMode blend = BlendMode::None, float k = 0) {
        scene.add(PrimitiveType::Cylinder, local, {0.75f, 2.0f, 0}, op, blend, k);
        auto& transform = scene.edits.back().transform;
        // Точная перестановка осей также должна сохранять доказанный GPU-отсев.
        transform.to_local[1][1] = transform.to_local[2][2] = 0;
        transform.to_local[1][2] = 1;
        transform.to_local[2][1] = -1;
    };
    scene.box({-2.5f, -2.5f, -1.5f}, {1.0f, 0.75f, 0.75f});
    scene.begin();
    scene.add(PrimitiveType::Bicapsule, {-2.5f, 1.5f, 1.5f}, {0.875f, 0.875f, 0});
    cylinder_z({96, 0, 0}, Operation::Intersect, BlendMode::Smooth, 0.625f);
    cylinder_z({2.5f, -0.5f, 0.5f});
    scene.end();
    for (unsigned i = 0; i < 12; ++i) {
        const Point center{32.f + 4 * i, 32, -16};
        if (i % 2) cylinder_z(center, Operation::Union, BlendMode::Smooth, 0.5f);
        else scene.add(PrimitiveType::Bicapsule, center, {1.25f, 1.25f, 0},
                       Operation::Union, BlendMode::Smooth, 0.5f);
    }
    scene.probes = {{{-2.5f, 1.5f, 1.5f}, band}, {{2.5f, -0.5f, 0.5f}, -0.75f},
                    {{-2.5f, -2.5f, -1.5f}, -0.75f}};
    return scene;
}

struct Brick {
    std::array<Point, point_count> points;
    sdf::Bounds3 bounds;
};

Brick make_brick(const Scene& scene) {
    constexpr float extent = (side - 1) * 0.5f;
    Brick brick{};
    size_t index = 0;
    for (uint32_t z = 0; z < side; ++z)
        for (uint32_t y = 0; y < side; ++y)
            for (uint32_t x = 0; x < side; ++x)
                brick.points[index++] = scene.world({static_cast<float>(x) - extent,
                                                     static_cast<float>(y) - extent,
                                                     static_cast<float>(z) - extent});
    std::copy(brick.points.front().begin(), brick.points.front().end(), brick.bounds.lower);
    std::copy(brick.points.back().begin(), brick.points.back().end(), brick.bounds.upper);
    return brick;
}

template<class T, size_t Extent>
uint32_t append_bytes(std::vector<std::byte>& packed, std::span<T, Extent> section) {
    const auto offset = static_cast<uint32_t>(packed.size());
    const auto bytes = std::as_bytes(section);
    packed.insert(packed.end(), bytes.begin(), bytes.end());
    return offset;
}

size_t count_kind(std::span<const BrickInstruction> instructions, BrickInstructionKind kind) {
    return std::count_if(instructions.begin(), instructions.end(),
                         [kind](const BrickInstruction& instruction) { return instruction.kind == kind; });
}

struct Counts {
    size_t full_primitives = 0;
    size_t selected_primitives = 0;
    size_t culled_primitives = 0;
    size_t resets = 0;
    size_t negative_samples = 0;
    size_t positive_samples = 0;
    size_t zero_samples = 0;
    size_t saturated_samples = 0;
    size_t bit_mismatches = 0;
    size_t nonfinite_samples = 0;
    size_t cpu_gpu_errors = 0;
    float max_cpu_gpu_error_mm = 0;

    bool ok() const {
        return bit_mismatches == 0 && nonfinite_samples == 0 && cpu_gpu_errors == 0 &&
               negative_samples > 0 && positive_samples > 0;
    }
};

void verify_selection(const Scene& scene, std::span<const BrickInstruction> selected, const Counts& counts) {
    if (counts.culled_primitives != scene.expected_culled || counts.resets != scene.expected_resets) {
        std::fprintf(stderr, "BRICK_BAKE_GPU_SELECTION_ERROR case=%s culled=%zu expected_culled=%zu "
                             "resets=%zu expected_resets=%zu\n",
                     scene.name, counts.culled_primitives, scene.expected_culled,
                     counts.resets, scene.expected_resets);
        throw std::runtime_error("Unexpected selection in the brick fixture");
    }
    for (const uint32_t id : scene.fallback_ids) {
        if (std::none_of(selected.begin(), selected.end(), [id](const BrickInstruction& instruction) {
                return instruction.kind == BrickInstructionKind::Edit && instruction.edit_index == id;
            })) {
            throw std::runtime_error("Brick fixture discarded a fallback primitive");
        }
    }
}

void print_slice(const char* name, std::span<const float> result) {
    constexpr size_t z = 4;
    constexpr size_t slice_size = side * side;
    constexpr size_t offset = z * slice_size;
    std::printf("BRICK_BAKE_GPU_SLICE scene=%s z=%zu", name, z);
    const auto print_plane = [](const char* label, std::span<const float> values) {
        std::printf(" %s=%.9g", label, values.front());
        for (float value : values.subspan(1)) std::printf(",%.9g", value);
    };
    print_plane("full", result.subspan(offset, slice_size));
    print_plane("selected", result.subspan(point_count + offset, slice_size));
    std::putchar('\n');
}

Counts run_case(BenchGpuBudget& budget, const Scene& scene) {
    const Brick brick = make_brick(scene);
    const sdf::BrickProgram program(scene.edits, scene.full, band, scene.culling);
    const auto selected = program.select(brick.bounds);
    Counts counts;
    counts.full_primitives = count_kind(scene.full, BrickInstructionKind::Edit);
    counts.selected_primitives = count_kind(selected, BrickInstructionKind::Edit);
    if (counts.selected_primitives > counts.full_primitives)
        throw std::runtime_error("Brick fixture selected more primitives than the full program");
    counts.culled_primitives = counts.full_primitives - counts.selected_primitives;
    counts.resets = count_kind(selected, BrickInstructionKind::ResetToPositiveBand);
    verify_selection(scene, selected, counts);

    for (const auto& probe : scene.probes) {
        const auto position = scene.world(probe.local);
        const float expected = program.eval_full(as_vec3(position));
        const bool on_grid = std::find(brick.points.begin(), brick.points.end(), position) != brick.points.end();
        if (!on_grid || !std::isfinite(expected) || std::abs(expected - probe.expected) > tolerance_mm) {
            std::fprintf(stderr, "BRICK_BAKE_GPU_PROBE_ERROR case=%s x=%.9g y=%.9g z=%.9g "
                                 "actual_mm=%.9g expected_mm=%.9g on_grid=%d\n",
                         scene.name, position[0], position[1], position[2], expected, probe.expected, on_grid);
            throw std::runtime_error("Brick fixture failed its reference probe");
        }
    }

    std::vector<std::byte> input;
    append_bytes(input, std::span(scene.edits));
    const auto full_offset = append_bytes(input, std::span(scene.full));
    const auto selected_offset = append_bytes(input, std::span(selected));
    const auto points_offset = append_bytes(input, std::span(brick.points));
    const std::array constants{
        static_cast<uint32_t>(scene.edits.size()), full_offset, static_cast<uint32_t>(scene.full.size()),
        selected_offset, static_cast<uint32_t>(selected.size()), points_offset, point_count,
        std::bit_cast<uint32_t>(band),
        std::bit_cast<uint32_t>(program.evaluation_band()),
    };

    std::array<float, 2 * point_count> result;
    compute_readback(budget, brick_program_gpu_bytecode, input, result, constants, point_count, groups_per_batch);
    bool printed_error = false;
    for (size_t i = 0; i < point_count; ++i) {
        const float full = result[i], reduced = result[point_count + i];
        const float ref = program.eval_full(as_vec3(brick.points[i]));
        const bool finite = std::isfinite(full) && std::isfinite(reduced) && std::isfinite(ref);
        const bool equal = std::bit_cast<uint32_t>(full) == std::bit_cast<uint32_t>(reduced);
        const float error = finite ? std::abs(full - ref) : std::numeric_limits<float>::infinity();
        counts.negative_samples += full < 0;
        counts.positive_samples += full > 0;
        counts.zero_samples += full == 0;
        counts.saturated_samples += std::abs(full) == band;
        counts.bit_mismatches += !equal;
        counts.nonfinite_samples += !finite;
        counts.cpu_gpu_errors += error > tolerance_mm;
        counts.max_cpu_gpu_error_mm = std::max(counts.max_cpu_gpu_error_mm, error);
        if ((!equal || error > tolerance_mm) && !printed_error) {
            const auto& p = brick.points[i];
            std::fprintf(stderr, "BRICK_BAKE_GPU_MISMATCH case=%s sample=%zu x=%.9g y=%.9g z=%.9g "
                                 "cpu=%.9g full=%.9g selected=%.9g full_hex=%08x selected_hex=%08x\n",
                         scene.name, i, p[0], p[1], p[2], ref, full, reduced,
                         std::bit_cast<uint32_t>(full), std::bit_cast<uint32_t>(reduced));
            printed_error = true;
        }
    }

    std::printf("BRICK_BAKE_GPU_CASE case=%s samples=%u full_instructions=%zu selected_instructions=%zu "
                "full_primitives=%zu selected_primitives=%zu culled_primitives=%zu resets=%zu fallback_primitives=%zu "
                "negative_samples=%zu positive_samples=%zu zero_samples=%zu saturated_samples=%zu "
                "max_cpu_gpu_error_mm=%.9g bit_mismatches=%zu nonfinite_samples=%zu cpu_gpu_errors=%zu\n",
                scene.name, point_count, scene.full.size(), selected.size(), counts.full_primitives,
                counts.selected_primitives, counts.culled_primitives, counts.resets, scene.fallback_ids.size(),
                counts.negative_samples, counts.positive_samples, counts.zero_samples, counts.saturated_samples,
                counts.max_cpu_gpu_error_mm, counts.bit_mismatches, counts.nonfinite_samples, counts.cpu_gpu_errors);
    if (counts.ok()) print_slice(scene.name, result);
    return counts;
}

Scene make_conservative_culling() {
    // Проверяет GPU-отсев вращённого RoundCone и удалённого Torus при штатном ConservativeAll.
    Scene scene{"conservative_culling", {12, -6, 4}, 2, 0, sdf::CullingMode::ConservativeAll};
    scene.box({-1.5f, 0.5f, -0.5f}, {1.25f, 0.625f, 1.25f}, Operation::Union, BlendMode::None, 0.0f, true);
    scene.fallback_ids.clear();
    scene.add(PrimitiveType::RoundCone, {0.5f, -0.5f, 0.0f}, {0.0f, -1.5f, 0.0f}, Operation::Union, BlendMode::Smooth, 0.5f, false);
    auto& near_rc = scene.edits.back();
    near_rc.params[3] = 0.0f; near_rc.params[4] = 1.5f; near_rc.params[5] = 0.0f;
    near_rc.params[6] = 0.8f; near_rc.params[7] = 0.4f;
    near_rc.transform = sdf::make_transform(as_vec3(scene.world({0.5f, -0.5f, 0.0f})),
                                            hlslpp::float4(0.0f, 0.3826834f, 0.0f, 0.9238795f), 1.0f);

    scene.add(PrimitiveType::RoundCone, {96.0f, 0.0f, 0.0f}, {0.0f, -2.0f, 0.0f}, Operation::Union, BlendMode::Smooth, 1.0f, false);
    auto& far_rc = scene.edits.back();
    far_rc.params[3] = 0.0f; far_rc.params[4] = 2.0f; far_rc.params[5] = 0.0f;
    far_rc.params[6] = 1.0f; far_rc.params[7] = 0.5f;
    far_rc.transform = sdf::make_transform(as_vec3(scene.world({96.0f, 0.0f, 0.0f})),
                                           hlslpp::float4(0.0f, 0.3826834f, 0.0f, 0.9238795f), 1.5f);

    scene.add(PrimitiveType::Torus, {-64.0f, 64.0f, -64.0f}, {2.0f, 1.0f, 0.0f});
    scene.fallback_ids.clear();
    return scene;
}

int run(BenchGpuBudget& budget) {
    const std::array scenes{make_remote_intersect(), make_nested_smooth(), make_fallback(),
                            make_round_culling(), make_conservative_culling()};
    Counts total;
    size_t passed = 0;
    for (const auto& scene : scenes) {
        const auto result = run_case(budget, scene);
        passed += result.ok();
        total.full_primitives += result.full_primitives;
        total.selected_primitives += result.selected_primitives;
        total.culled_primitives += result.culled_primitives;
        total.bit_mismatches += result.bit_mismatches;
        total.max_cpu_gpu_error_mm = std::max(total.max_cpu_gpu_error_mm, result.max_cpu_gpu_error_mm);
    }
    if (passed != scenes.size()) return 1;

    std::printf("BRICK_BAKE_GPU_PASS cases=%zu samples=%zu full_primitives=%zu selected_primitives=%zu "
                "culled_primitives=%zu max_cpu_gpu_error_mm=%.9g bit_mismatches=%zu\n",
                passed, scenes.size() * point_count, total.full_primitives, total.selected_primitives,
                total.culled_primitives, total.max_cpu_gpu_error_mm, total.bit_mismatches);
    return 0;
}
} // namespace

int main(int argc, char**) {
    if (argc == 1) return run_guarded_bench(run);
    std::fprintf(stderr, "Usage: brick_program_gpu_bench\n");
    return 1;
}
