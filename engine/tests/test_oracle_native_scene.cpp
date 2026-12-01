#include "brick_program.h"
#include "sdf_cpu_api.h"
#include "../bench/oracle_native_scene.h"
#include "../bench/oracle_validator.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <vector>

namespace {
using Point = std::array<float, 3>;
using sdf::BrickInstruction;
using sdf::BrickInstructionKind;
using sdf_engine::BlendMode;
using sdf_engine::Edit;
using sdf_engine::Operation;
using sdf_engine::PrimitiveType;

constexpr float band = 1.0f;
constexpr double tolerance = 1e-4;

Point offset(const OracleEdit& edit, const Point& delta) {
    return {edit.center[0] + delta[0], edit.center[1] + delta[1], edit.center[2] + delta[2]};
}

float native_field(const Edit& edit, const Point& point) {
    return sdf::eval_primitive_world(edit.type, sdf::Vec3(point[0], point[1], point[2]),
                                     edit.transform, edit.params);
}

double oracle_field(const OracleEdit& edit, const Point& point) {
    const double x = static_cast<double>(point[0]) - edit.center[0];
    const double y = static_cast<double>(point[1]) - edit.center[1];
    const double z = static_cast<double>(point[2]) - edit.center[2];
    switch (edit.shape) {
    case OracleShape::Box: {
        const double dx = std::abs(x) - edit.size[0], dy = std::abs(y) - edit.size[1];
        const double dz = std::abs(z) - edit.size[2];
        return std::hypot(std::max(dx, 0.0), std::max(dy, 0.0), std::max(dz, 0.0)) +
               std::min(std::max({dx, dy, dz}), 0.0);
    }
    case OracleShape::Sphere:
        return std::hypot(x, y, z) - edit.size[0];
    case OracleShape::CylinderZ: {
        // Радиальная часть лежит в мировой плоскости XY, торцы ограничены по Z.
        const double radial = std::hypot(x, y) - edit.size[0];
        const double ends = std::abs(z) - edit.size[1];
        return std::hypot(std::max(radial, 0.0), std::max(ends, 0.0)) +
               std::min(std::max(radial, ends), 0.0);
    }
    }
    throw std::invalid_argument("Unknown oracle shape in test reference");
}

double oracle_program(std::span<const OracleEdit> edits, const Point& point) {
    // Сначала применяем операции по порядку в полном диапазоне. Узкая полоса
    // ограничивает только итог и не участвует в независимых вычислениях.
    double value = std::numeric_limits<double>::infinity();
    for (const auto& edit : edits) {
        const double operand = oracle_field(edit, point);
        value = edit.op == OracleOp::Union ? std::min(value, operand) : std::max(value, -operand);
    }
    return std::clamp(value, -static_cast<double>(band), static_cast<double>(band));
}

double radical_inverse(unsigned index, unsigned base) {
    double value = 0;
    double place = 1.0 / base;
    while (index != 0) {
        value += (index % base) * place;
        index /= base;
        place /= base;
    }
    return value;
}

const OracleEdit& translated_primitive(std::span<const OracleEdit> edits, OracleShape shape) {
    const auto source = std::find_if(edits.begin(), edits.end(), [shape](const auto& edit) {
        return edit.shape == shape && edit.center[2] != 0;
    });
    REQUIRE(source != edits.end());
    return *source;
}

void check_primitive(const OracleEdit& edit, std::span<const Point> deltas) {
    const auto native = native_oracle_edits(std::span(&edit, 1));
    REQUIRE(native.size() == 1);
    unsigned inside = 0, outside = 0, on_surface = 0;
    for (const auto& delta : deltas) {
        const Point point = offset(edit, delta);
        const double expected = oracle_field(edit, point);
        const double actual = native_field(native.front(), point);
        CAPTURE(point, expected, actual);
        REQUIRE(std::abs(actual - expected) <= tolerance);
        inside += expected < -tolerance;
        outside += expected > tolerance;
        on_surface += std::abs(expected) <= tolerance;
    }
    REQUIRE(inside > 0);
    REQUIRE(outside > 0);
    REQUIRE(on_surface > 0);
}
} // namespace

