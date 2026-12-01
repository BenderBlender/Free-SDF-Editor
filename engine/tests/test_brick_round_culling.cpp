#include "brick_program.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>

namespace {
using namespace sdf_engine;
using Kind = sdf::BrickInstructionKind;
constexpr sdf::BrickInstruction begin{Kind::Begin};
constexpr sdf::BrickInstruction end{Kind::End};
constexpr sdf::Bounds3 region{{-1, -1, -1}, {1, 1, 1}};

Edit primitive(PrimitiveType type) {
    Edit result{};
    result.type = type;
    if (type == PrimitiveType::Box) {
        result.params[0] = 2;
        result.params[1] = 3;
        result.params[2] = 4;
    } else if (type == PrimitiveType::Cylinder) {
        result.params[0] = 1;
        result.params[1] = 3;
    } else {
        result.params[0] = result.params[1] = 1;
    }
    return result;
}

std::size_t count(std::span<const sdf::BrickInstruction> code, Kind kind) {
    return std::count_if(code.begin(), code.end(), [kind](const auto& command) { return command.kind == kind; });
}
}

TEST_CASE("Exact axis permutations cull spheres and cylinders for every operation and profile",
          "[sdf][brick_program][round_culling]") {
    constexpr std::array shapes{PrimitiveType::Box, PrimitiveType::Cylinder, PrimitiveType::Bicapsule};
    unsigned programs = 0;
    for (const auto shape : shapes) {
        std::array permutation{0, 1, 2};
        do {
            for (unsigned signs = 0; signs < 8; ++signs) {
                for (unsigned op = 0; op < static_cast<unsigned>(Operation::COUNT); ++op) {
                    for (unsigned blend = 0; blend < static_cast<unsigned>(BlendMode::COUNT); ++blend) {
                        for (bool distant : {false, true}) {
                            CAPTURE(static_cast<unsigned>(shape), permutation, signs, op, blend, distant);
                            Edit operand = primitive(shape);
                            operand.op = static_cast<Operation>(op);
                            operand.blend = static_cast<BlendMode>(blend);
                            operand.blend_radius_k = 0.75f;
                            const std::array center = distant ? std::array{100.f, -80.f, 60.f}
                                                             : std::array{0.75f, 0.25f, -0.5f};
                            std::copy(center.begin(), center.end(), operand.transform.position);
                            for (int axis = 0; axis < 3; ++axis) {
                                for (int column = 0; column < 3; ++column)
                                    operand.transform.to_local[axis][column] = 0;
                                operand.transform.to_local[axis][permutation[axis]] = signs & (1u << axis) ? -1.f : 1.f;
                            }
                            const std::array edits{primitive(PrimitiveType::Box), operand};
                            const std::array source{begin, sdf::BrickInstruction{Kind::Edit, 0},
                                                    sdf::BrickInstruction{Kind::Edit, 1}, end};
                            const sdf::BrickProgram program(edits, source, 1, sdf::CullingMode::StrictExact);
                            const auto selected = program.select(region);
                            REQUIRE(count(selected, Kind::Edit) == (distant ? 1 : 2));
                            REQUIRE(count(selected, Kind::ResetToPositiveBand) ==
                                    (distant && operand.op == Operation::Intersect ? 1 : 0));
                            // Перестановки и отражения проверяем на углах области:
                            // не только в центре, где форма могла бы скрыть ошибку осей.
                            for (float z : {-0.875f, 0.875f})
                                for (float y : {-0.875f, 0.875f})
                                    for (float x : {-0.875f, 0.875f}) {
                                        const sdf::Vec3 p(x, y, z);
                                        REQUIRE(std::bit_cast<uint32_t>(program.eval_selected(selected, p)) ==
                                                std::bit_cast<uint32_t>(program.eval_full(p)));
                                    }
                            ++programs;
                        }
                    }
                }
            }
        } while (std::next_permutation(permutation.begin(), permutation.end()));
    }
    constexpr unsigned expected_programs =
        static_cast<unsigned>(shapes.size()) * 6u * 8u *
        static_cast<unsigned>(Operation::COUNT) *
        static_cast<unsigned>(BlendMode::COUNT) * 2u;
    REQUIRE(programs == expected_programs);
}

