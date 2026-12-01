#include "brick_program.h"
#include "sdf_cpu_api.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
using sdf::Bounds3;
using sdf::BrickInstruction;
using sdf::BrickInstructionKind;
using sdf::BrickProgram;
using sdf::Vec3;
using sdf_engine::BlendMode;
using sdf_engine::Edit;
using sdf_engine::Operation;
using sdf_engine::PrimitiveType;

constexpr float kBand = 1.0f;
constexpr int kBrickSide = 8;
constexpr Bounds3 kBrick{{-1, -1, -1}, {1, 1, 1}};
constexpr BrickInstruction kBegin{BrickInstructionKind::Begin};
constexpr std::array kOperations{Operation::Union, Operation::Difference,
                                 Operation::Intersect, Operation::Inset};
constexpr std::array kBlends{BlendMode::None, BlendMode::Smooth,
                            BlendMode::Chamfer, BlendMode::InvertedRound};

BrickInstruction leaf(std::uint32_t index) {
    return {BrickInstructionKind::Edit, index};
}

BrickInstruction end(Operation op = Operation::Union, BlendMode blend = BlendMode::None,
                     float k = 0) {
    return {BrickInstructionKind::End, 0, op, blend, k};
}

Edit box(Vec3 center, Vec3 size = Vec3(1.5f, 1.5f, 1.5f),
         Operation op = Operation::Union, BlendMode blend = BlendMode::None, float k = 0) {
    Edit edit{};
    edit.type = PrimitiveType::Box;
    edit.op = op;
    edit.blend = blend;
    edit.blend_radius_k = k;
    edit.transform = sdf::make_transform(center, hlslpp::float4(0, 0, 0, 1), 1);
    edit.params[0] = size.x;
    edit.params[1] = size.y;
    edit.params[2] = size.z;
    return edit;
}

float primitive(const Edit& edit, Vec3 point) {
    return sdf::eval_primitive_world(edit.type, point, edit.transform, edit.params);
}

// Эталон начинает с большого положительного поля и ограничивает только готовый результат.
// Так он не повторяет расчёт рабочего диапазона, проверяемый этими тестами.

float reference_scope(std::span<const Edit> edits, std::span<const BrickInstruction> source,
                      std::size_t& cursor, Vec3 point) {
    constexpr float positive_seed = 1.0e20f;
    float accumulated = positive_seed;
    while (cursor < source.size()) {
        const auto& instruction = source[cursor];
        if (instruction.kind == BrickInstructionKind::End) return accumulated;
        ++cursor;
        if (instruction.kind == BrickInstructionKind::Begin) {
            const float operand = reference_scope(edits, source, cursor, point);
            const auto& close = source[cursor++];
            accumulated = sdf::apply_operation(close.op, close.blend, accumulated, operand, close.k);
        } else {
            const auto& edit = edits[instruction.edit_index];
            accumulated = sdf::apply_operation(edit.op, edit.blend, accumulated,
                                               primitive(edit, point), edit.blend_radius_k);
        }
    }
    return accumulated;
}

float reference(std::span<const Edit> edits, std::span<const BrickInstruction> source,
                Vec3 point, float band = kBand) {
    std::size_t cursor = 0;
    const float raw = reference_scope(edits, source, cursor, point);
    return std::clamp(raw, -band, band);
}

struct Coverage {
    unsigned bricks = 0;
    unsigned samples = 0;
    unsigned negative = 0;
    unsigned zero = 0;
    unsigned positive = 0;
};

std::vector<BrickInstruction> compare_brick(const BrickProgram& program,
                                           std::span<const Edit> edits,
                                           std::span<const BrickInstruction> source,
                                           const Bounds3& brick, Coverage& coverage) {
    const auto selected = program.select(brick);
    const auto coordinate = [&](int axis, int cell) {
        const float fraction = (static_cast<float>(cell) + 0.5f) / kBrickSide;
        return brick.lower[axis] + (brick.upper[axis] - brick.lower[axis]) * fraction;
    };
    ++coverage.bricks;
    for (int z = 0; z < kBrickSide; ++z) {
        for (int y = 0; y < kBrickSide; ++y) {
            for (int x = 0; x < kBrickSide; ++x) {
                CAPTURE(x, y, z);
                const Vec3 point(coordinate(0, x), coordinate(1, y), coordinate(2, z));
                const float expected = reference(edits, source, point, program.band());
                const auto expected_bits = std::bit_cast<std::uint32_t>(expected);
                REQUIRE(std::bit_cast<std::uint32_t>(program.eval_full(point)) == expected_bits);
                REQUIRE(std::bit_cast<std::uint32_t>(program.eval_selected(selected, point)) ==
                        expected_bits);
                ++coverage.samples;
                coverage.negative += expected < 0.0f;
                coverage.zero += expected == 0.0f;
                coverage.positive += expected > 0.0f;
            }
        }
    }
    return selected;
}

std::size_t count_kind(std::span<const BrickInstruction> stream, BrickInstructionKind kind) {
    return static_cast<std::size_t>(std::count_if(stream.begin(), stream.end(),
        [kind](const BrickInstruction& instruction) { return instruction.kind == kind; }));
}
} // namespace