TEST_CASE("Native oracle primitives agree with independent world fields", "[oracle_native_scene]") {
    const auto oracle = make_oracle_scene(1000);
    SECTION("Translated box faces and exterior corner") {
        const auto& box = translated_primitive(oracle, OracleShape::Box);
        const float hx = box.size[0], hy = box.size[1], hz = box.size[2];
        const std::array deltas{Point{0, 0, 0}, Point{hx, 0, 0}, Point{0, -hy, 0},
                                Point{0, 0, hz}, Point{0, 0, -hz}, Point{0, hy / 2, -hz / 2},
                                Point{hx + 0.25f, 0, 0}, Point{hx + 0.25f, hy + 0.5f, hz + 0.75f}};
        check_primitive(box, deltas);
    }
    SECTION("Translated sphere has the same radius on all axes") {
        const auto& sphere = translated_primitive(oracle, OracleShape::Sphere);
        const float r = sphere.size[0];
        const float diagonal = static_cast<float>((r + 0.25) / std::sqrt(2.0));
        const std::array deltas{Point{0, 0, 0}, Point{r, 0, 0}, Point{0, -r, 0},
                                Point{0, 0, r}, Point{0, 0, -r}, Point{0, r / 3, r / 2},
                                Point{0, 0, -r - 0.25f}, Point{diagonal, 0, diagonal}};
        check_primitive(sphere, deltas);
    }
    SECTION("Translated Z-cylinder wall, caps and exterior rim") {
        const auto& cylinder = translated_primitive(oracle, OracleShape::CylinderZ);
        const float r = cylinder.size[0], half_z = cylinder.size[1];
        const std::array deltas{Point{0, 0, 0}, Point{r, 0, 0}, Point{0, -r, 0},
                                Point{0, 0, half_z}, Point{0, 0, -half_z},
                                Point{0, r / 2, half_z / 2}, Point{0, r / 2, half_z + 0.25f},
                                Point{r + 0.375f, 0, -half_z - 0.5f}};
        check_primitive(cylinder, deltas);
    }
}