TEST_CASE("Round primitive influence boundary stays conservative across coordinate scales",
          "[sdf][brick_program][round_culling]") {
    for (const auto shape : {PrimitiveType::Cylinder, PrimitiveType::Bicapsule}) {
        for (float scale : {0x1p-36f, 1.f, 0x1p40f}) {
            CAPTURE(static_cast<unsigned>(shape), scale);
            Edit edit = primitive(shape);
            edit.params[0] *= scale;
            edit.params[1] *= scale;
            edit.blend = BlendMode::Smooth;
            edit.blend_radius_k = 0.75f * scale;
            const std::array edits{edit};
            const std::array source{sdf::BrickInstruction{Kind::Edit, 0}};
            const sdf::BrickProgram program(edits, source, scale, sdf::CullingMode::StrictExact);
            const float boundary = scale + program.evaluation_band() + edit.blend_radius_k;
            for (bool outside : {false, true}) {
                // Запас 1/512 значительно больше ошибки length и округления рамки.
                const float x = boundary + (outside ? scale / 512 : 0);
                const sdf::Bounds3 point_region{{x, 0, 0}, {x, 0, 0}};
                const auto selected = program.select(point_region);
                REQUIRE(count(selected, Kind::Edit) == (outside ? 0 : 1));
                const sdf::Vec3 p(x, 0, 0);
                REQUIRE(std::bit_cast<uint32_t>(program.eval_selected(selected, p)) ==
                        std::bit_cast<uint32_t>(program.eval_full(p)));
            }
        }
    }
}

TEST_CASE("Unproved round primitives and transforms keep the conservative fallback",
          "[sdf][brick_program][round_culling]") {
    std::array edits{primitive(PrimitiveType::Bicapsule), primitive(PrimitiveType::Bicapsule),
                     primitive(PrimitiveType::Cylinder), primitive(PrimitiveType::Cylinder)};
    edits[0].params[2] = 1;
    edits[1].params[1] = 0.5f;
    edits[2].transform = sdf::make_transform(sdf::Vec3(100, 0, 0), hlslpp::float4(0, 0, 0, 1), 2);
    edits[3].transform = sdf::make_transform(sdf::Vec3(100, 0, 0),
                                            hlslpp::float4(0, 0, 0.38268343236f, 0.92387953251f), 1);
    for (auto& edit : edits) edit.transform.position[0] = 100;
    const std::array source{sdf::BrickInstruction{Kind::Edit, 0}, sdf::BrickInstruction{Kind::Edit, 1},
                            sdf::BrickInstruction{Kind::Edit, 2}, sdf::BrickInstruction{Kind::Edit, 3}};
    const sdf::BrickProgram program(edits, source, 1, sdf::CullingMode::StrictExact);
    REQUIRE(count(program.select(region), Kind::Edit) == edits.size());
}

TEST_CASE("Adjacent floats at the actual round influence boundary satisfy the raw lower bound",
          "[sdf][brick_program][round_culling]") {
    constexpr float cap = 0x1p50f;
    struct Scenario { float dimension, band, k; };
    constexpr std::array scenarios{
        Scenario{0x1p-40f, 0x1p-40f, 0x1p-40f}, Scenario{1, 0.125f, 0.125f},
        Scenario{cap, cap / 8, cap / 8}, Scenario{0x1p-40f, 0x1p40f, 0x1p-40f},
        Scenario{cap, 0x1p-40f, 0x1p-40f}, Scenario{1, 0x1p40f, 0x1p-40f},
    };
    const std::array source{sdf::BrickInstruction{Kind::Edit, 0}};
    unsigned boundaries = 0;
    for (const auto shape : {PrimitiveType::Cylinder, PrimitiveType::Bicapsule}) {
        for (const auto& scenario : scenarios) {
            const float dimension = scenario.dimension;
            for (float center : {0.f, 0x1p30f}) {
                Edit edit = primitive(shape);
                edit.params[0] = dimension / 2;
                edit.params[1] = shape == PrimitiveType::Cylinder ? dimension : dimension / 2;
                std::fill_n(edit.transform.position, 3, center);
                edit.blend = BlendMode::Smooth;
                edit.blend_radius_k = scenario.k;
                const auto edits_sc = std::array{edit};
                const sdf::BrickProgram program(edits_sc, source, scenario.band, sdf::CullingMode::StrictExact);
                for (int axis = 0; axis < 3; ++axis) {
                    for (float sign : {-1.f, 1.f}) {
                        CAPTURE(static_cast<unsigned>(shape), dimension, scenario.band, scenario.k, center, axis, sign);
                        const auto query = [&](float coordinate) {
                            sdf::Bounds3 bounds{{center, center, center}, {center, center, center}};
                            bounds.lower[axis] = bounds.upper[axis] = coordinate;
                            return program.select(bounds);
                        };
                        float inner = center, outer = sign * cap;
                        REQUIRE(count(query(inner), Kind::Edit) == 1);
                        REQUIRE(count(query(outer), Kind::Edit) == 0);
                        // Находим фактическую сохранённую границу через публичный
                        // select, не повторяя формулу padding из реализации.
                        for (unsigned iteration = 0; iteration < 400; ++iteration) {
                            const float middle = static_cast<float>((static_cast<double>(inner) + outer) / 2);
                            if (middle == inner || middle == outer) break;
                            if (count(query(middle), Kind::Edit)) inner = middle;
                            else outer = middle;
                        }
                        REQUIRE(std::nextafter(inner, sign * std::numeric_limits<float>::infinity()) == outer);
                        REQUIRE(count(query(std::nextafter(inner, center)), Kind::Edit) == 1);
                        const auto selected = query(outer);
                        REQUIRE(selected.empty());
                        sdf::Vec3 point(center, center, center);
                        point[axis] = outer;
                        const float operand = sdf::eval_primitive_world(edit.type, point, edit.transform, edit.params);
                        REQUIRE(std::isfinite(operand));
                        REQUIRE(static_cast<double>(operand) >=
                                static_cast<double>(program.evaluation_band()) + edit.blend_radius_k);
                        // При k, теряющемся даже в double-сумме, следующий float
                        // после W всё равно строго больше точного W+k.
                        REQUIRE(operand > program.evaluation_band());
                        REQUIRE(std::bit_cast<uint32_t>(program.eval_selected(selected, point)) ==
                                std::bit_cast<uint32_t>(program.eval_full(point)));
                        // Область, касающаяся найденной границы, обязана сохранить лист.
                        sdf::Bounds3 touching{{center, center, center}, {center, center, center}};
                        touching.lower[axis] = std::min(inner, outer);
                        touching.upper[axis] = std::max(inner, outer);
                        REQUIRE(count(program.select(touching), Kind::Edit) == 1);
                        ++boundaries;
                    }
                }
            }
        }
    }
    REQUIRE(boundaries == 144);
}