TEST_CASE("Brick selection matches the full stack for every allowed operation and blend",
          "[sdf][brick_program]") {
    Coverage coverage;
    constexpr float k = 0.75f;
    for (const bool nested : {false, true}) {
        for (const bool group_operand : {false, true}) {
            for (const auto op : kOperations) {
                // На корне допустимы только Union и Difference. Ограничение отдельно проверено ниже.
                if (!nested && (op == Operation::Intersect || op == Operation::Inset)) continue;
                for (const auto blend : kBlends) {
                    for (int position = 0; position < 3; ++position) {
                        for (const float center : {0.125f, 40.0f}) {
                            CAPTURE(nested, group_operand, static_cast<unsigned>(op),
                                    static_cast<unsigned>(blend), position, center);
                            const std::array edits{
                                box(Vec3(-0.5f, 0, 0)),
                                box(Vec3(0.625f, 0.5f, 0), Vec3(1, 1, 1)),
                                box(Vec3(center, -0.25f, 0), Vec3(1.5f, 1.25f, 1),
                                    group_operand ? Operation::Union : op,
                                    group_operand ? BlendMode::None : blend, group_operand ? 0 : k),
                            };
                            std::vector<BrickInstruction> source;
                            if (nested) source.push_back(kBegin);
                            std::uint32_t base_index = 0;
                            for (int slot = 0; slot < 3; ++slot) {
                                if (slot != position) {
                                    source.push_back(leaf(base_index++));
                                } else if (group_operand) {
                                    source.insert(source.end(), {kBegin, leaf(2), end(op, blend, k)});
                                } else {
                                    source.push_back(leaf(2));
                                }
                            }
                            if (nested) source.push_back(end());
                            const BrickProgram program(edits, source, kBand);
                            compare_brick(program, edits, source, kBrick, coverage);
                        }
                    }
                }
            }
        }
    }
    REQUIRE(coverage.bricks == 288);
    REQUIRE(coverage.samples == 147456);
    std::cout << "brick_program matrix: bricks=" << coverage.bricks
              << " samples=" << coverage.samples << " op_blend_pairs=16 positions=3\n";
}

TEST_CASE("Far intersection resets its own group and later union restores material",
          "[sdf][brick_program]") {
    const std::array edits{
        box(Vec3(-2, 0, 0)), box(Vec3(0, 0, 0)), box(Vec3(2, 0, 0)),
        box(Vec3(100, 0, 0), Vec3(1, 1, 1), Operation::Intersect, BlendMode::Smooth, 0.75f),
        box(Vec3(4, 0, 0)), box(Vec3(200, 0, 0)),
        box(Vec3(-200, 0, 0), Vec3(1, 1, 1), Operation::Difference, BlendMode::Chamfer, 0.75f),
    };
    const std::array source{leaf(0), kBegin, leaf(1), kBegin, leaf(2), leaf(3), leaf(4), end(),
                            end(), leaf(5), leaf(6)};
    const Bounds3 brick{{-3, -4, -4}, {5, 4, 4}};
    const BrickProgram program(edits, source, kBand);
    Coverage coverage;
    const auto selected = compare_brick(program, edits, source, brick, coverage);
    const auto selected_leaves = count_kind(selected, BrickInstructionKind::Edit);
    const auto resets = count_kind(selected, BrickInstructionKind::ResetToPositiveBand);
    REQUIRE(selected_leaves == 4);
    REQUIRE(resets == 1);
    REQUIRE(program.eval_selected(selected, Vec3(-2, 0, 0)) < 0.0f);
    REQUIRE(program.eval_selected(selected, Vec3(0, 0, 0)) < 0.0f);
    REQUIRE(program.eval_selected(selected, Vec3(2, 0, 0)) == kBand);
    REQUIRE(program.eval_selected(selected, Vec3(4, 0, 0)) < 0.0f);
    std::cout << "brick_program reset example: samples=" << coverage.samples
              << " source_primitive_evals=" << edits.size() * coverage.samples
              << " selected_primitive_evals=" << selected_leaves * coverage.samples
              << " omitted_or_replaced_leaves=" << edits.size() - selected_leaves
              << " reset_instructions=" << resets << '\n';
}