TEST_CASE("Native 1000-edit oracle preserves scene order, field and ray roots", "[oracle_native_scene]") {
    constexpr std::array identity{Point{1, 0, 0}, Point{0, 1, 0}, Point{0, 0, 1}};
    constexpr std::array cylinder_basis{Point{1, 0, 0}, Point{0, 0, 1}, Point{0, -1, 0}};
    const auto oracle = make_oracle_scene(1000);
    const auto native = native_oracle_edits(oracle);
    REQUIRE(oracle.size() == 1000);
    REQUIRE(native.size() == oracle.size());
    std::vector<BrickInstruction> source;
    source.reserve(native.size());
    for (std::uint32_t i = 0; i < native.size(); ++i) {
        CAPTURE(i);
        const auto& input = oracle[i];
        const auto& edit = native[i];
        const auto expected_op = input.op == OracleOp::Union ? Operation::Union : Operation::Difference;
        REQUIRE(edit.op == expected_op);
        REQUIRE(edit.blend == BlendMode::None);
        REQUIRE(edit.blend_radius_k == 0);
        // Контракт нативных данных нужен отдельно от сравнения поля: геометрия
        // круглого цилиндра сама по себе не различает знаки радиальных осей.
        REQUIRE(edit.transform.uniform_scale == 1.0f);
        REQUIRE(edit.transform.to_local[0][3] == 1.0f);
        const auto& basis = input.shape == OracleShape::CylinderZ ? cylinder_basis : identity;
        for (std::size_t axis = 0; axis < 3; ++axis) {
            REQUIRE(edit.transform.position[axis] == input.center[axis]);
            for (std::size_t column = 0; column < 3; ++column) {
                REQUIRE(edit.transform.to_local[axis][column] == basis[axis][column]);
            }
        }
        switch (input.shape) {
        case OracleShape::Box:
            REQUIRE(edit.type == PrimitiveType::Box);
            for (std::size_t axis = 0; axis < 3; ++axis) {
                REQUIRE(edit.params[axis] == 2.0f * input.size[axis]);
            }
            break;
        case OracleShape::Sphere:
            REQUIRE(edit.type == PrimitiveType::Bicapsule);
            REQUIRE(edit.params[0] == input.size[0]);
            REQUIRE(edit.params[1] == input.size[0]);
            REQUIRE(edit.params[2] == 0.0f);
            break;
        case OracleShape::CylinderZ:
            REQUIRE(edit.type == PrimitiveType::Cylinder);
            REQUIRE(edit.params[0] == input.size[0]);
            REQUIRE(edit.params[1] == 2.0f * input.size[1]);
            break;
        }
        const Point center = offset(input, {});
        REQUIRE(std::abs(native_field(edit, center) - oracle_field(input, center)) <= tolerance);
        source.push_back({BrickInstructionKind::Edit, i});
    }
    const sdf::BrickProgram program(native, source, band);
    const auto compare = [&](const Point& point) {
        const double expected = oracle_program(oracle, point);
        const double actual = program.eval_full(sdf::Vec3(point[0], point[1], point[2]));
        CAPTURE(point, expected, actual);
        REQUIRE(std::abs(actual - expected) <= tolerance);
    };
    // Общая сетка покрывает объём, а локальные точки усиливают проверку
    // мелкой насечки и отверстий, которые редко попадают в общую выборку.
    for (unsigned i = 1; i <= 384; ++i) {
        compare({static_cast<float>(-94 + 188 * radical_inverse(i, 2)),
                 static_cast<float>(-54 + 108 * radical_inverse(i, 3)),
                 static_cast<float>(-8 + 16 * radical_inverse(i, 5))});
    }
    for (std::size_t i = 0; i < oracle.size(); i += 13) {
        const auto& edit = oracle[i];
        compare(offset(edit, {}));
        compare(offset(edit, {edit.size[0] * 0.8f, 0, -0.125f}));
        compare(offset(edit, {edit.size[0] * 1.2f, 0, -0.125f}));
    }

    unsigned roots = 0;
    const auto check_ray = [&](float x, float y) {
        const double depth = oracle_reference_depth(oracle, x, y);
        if (std::isinf(depth) && depth > 0) return;
        CAPTURE(x, y, depth);
        REQUIRE(std::isfinite(depth));
        const double actual = program.eval_full(sdf::Vec3(x, y, static_cast<float>(depth)));
        CAPTURE(actual);
        REQUIRE(std::abs(actual) <= tolerance);
        ++roots;
    };
    // Лучи около мелких деталей дополняют выборку по всей панели. Промахи
    // эталона не попадают в требуемые 256 сравнений поверхности.
    for (std::size_t i = 1; i < oracle.size(); i += 17) {
        const auto& edit = oracle[i];
        check_ray(edit.center[0] + 0.5f * edit.size[0], edit.center[1]);
    }
    for (unsigned i = 1; i <= 512 && roots < 256; ++i) {
        check_ray(static_cast<float>(-84 + 168 * radical_inverse(i, 2)),
                  static_cast<float>(-46 + 92 * radical_inverse(i, 3)));
    }
    REQUIRE(roots == 256);
}

TEST_CASE("Native oracle rejects unknown source shape and operation", "[oracle_native_scene]") {
    const auto oracle = make_oracle_scene(1000);
    REQUIRE(native_oracle_edits(std::span<const OracleEdit>{}).empty());
    std::array invalid{oracle.front()};
    SECTION("Unknown shape") {
        invalid.front().shape = static_cast<OracleShape>(999);
        REQUIRE_THROWS_AS(native_oracle_edits(invalid), std::invalid_argument);
    }
    SECTION("Unknown operation") {
        invalid.front().op = static_cast<OracleOp>(999);
        REQUIRE_THROWS_AS(native_oracle_edits(invalid), std::invalid_argument);
    }
}