TEST_CASE("One ULP violations and unproved ranges retain the complete primitive",
          "[sdf][brick_program][round_culling]") {
    constexpr float cap = 0x1p50f, lower = 0x1p-40f;
    constexpr float inf = std::numeric_limits<float>::infinity();
    const std::array source{sdf::BrickInstruction{Kind::Edit, 0}};
    const auto retained = [&](const Edit& edit, float output_band = 1.f, float point = 0x1p50f) {
        const std::array edits{edit};
        const sdf::BrickProgram program(edits, source, output_band, sdf::CullingMode::StrictExact);
        const sdf::Bounds3 query{{point, 0, 0}, {point, 0, 0}};
        REQUIRE(count(program.select(query), Kind::Edit) == 1);
    };
    const Edit good = primitive(PrimitiveType::Bicapsule);
    auto altered = good;
    altered.transform.to_local[0][0] = std::nextafter(1.f, inf);
    retained(altered);
    altered = good;
    altered.transform.to_local[0][1] = std::numeric_limits<float>::denorm_min();
    retained(altered);
    altered = good;
    altered.transform.to_local[1][0] = 1;
    altered.transform.to_local[1][1] = 0;
    retained(altered);
    altered = good;
    altered.transform.to_local[0][3] = std::nextafter(1.f, inf);
    retained(altered);
    altered = good;
    altered.params[0] = altered.params[1] = std::nextafter(lower / 2, 0.f);
    retained(altered);
    altered = good;
    altered.params[0] = altered.params[1] = std::nextafter(cap / 2, inf);
    retained(altered);
    altered = good;
    altered.transform.position[0] = std::nextafter(cap, inf);
    retained(altered, 1, -cap);
    retained(good, std::nextafter(lower, 0.f));
    retained(good, std::nextafter(cap, inf));
    retained(good, 1, std::nextafter(cap, inf));
}

TEST_CASE("Both exact limits of the culling threshold remain eligible",
          "[sdf][brick_program][round_culling]") {
    const std::array source{sdf::BrickInstruction{Kind::Edit, 0}};
    for (const auto shape : {PrimitiveType::Cylinder, PrimitiveType::Bicapsule}) {
        for (float threshold : {0x1p-40f, 0x1p50f}) {
            CAPTURE(static_cast<unsigned>(shape), threshold);
            Edit edit = primitive(shape);
            edit.transform.position[0] = threshold == 0x1p50f ? threshold / 2 : 100.f;
            const std::array edits{edit};
            const sdf::BrickProgram program(edits, source, threshold, sdf::CullingMode::StrictExact);
            const float x = threshold == 0x1p50f ? -threshold : 0.f;
            const sdf::Bounds3 bounds{{x, 0, 0}, {x, 0, 0}};
            const auto selected = program.select(bounds);
            REQUIRE(selected.empty());
            const sdf::Vec3 point(x, 0, 0);
            const float operand = sdf::eval_primitive_world(edit.type, point, edit.transform, edit.params);
            REQUIRE(std::isfinite(operand));
            REQUIRE(operand >= threshold);
            REQUIRE(std::bit_cast<uint32_t>(program.eval_selected(selected, point)) ==
                    std::bit_cast<uint32_t>(program.eval_full(point)));
        }
    }
}