TEST_CASE("Smooth grouped union makes a surface between disjoint boxes", "[sdf][brick_program]") {
    // Между кирпичом и каждой коробкой есть зазор, который перекрывает гладкое объединение.
    const std::array edits{box(Vec3(-0.75f, 0, 0), Vec3(1, 1, 1)),
                           box(Vec3(0.75f, 0, 0), Vec3(1, 1, 1))};
    const std::array source{kBegin, leaf(0), end(), kBegin, leaf(1),
                            end(Operation::Union, BlendMode::Smooth, 1.25f)};
    const Bounds3 gap{{-0.1640625f, 0.3828125f, -0.1875f},
                      {0.2109375f, 0.7578125f, 0.1875f}};
    REQUIRE(sdf::primitive_bounds(edits[0].type, edits[0].transform, edits[0].params).upper[0] <
            gap.lower[0]);
    REQUIRE(sdf::primitive_bounds(edits[1].type, edits[1].transform, edits[1].params).lower[0] >
            gap.upper[0]);
    REQUIRE(primitive(edits[0], Vec3(0, 0, 0)) == 0.25f);
    REQUIRE(primitive(edits[1], Vec3(0, 0, 0)) == 0.25f);
    REQUIRE(reference(edits, source, Vec3(0, 0, 0)) == -0.0625f);
    const BrickProgram program(edits, source, kBand);
    Coverage coverage;
    const auto selected = compare_brick(program, edits, source, gap, coverage);
    const Vec3 surface(0, 0.6875f, 0);
    REQUIRE(reference(edits, source, surface) == 0.0f);
    REQUIRE(program.eval_selected(selected, surface) == 0.0f);
    REQUIRE(count_kind(selected, BrickInstructionKind::Edit) == 2);
    REQUIRE(coverage.negative > 0);
    REQUIRE(coverage.zero > 0);
    REQUIRE(coverage.positive > 0);
    std::cout << "brick_program smooth bridge: samples=" << coverage.samples
              << " inside=" << coverage.negative << " surface=" << coverage.zero
              << " outside=" << coverage.positive << '\n';
}

TEST_CASE("Brick program preserves raw leaf and group distances between blends",
          "[sdf][brick_program]") {
    const std::array edits{
        box(Vec3(2.25f, 0, 0), Vec3(1, 1, 1), Operation::Union, BlendMode::Smooth, 1.0f),
        box(Vec3(0, 0, 0), Vec3(8, 8, 8)),
        box(Vec3(1.5f, 0, 0), Vec3(1, 1, 1), Operation::Difference, BlendMode::Smooth, 1.0f),
        box(Vec3(1.5f, 0, 0), Vec3(1, 1, 1), Operation::Union, BlendMode::Smooth, 1.0f),
    };
    const Vec3 origin(0, 0, 0);
    Coverage coverage;
    SECTION("raw operand exceeds the band and remains within the smooth region") {
        const std::array source{leaf(0)};
        const BrickProgram program(edits, source, kBand);
        REQUIRE(reference(edits, source, origin) == kBand);
        compare_brick(program, edits, source, kBrick, coverage);
    }
    SECTION("raw primitive distance feeds the later smooth difference") {
        const std::array source{leaf(1), leaf(2)};
        const BrickProgram program(edits, source, kBand);
        REQUIRE(reference(edits, source, origin, program.band()) == -1.0f);
        compare_brick(program, edits, source, kBrick, coverage);
    }
    SECTION("raw completed group feeds the later smooth union") {
        const std::array source{kBegin, leaf(1), end(Operation::Difference, BlendMode::Smooth, 1.0f),
                                leaf(3)};
        const BrickProgram program(edits, source, kBand);
        REQUIRE(reference(edits, source, origin, program.band()) == kBand);
        compare_brick(program, edits, source, kBrick, coverage);
    }
    SECTION("empty completed group is still an operand in the parent") {
        const std::array source{kBegin, end(Operation::Union, BlendMode::Smooth, 1.0f)};
        const BrickProgram program(edits, source, kBand);
        REQUIRE(reference(edits, source, origin, program.band()) == kBand);
        compare_brick(program, edits, source, kBrick, coverage);
    }
}

TEST_CASE("Chamfered slab surface survives bands narrower than its blend radius",
          "[sdf][brick_program][blend_band]") {
    Edit x_slab = box(Vec3(0, 0, 0), Vec3(7, 40, 40));
    Edit z_slab = box(Vec3(0, 0, 0), Vec3(40, 40, 5), Operation::Intersect,
                      BlendMode::Chamfer, 0.875f);
    const std::array edits{x_slab, z_slab};
    const std::array source{kBegin, leaf(0), leaf(1), end()};
    const Vec3 surface(0, 0, -2.5f);
    for (const float spacing : {1.0f, 0.5f, 0.25f}) {
        const float band = 0.8660254037844386f * spacing;
        CAPTURE(spacing, band);
        const BrickProgram program(edits, source, band);
        REQUIRE(program.evaluation_band() > band + 0.875f);
        const float value = program.eval_full(surface);
        REQUIRE(std::isfinite(value));
        REQUIRE(std::abs(value) <= 1e-6f);
        Coverage coverage;
        compare_brick(program, edits, source, kBrick, coverage);
    }
}

TEST_CASE("Inset chains keep the requested output band after repeated smooth-depth growth",
          "[sdf][brick_program][blend_band]") {
    SECTION("repeated links count and an unused large-k edit does not") {
        const std::array edits{
            box(Vec3(0, 0, 0), Vec3(2.0e6f, 2.0e6f, 2.0e6f)),
            box(Vec3(0, 0, 0), Vec3(2.0e6f, 2.0e6f, 2.0e6f), Operation::Inset, BlendMode::None, 0.3f),
            box(Vec3(100, 0, 0), Vec3(1, 1, 1), Operation::Inset, BlendMode::None, 20.0f),
        };
        const std::array source{kBegin, leaf(0), leaf(1), leaf(1), end()};
        const BrickProgram program(edits, source, 1.0f);
        REQUIRE(program.evaluation_band() > 1.6f);
        REQUIRE(program.evaluation_band() < 1.7f);
        REQUIRE(program.eval_full(Vec3(0, 0, 0)) == -1.0f);
        REQUIRE(reference(edits, source, Vec3(0, 0, 0), program.band()) == -1.0f);
        Coverage coverage;
        compare_brick(program, edits, source, kBrick, coverage);
    }

    SECTION("one thousand links preserve the narrow requested band") {
        constexpr float band = 0.216506347f;
        const std::array edits{
            box(Vec3(0, 0, 0), Vec3(2.0e6f, 2.0e6f, 2.0e6f)),
            box(Vec3(0, 0, 0), Vec3(2.0e6f, 2.0e6f, 2.0e6f), Operation::Inset,
                BlendMode::None, 0.89f),
        };
        std::vector<BrickInstruction> source{ kBegin, leaf(0) };
        source.insert(source.end(), 1000, leaf(1));
        source.push_back(end());
        const BrickProgram program(edits, source, band);
        REQUIRE(program.evaluation_band() > band + 1000.0f * 0.89f);
        REQUIRE(program.eval_full(Vec3(0, 0, 0)) == -band);
        REQUIRE(reference(edits, source, Vec3(0, 0, 0), program.band()) == -band);
    }

    SECTION("ten thousand nested End inset operations retain the narrow band") {
        constexpr float band = 0.216506347f;
        const std::array edits{
            box(Vec3(0, 0, 0), Vec3(2.0e6f, 2.0e6f, 2.0e6f)),
            box(Vec3(0, 0, 0), Vec3(2.0e6f, 2.0e6f, 2.0e6f)),
        };
        std::vector<BrickInstruction> source{kBegin, leaf(0)};
        for (int i = 0; i < 10000; ++i) {
            source.push_back(kBegin);
            source.push_back(leaf(1));
            source.push_back(end(Operation::Inset, BlendMode::None, 0.99f));
        }
        source.push_back(end());
        const BrickProgram program(edits, source, band);
        REQUIRE(program.evaluation_band() > band + 10000.0f * 0.99f);
        REQUIRE(program.eval_full(Vec3(0, 0, 0)) == -band);
        REQUIRE(reference(edits, source, Vec3(0, 0, 0), program.band()) == -band);
    }
}

TEST_CASE("Evaluation band includes group-end blends, zero k is inert, and overflow rejects",
          "[sdf][brick_program][blend_band]") {
    const std::array edits{box(Vec3(0, 0, 0)), box(Vec3(1, 0, 0), Vec3(1, 1, 1),
        Operation::Union, BlendMode::Chamfer, 0.0f)};
    SECTION("group End contributes even when k exceeds B") {
        const std::array source{kBegin, leaf(0), end(Operation::Union, BlendMode::Chamfer, 1.25f)};
        const BrickProgram program(edits, source, 1.0f);
        REQUIRE(program.evaluation_band() > 2.25f);
        Coverage coverage;
        compare_brick(program, edits, source, kBrick, coverage);
    }
    SECTION("zero k does not enlarge the band") {
        const std::array source{leaf(1)};
        const BrickProgram program(edits, source, 1.0f);
        REQUIRE(program.evaluation_band() == 1.0f);
    }
    SECTION("finite band plus maximum finite k overflows") {
        const std::array source{kBegin, leaf(0), end(Operation::Union, BlendMode::Chamfer,
            std::numeric_limits<float>::max())};
        REQUIRE_THROWS_AS((BrickProgram(edits, source, 1.0f)), std::overflow_error);
    }
    SECTION("maximum finite band plus positive k overflows") {
        const std::array source{kBegin, leaf(0), end(Operation::Union, BlendMode::Chamfer, 1.0f)};
        REQUIRE_THROWS_AS((BrickProgram(edits, source, std::numeric_limits<float>::max())),
                          std::overflow_error);
    }
}

TEST_CASE("All profiles preserve the unbounded field with k wider than storage and empty groups",
          "[sdf][brick_program][blend_band]") {
    Coverage coverage;
    for (const float output_band : {0.125f, 1.0f}) {
        for (const auto op : kOperations) {
            for (const auto blend : kBlends) {
                for (int operand_kind = 0; operand_kind < 3; ++operand_kind) {
                    CAPTURE(output_band, static_cast<unsigned>(op), static_cast<unsigned>(blend), operand_kind);
                    const std::array edits{
                        box(Vec3(-0.375f, 0.25f, 0), Vec3(3, 2, 2.5f)),
                        box(Vec3(0.625f, -0.375f, 0), Vec3(1.5f, 2.5f, 2),
                            operand_kind == 0 ? op : Operation::Union,
                            operand_kind == 0 ? blend : BlendMode::None,
                            operand_kind == 0 ? 2.75f : 0.0f),
                    };
                    std::vector<BrickInstruction> source{kBegin, leaf(0)};
                    if (operand_kind == 0) source.push_back(leaf(1));
                    else {
                        source.push_back(kBegin);
                        if (operand_kind == 1) source.push_back(leaf(1));
                        source.push_back(end(op, blend, 2.75f));
                    }
                    source.push_back(end());
                    // Один и тот же независимый raw-эталон проверяет правку, End
                    // и пустой операнд; его диапазон не зависит от B или W.
                    const BrickProgram program(edits, source, output_band);
                    compare_brick(program, edits, source, kBrick, coverage);
                }
            }
        }
    }
    REQUIRE(coverage.bricks == 96);
}

TEST_CASE("Brick selection retains distant leaves whose distance bound is unproved",
          "[sdf][brick_program]") {
    const Vec3 center(100, 0, 0);
    std::array edits{box(center), box(center), box(center), box(center)};
    edits[0].type = PrimitiveType::Torus;
    edits[0].params[0] = 2;
    edits[0].params[1] = 1;
    edits[1].transform = sdf::make_transform(center, hlslpp::float4(0, 0, 0, 1), 2);
    edits[2].transform = sdf::make_transform(center,
        hlslpp::float4(0, 0, 0.38268343236f, 0.92387953251f), 1);
    for (const auto& edit : edits) {
        REQUIRE(sdf::primitive_bounds(edit.type, edit.transform, edit.params).lower[0] > kBrick.upper[0]);
    }
    const std::array source{kBegin, leaf(0), leaf(1), leaf(2), leaf(3), end()};
    const BrickProgram program(edits, source, kBand, sdf::CullingMode::StrictExact);
    Coverage coverage;
    const auto selected = compare_brick(program, edits, source, kBrick, coverage);
    std::vector<std::uint32_t> selected_indices;
    for (const auto& instruction : selected) {
        if (instruction.kind == BrickInstructionKind::Edit) {
            selected_indices.push_back(instruction.edit_index);
        }
    }
    REQUIRE(selected_indices == std::vector<std::uint32_t>{0, 1, 2});
    REQUIRE(count_kind(selected, BrickInstructionKind::ResetToPositiveBand) == 0);

    constexpr float far = 0x1p55f;
    const auto extreme = program.select(Bounds3{{far, far, far}, {far, far, far}});
    REQUIRE(count_kind(extreme, BrickInstructionKind::Edit) == edits.size());
}

TEST_CASE("Brick program validates the source and supports eight nested groups", "[sdf][brick_program]") {
    const std::array edits{box(Vec3(0, 0, 0))};
    const auto rejects = [&](std::initializer_list<BrickInstruction> source) {
        REQUIRE_THROWS_AS((BrickProgram(edits, source, kBand)), std::invalid_argument);
    };
    rejects({end()});
    rejects({kBegin, leaf(0)});
    rejects({leaf(static_cast<std::uint32_t>(edits.size()))});
    rejects({{BrickInstructionKind::ResetToPositiveBand}});
    rejects({{static_cast<BrickInstructionKind>(255)}});
    rejects({kBegin, end(Operation::COUNT)});
    rejects({kBegin, end(Operation::Union, BlendMode::COUNT)});
    for (const auto op : {Operation::Intersect, Operation::Inset}) {
        CAPTURE(static_cast<unsigned>(op));
        auto invalid = edits;
        invalid[0].op = op;
        const std::array source{leaf(0)};
        REQUIRE_THROWS_AS((BrickProgram(invalid, source, kBand)), std::invalid_argument);
        rejects({kBegin, leaf(0), end(op)});
    }
    const std::array source{leaf(0)};
    for (const float band : {0.0f, -1.0f, std::numeric_limits<float>::infinity(),
                             std::numeric_limits<float>::quiet_NaN()}) {
        CAPTURE(band);
        REQUIRE_THROWS_AS((BrickProgram(edits, source, band)), std::invalid_argument);
    }
    for (const auto& [op, blend] : {std::pair{Operation::COUNT, BlendMode::None},
                                    std::pair{Operation::Union, BlendMode::COUNT}}) {
        auto invalid = edits;
        invalid[0].op = op;
        invalid[0].blend = blend;
        REQUIRE_THROWS_AS((BrickProgram(invalid, source, kBand)), std::invalid_argument);
    }
    auto invalid_type = edits;
    invalid_type[0].type = PrimitiveType::COUNT;
    REQUIRE_THROWS_AS((BrickProgram(invalid_type, source, kBand)), std::invalid_argument);
    for (const float strength : {-0.25f, std::numeric_limits<float>::infinity(),
                                 std::numeric_limits<float>::quiet_NaN()}) {
        CAPTURE(strength);
        auto invalid = edits;
        invalid[0].blend_radius_k = strength;
        REQUIRE_THROWS_AS((BrickProgram(invalid, source, kBand)), std::invalid_argument);
        rejects({kBegin, leaf(0), end(Operation::Union, BlendMode::Smooth, strength)});
    }
    const BrickProgram flat(edits, source, kBand);
    const float inf = std::numeric_limits<float>::infinity();
    const float nan = std::numeric_limits<float>::quiet_NaN();
    for (const auto& bad : {Bounds3{{1, 0, 0}, {0, 0, 0}},
                            Bounds3{{-inf, 0, 0}, {1, 1, 1}},
                            Bounds3{{0, 0, 0}, {1, nan, 1}}}) {
        REQUIRE_THROWS_AS(flat.select(bad), std::invalid_argument);
    }
    REQUIRE_NOTHROW(flat.select(Bounds3{{0, 0, 0}, {0, 0, 0}}));
    std::vector<BrickInstruction> deep(8, kBegin);
    deep.push_back(leaf(0));
    deep.insert(deep.end(), 8, end());
    const BrickProgram program(edits, deep, kBand);
    Coverage coverage;
    compare_brick(program, edits, deep, kBrick, coverage);
    deep.insert(deep.begin(), kBegin);
    deep.push_back(end());
    REQUIRE_THROWS_AS((BrickProgram(edits, deep, kBand)), std::invalid_argument);
}

TEST_CASE("Brick program guards malformed selected streams and validates fallback edits",
          "[sdf][brick_program]") {
    const Vec3 origin(0, 0, 0);
    const std::array source{leaf(0)};
    std::array edits{box(Vec3(100, 0, 0))};

    SECTION("selected stream validation") {
        const BrickProgram program(edits, source, kBand);
        const auto rejects = [&](std::initializer_list<BrickInstruction> selected) {
            REQUIRE_THROWS_AS(program.eval_selected(selected, origin), std::invalid_argument);
        };
        rejects({leaf(1)});
        rejects({leaf(std::numeric_limits<std::uint32_t>::max())});
        rejects({end()});
        rejects({kBegin, end(), end()});
        rejects({{BrickInstructionKind::ResetToPositiveBand}});
        rejects({kBegin, leaf(0)});
        rejects({kBegin, end(Operation::COUNT)});
        rejects({kBegin, end(Operation::Union, BlendMode::COUNT)});
        rejects({kBegin, end(Operation::Union, BlendMode::Smooth, -0.25f)});
        rejects({kBegin, end(Operation::Intersect)});
        std::vector<BrickInstruction> deep(9, kBegin);
        deep.insert(deep.end(), 9, end());
        REQUIRE_THROWS_AS(program.eval_selected(deep, origin), std::invalid_argument);
    }

    SECTION("fallback still validates primitive parameters") {
        edits[0].type = PrimitiveType::Torus;
        edits[0].params[1] = -0.25f;
        REQUIRE_THROWS_AS((BrickProgram(edits, source, kBand)), std::invalid_argument);
    }

    SECTION("an unrepresentable bound keeps a valid leaf in the stream") {
        // Полуширина по X переполняет float, но расстояние у центра задаёт узкая грань по Y/Z.
        auto extreme = box(origin, Vec3(0x1p29f, 1, 1));
        extreme.transform = sdf::make_transform(origin, hlslpp::float4(0, 0, 0, 1), 0x1p101f);
        REQUIRE_THROWS_AS(sdf::primitive_bounds(extreme.type, extreme.transform, extreme.params),
                          std::overflow_error);
        const std::array extended_edits{edits[0], extreme};
        const std::array extended_source{leaf(0), leaf(1)};
        const BrickProgram program(extended_edits, extended_source, kBand);
        Coverage coverage;
        const auto selected = compare_brick(program, extended_edits, extended_source, kBrick, coverage);
        REQUIRE(selected.size() == 1);
        REQUIRE(selected[0].kind == BrickInstructionKind::Edit);
        REQUIRE(selected[0].edit_index == 1);
        REQUIRE(program.eval_selected(selected, origin) == -kBand);
    }
}

TEST_CASE("ConservativeAll culls rotated RoundCone and select_local bounds W across 10k blended edits",
          "[sdf][brick_program][s6_local_band]") {
    std::vector<Edit> edits;
    std::vector<BrickInstruction> source;
    const hlslpp::float4 rot45(0.0f, 0.0f, 0.38268343236f, 0.92387953251f);

    // 10,000 blended edits spread along X, plus a local rotated RoundCone + Smooth Difference inside [-1, 1]^3
    for (int i = 0; i < 10000; ++i) {
        Edit rc{};
        rc.type = PrimitiveType::RoundCone;
        rc.op = Operation::Union;
        rc.blend = BlendMode::Smooth;
        rc.blend_radius_k = 0.5f;
        const float cx = (i == 0) ? 0.0f : 50.0f + float(i) * 4.0f;
        rc.transform = sdf::make_transform(Vec3(cx, 0.0f, 0.0f), rot45, (i == 0) ? 1.25f : 1.0f);
        rc.params[0] = 0.0f; rc.params[1] = -0.5f; rc.params[2] = 0.0f;
        rc.params[3] = 0.0f; rc.params[4] =  0.5f; rc.params[5] = 0.0f;
        rc.params[6] = 0.45f; rc.params[7] = 0.25f;
        edits.push_back(rc);
        source.push_back(leaf(static_cast<uint32_t>(i)));
    }
    // Add distant grouped operations (1000 nested groups far away + 1 local chamfered difference group)
    for (int g = 0; g < 1000; ++g) {
        Edit far_box = box(Vec3(200.0f + float(g) * 3.0f, 50.0f, 0.0f), Vec3(1.0f, 1.0f, 1.0f),
                           Operation::Union, BlendMode::Chamfer, 0.4f);
        const uint32_t idx = static_cast<uint32_t>(edits.size());
        edits.push_back(far_box);
        source.push_back(kBegin);
        source.push_back(leaf(idx));
        source.push_back(end(Operation::Union, BlendMode::Smooth, 0.3f));
    }
    {
        Edit local_cut = box(Vec3(0.3f, 0.0f, 0.0f), Vec3(0.6f, 0.6f, 0.6f),
                             Operation::Difference, BlendMode::Chamfer, 0.25f);
        const uint32_t idx = static_cast<uint32_t>(edits.size());
        edits.push_back(local_cut);
        source.push_back(leaf(idx));
    }

    const BrickProgram program(edits, source, 0.5f, sdf::CullingMode::ConservativeAll);
    const auto local = program.select_local(Bounds3{{-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, 1.0f}});

    // Global W would exceed 5700 mm; localized W_local stays tiny (< 4 mm) and < 10 instructions.
    REQUIRE(program.evaluation_band() > 5000.0f);
    REQUIRE(local.evaluation_band < 4.0f);
    REQUIRE(local.instructions.size() <= 4u);

    for (float z : {-0.75f, 0.0f, 0.75f}) {
        for (float y : {-0.75f, 0.0f, 0.75f}) {
            for (float x : {-0.75f, 0.0f, 0.75f}) {
                const Vec3 p(x, y, z);
                const float v_local = program.eval_selected_with_band(local.instructions, local.evaluation_band, p);
                const float v_full = program.eval_full(p);
                REQUIRE(std::bit_cast<uint32_t>(v_local) == std::bit_cast<uint32_t>(v_full));
            }
        }
    }
}

TEST_CASE("Default BrickProgram culling covers rotated scaled RoundCone, distant End(Smooth) groups, and 9e-4 ortho slack",
          "[sdf][brick_program][s8_culling]") {
    // 1. Default constructor (no explicit CullingMode) MUST cull distant rotated/scaled RoundCones!
    const float h45 = 0.5f * 0.78539816f;
    const hlslpp::float4 rot45(0.0f, std::sin(h45), 0.0f, std::cos(h45));
    Edit near_box = box(Vec3(0.0f, 0.0f, 0.0f), Vec3(4.0f, 4.0f, 4.0f));
    Edit far_rc{};
    far_rc.type = PrimitiveType::RoundCone;
    far_rc.op = Operation::Union;
    far_rc.blend = BlendMode::Smooth;
    far_rc.blend_radius_k = 1.0f;
    far_rc.transform = sdf::make_transform(Vec3(120.0f, 0.0f, 0.0f), rot45, 1.5f);
    far_rc.params[0] = 0.0f; far_rc.params[1] = -2.0f; far_rc.params[2] = 0.0f;
    far_rc.params[3] = 0.0f; far_rc.params[4] =  2.0f; far_rc.params[5] = 0.0f;
    far_rc.params[6] = 1.0f; far_rc.params[7] = 0.5f;

    // 2. Distant group wrapped in End(Union, Smooth, k=5.0) at x = [5.0 .. 9.0]: influences region [0.5 .. 1.5] via End.k!
    Edit blend_group_box = box(Vec3(7.0f, 0.0f, 0.0f), Vec3(4.0f, 4.0f, 4.0f));

    // 3. Adversarial 9e-4 non-orthonormal Box at x = 1000 (Gershgorin 3.05*rot_err test): boundary point at x = 1.5 must include if needed
    Edit ortho_box = box(Vec3(-1000.0f, 0.0f, 0.0f), Vec3(1990.0f, 20.0f, 20.0f));
    const float d9 = 1.0f - 9e-4f;
    ortho_box.transform.to_local[0][0] = d9;
    ortho_box.transform.to_local[1][1] = d9;
    ortho_box.transform.to_local[2][2] = d9;
    ortho_box.transform.to_local[0][1] = 4.5e-4f;
    ortho_box.transform.to_local[1][0] = 4.5e-4f;
    ortho_box.transform.to_local[0][3] = 1.0f - 9e-4f;

    const std::vector<Edit> edits{near_box, far_rc, blend_group_box, ortho_box};
    const std::vector<BrickInstruction> inst{
        leaf(0),
        leaf(1),
        kBegin, leaf(2), end(Operation::Union, BlendMode::Smooth, 5.0f),
        leaf(3),
    };
    const BrickProgram program(edits, inst, 0.5f);
    REQUIRE(program.culling_mode() == sdf::CullingMode::ConservativeAll);

    // Region near origin: far_rc (idx 1) MUST be culled, while blend_group_box (idx 2, 4.5 mm away < End.k=5.0) MUST be kept!
    const Bounds3 q_reg{{0.0f, -0.5f, -0.5f}, {1.8f, 0.5f, 0.5f}};
    const auto sel = program.select_local(q_reg);
    bool has_far_rc = false, has_blend_grp = false, has_ortho_box = false;
    for (const auto& s : sel.instructions) {
        if (s.kind == BrickInstructionKind::Edit) {
            if (s.edit_index == 1u) has_far_rc = true;
            if (s.edit_index == 2u) has_blend_grp = true;
            if (s.edit_index == 3u) has_ortho_box = true;
        }
    }
    REQUIRE(!has_far_rc);
    REQUIRE(has_blend_grp);
    REQUIRE(has_ortho_box);

    for (float x : {0.2f, 1.0f, 1.7f}) {
        const Vec3 p(x, 0.0f, 0.0f);
        REQUIRE(std::bit_cast<uint32_t>(program.eval_selected_with_band(sel.instructions, sel.evaluation_band, p)) ==
                std::bit_cast<uint32_t>(program.eval_full(p)));
    }
}

TEST_CASE("Nested group backward sensitivity propagation (P0-1) and group bounds ortho_scale (P1-1)",
          "[sdf][brick_program][regression]") {
    // P0-1: Begin .. Edit0(Box [-10,15]^3, k=0) .. Edit1(Sphere (17,0,0), r=0.5, Smooth, k=8) .. End(Union, k=0)
    // Inner Edit1 widens wp[1] to 8.6 while bd=1; Begin MUST propagate wp_req[1] so Edit0 survives!
    Edit edit0 = box(Vec3(2.5f, 0.0f, 0.0f), Vec3(25.0f, 20.0f, 20.0f));
    Edit edit1{};
    edit1.type = PrimitiveType::Capsule;
    edit1.op = Operation::Union;
    edit1.blend = BlendMode::Smooth;
    edit1.blend_radius_k = 8.0f;
    edit1.transform = sdf::make_transform(Vec3(17.0f, 0.0f, 0.0f), hlslpp::float4(0, 0, 0, 1), 1.0f);
    edit1.params[6] = 0.5f;

    const std::vector<Edit> edits1{edit0, edit1};
    const std::vector<BrickInstruction> inst1{
        kBegin, leaf(0), leaf(1), end(Operation::Union, BlendMode::None, 0.0f)
    };
    const BrickProgram prog1(edits1, inst1, 0.6f, sdf::CullingMode::ConservativeAll);
    const auto sel1 = prog1.select_local(Bounds3{{16.9f, -0.1f, -0.1f}, {17.6f, 0.1f, 0.1f}});
    for (float x : {16.95f, 17.0f, 17.5f}) {
        const Vec3 p(x, 0.0f, 0.0f);
        REQUIRE(std::bit_cast<uint32_t>(prog1.eval_selected_with_band(sel1.instructions, sel1.evaluation_band, p)) ==
                std::bit_cast<uint32_t>(prog1.eval_full(p)));
    }

    // Also test inside a Difference wrapper (swapping wp <-> wn across Begin)
    Edit base_block = box(Vec3(17.0f, 0.0f, 0.0f), Vec3(10.0f, 10.0f, 10.0f));
    const std::vector<Edit> edits_diff{base_block, edit0, edit1};
    const std::vector<BrickInstruction> inst_diff{
        leaf(0), kBegin, leaf(1), leaf(2), end(Operation::Difference, BlendMode::None, 0.0f)
    };
    const BrickProgram prog_diff(edits_diff, inst_diff, 0.6f, sdf::CullingMode::ConservativeAll);
    const auto sel_diff = prog_diff.select_local(Bounds3{{16.9f, -0.1f, -0.1f}, {17.6f, 0.1f, 0.1f}});
    for (float x : {16.95f, 17.0f, 17.5f}) {
        const Vec3 p(x, 0.0f, 0.0f);
        REQUIRE(std::bit_cast<uint32_t>(prog_diff.eval_selected_with_band(sel_diff.instructions, sel_diff.evaluation_band, p)) ==
                std::bit_cast<uint32_t>(prog_diff.eval_full(p)));
    }

    // P1-1: 9e-4 non-orthonormal transform inside End(Union, Smooth, k=64) group
    Edit seed_box = box(Vec3(74.15f, 0.0f, 0.0f), Vec3(0.01f, 0.01f, 0.01f));
    Edit ortho_sphere{};
    ortho_sphere.type = PrimitiveType::Capsule;
    ortho_sphere.op = Operation::Union;
    ortho_sphere.blend = BlendMode::None;
    ortho_sphere.blend_radius_k = 0.0f;
    ortho_sphere.transform = sdf::make_transform(Vec3(0.0f, 0.0f, 0.0f), hlslpp::float4(0, 0, 0, 1), 1.0f);
    ortho_sphere.transform.to_local[0][0] = 1.0f - 9e-4f;
    ortho_sphere.transform.to_local[1][1] = 1.0f - 9e-4f;
    ortho_sphere.transform.to_local[2][2] = 1.0f - 9e-4f;
    ortho_sphere.params[6] = 10.0f;

    const std::vector<Edit> edits_p11{seed_box, ortho_sphere};
    const std::vector<BrickInstruction> inst_p11{
        leaf(0), kBegin, leaf(1), end(Operation::Union, BlendMode::Smooth, 64.0f)
    };
    const BrickProgram prog_p11(edits_p11, inst_p11, 0.05f, sdf::CullingMode::ConservativeAll);
    const auto sel_p11 = prog_p11.select_local(Bounds3{{74.103f, -0.1f, -0.1f}, {74.2f, 0.1f, 0.1f}});
    const Vec3 pt_p11(74.15f, 0.0f, 0.0f);
    REQUIRE(std::bit_cast<uint32_t>(prog_p11.eval_selected_with_band(sel_p11.instructions, sel_p11.evaluation_band, pt_p11)) ==
            std::bit_cast<uint32_t>(prog_p11.eval_full(pt_p11)));
}
