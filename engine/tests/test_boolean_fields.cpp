#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <limits>

#include "sdf_core_cpu.h"
#include "sdf_cpu_api.h"
#include "sdf_types.h"
#include "sdf_test_helpers.h"

using Catch::Matchers::WithinAbs;

namespace {

constexpr float kBlendWidth = 0.25f;
constexpr float kValueTolerance = 1.0e-6f;

struct BooleanOperation {
    const char* name;
    float (*hard)(float, float);
    float (*smooth)(float, float, float);
};

constexpr std::array<BooleanOperation, 3> kOperations = {{
    {"union", sdf_union, sdf_smooth_union},
    {"subtract", sdf_subtract, sdf_smooth_subtract},
    {"intersect", sdf_intersect, sdf_smooth_intersect},
}};

using sdf_engine::BlendMode;
using sdf_engine::Operation;

constexpr Operation kApiOperations[] = {
    Operation::Union, Operation::Difference, Operation::Intersect, Operation::Inset,
};
constexpr BlendMode kBlendModes[] = {
    BlendMode::None, BlendMode::Smooth, BlendMode::Chamfer, BlendMode::InvertedRound,
};

float hard_api_result(Operation operation, float a, float b, float k) {
    switch (operation) {
        case Operation::Union: return std::min(a, b);
        case Operation::Difference: return std::max(a, -b);
        case Operation::Intersect: return std::max(a, b);
        case Operation::Inset: return std::min(std::max(a, -b), a + k);
        default: return a;
    }
}

float sphere_field(sdf::Vec3 p) {
    return sdf::sphere(p - sdf::Vec3(-0.4f, 0.0f, 0.0f), 1.0f);
}

float box_field(sdf::Vec3 p) {
    return sdf::box(p - sdf::Vec3(0.4f, 0.0f, 0.0f),
                    sdf::Vec3(0.7f, 0.65f, 0.55f));
}

} // Поля для числовых проверок CSG

TEST_CASE("Boolean fields are 1-Lipschitz on overlapping sphere and box", "[sdf][boolean]") {
    const sdf::Vec3 minimum(-1.6f, -1.0f, -0.9f);
    const sdf::Vec3 maximum(1.4f, 1.0f, 0.9f);
    for (const auto& operation : kOperations) {
        DYNAMIC_SECTION(operation.name << " hard") {
            sdf_test::require_grid_lipschitz([&](sdf::Vec3 p) {
                return operation.hard(sphere_field(p), box_field(p));
            }, minimum, maximum);
        }
        DYNAMIC_SECTION(operation.name << " smooth") {
            sdf_test::require_grid_lipschitz([&](sdf::Vec3 p) {
                return operation.smooth(sphere_field(p), box_field(p), kBlendWidth);
            }, minimum, maximum);
        }
    }
}

TEST_CASE("Boolean fields have the expected sign in each region", "[sdf][boolean]") {
    struct Sample {
        float x;
        std::array<bool, 3> inside;
    };
    // Ожидаемые знаки в порядке union, subtract, intersect.
    constexpr Sample samples[] = {
        {-1.0f, {true, true, false}},   // Только сфера.
        { 0.0f, {true, false, true}},   // Обе формы.
        { 0.95f, {true, false, false}}, // Только бокс.
        { 2.0f, {false, false, false}}, // Снаружи обеих форм.
    };
    for (const Sample& sample : samples) {
        const sdf::Vec3 p(sample.x, 0.0f, 0.0f);
        const float a = sphere_field(p);
        const float b = box_field(p);
        for (std::size_t i = 0; i < kOperations.size(); ++i) {
            const auto& operation = kOperations[i];
            const float expected_sign = sample.inside[i] ? -1.0f : 1.0f;
            CAPTURE(operation.name, sample.x, a, b);
            REQUIRE(expected_sign * operation.hard(a, b) > 0.0f);
            REQUIRE(expected_sign * operation.smooth(a, b, kBlendWidth) > 0.0f);
        }
    }
}

TEST_CASE("Smooth Boolean fields have the quadratic seam values", "[sdf][boolean]") {
    constexpr float a = 0.125f;
    // В центре шва поправка равна k/4, на половине ширины равна k/16.
    REQUIRE_THAT(sdf_smooth_union(a, a, kBlendWidth), WithinAbs(0.0625f, kValueTolerance));
    REQUIRE_THAT(sdf_smooth_intersect(a, a, kBlendWidth), WithinAbs(0.1875f, kValueTolerance));
    REQUIRE_THAT(sdf_smooth_subtract(a, -a, kBlendWidth), WithinAbs(0.1875f, kValueTolerance));
    REQUIRE_THAT(sdf_smooth_union(a, 0.25f, kBlendWidth), WithinAbs(0.109375f, kValueTolerance));
    REQUIRE_THAT(sdf_smooth_intersect(a, 0.25f, kBlendWidth), WithinAbs(0.265625f, kValueTolerance));
    REQUIRE_THAT(sdf_smooth_subtract(a, -0.25f, kBlendWidth), WithinAbs(0.265625f, kValueTolerance));
}

TEST_CASE("Smooth Boolean fields match hard fields bitwise at and beyond the seam edge", "[sdf][boolean]") {
    // Для вычитания второй операнд инвертируется, поэтому ширина шва
    // измеряется по |a+b| исходных операндов. Знак нуля тоже должен сохраняться.
    constexpr float pairs[][2] = {
        {0.125f, 0.375f}, {0.375f, 0.125f},
        {-0.125f, -0.375f}, {-0.375f, -0.125f},
        {1.0f, -2.0f}, {-2.0f, 1.0f},
        {0.0f, 2.0f}, {-0.0f, -2.0f},
    };
    for (const auto& [a, b] : pairs) {
        CAPTURE(a, b);
        REQUIRE(std::bit_cast<std::uint32_t>(sdf_smooth_union(a, b, kBlendWidth)) ==
                std::bit_cast<std::uint32_t>(sdf_union(a, b)));
        REQUIRE(std::bit_cast<std::uint32_t>(sdf_smooth_intersect(a, b, kBlendWidth)) ==
                std::bit_cast<std::uint32_t>(sdf_intersect(a, b)));
        REQUIRE(std::bit_cast<std::uint32_t>(sdf_smooth_subtract(a, -b, kBlendWidth)) ==
                std::bit_cast<std::uint32_t>(sdf_subtract(a, -b)));
    }
}

TEST_CASE("Zero smoothing width preserves hard Boolean fields", "[sdf][boolean]") {
    constexpr float pairs[][2] = {
        {-3.0f, 9.0f}, {9.0f, -3.0f}, {0.125f, 0.25f},
        {2.0f, 2.0f}, {-2.0f, -2.0f}, {-2.0f, 2.0f}, {0.0f, -0.0f},
    };
    for (const auto& [a, b] : pairs) {
        for (const auto& operation : kOperations) {
            CAPTURE(operation.name, a, b);
            REQUIRE(std::bit_cast<std::uint32_t>(operation.smooth(a, b, 0.0f)) ==
                    std::bit_cast<std::uint32_t>(operation.hard(a, b)));
        }
    }
}

TEST_CASE("CPU CSG has the specified blend profiles", "[sdf][boolean][csg_api]") {
    constexpr float k = 2.0f;
    const float union_at_origin[] = {0.0f, -0.5f, -1.0f, -std::sqrt(2.0f)};
    for (std::size_t i = 0; i < std::size(kBlendModes); ++i) {
        CAPTURE(static_cast<unsigned>(kBlendModes[i]));
        REQUIRE_THAT(sdf::apply_operation(Operation::Union, kBlendModes[i], 0.0f, 0.0f, k),
                     WithinAbs(union_at_origin[i], kValueTolerance));
    }
    REQUIRE_THAT(sdf::apply_operation(Operation::Inset, BlendMode::Smooth, 0.0f, 0.0f, k),
                 WithinAbs(k * (1.0f - 1.0f / std::sqrt(2.0f)), kValueTolerance));

    // Точки на окружности радиуса 5 и на диагональной фаске ширины 5.
    REQUIRE_THAT(sdf::apply_operation(Operation::Union, BlendMode::InvertedRound, 3.0f, 4.0f, 5.0f),
                 WithinAbs(0.0f, kValueTolerance));
    REQUIRE_THAT(sdf::apply_operation(Operation::Union, BlendMode::Chamfer, 2.0f, 3.0f, 5.0f),
                 WithinAbs(0.0f, kValueTolerance));
    // После инверсии B и сдвига на k точка круглой врезки имеет координаты (3, 4).
    REQUIRE_THAT(sdf::apply_operation(Operation::Inset, BlendMode::Smooth, -2.0f, 1.0f, 5.0f),
                 WithinAbs(0.0f, kValueTolerance));
}

TEST_CASE("CPU CSG recovers the hard operation on the seam edge and beyond", "[sdf][boolean][csg_api]") {
    constexpr float k = 2.0f;
    constexpr float pairs[][2] = {
        {0.5f, 2.5f}, {2.5f, 0.5f}, {-0.5f, -2.5f}, {-2.5f, -0.5f},
        {-3.0f, 2.0f}, {2.0f, -3.0f},
    };
    for (const auto operation : kApiOperations) {
        for (const auto mode : kBlendModes) {
            for (const auto& [a, effective_b] : pairs) {
                const float b = (operation == Operation::Difference || operation == Operation::Inset)
                    ? -effective_b : effective_b;
                CAPTURE(static_cast<unsigned>(operation), static_cast<unsigned>(mode), a, b);
                REQUIRE(sdf::apply_operation(operation, mode, a, b, k) ==
                        hard_api_result(operation, a, b, k));
            }

            // Нулевая ширина должна давать жёсткую операцию и в центре бывшего шва.
            for (const auto& [a, b] : {std::array{0.0f, 0.0f}, std::array{-1.0f, 1.0f},
                                       std::array{1.0f, -1.0f}, std::array{-1.0f, -1.0f}}) {
                CAPTURE(static_cast<unsigned>(operation), static_cast<unsigned>(mode), a, b);
                REQUIRE(sdf::apply_operation(operation, mode, a, b, 0.0f) ==
                        hard_api_result(operation, a, b, 0.0f));
                if (mode == BlendMode::None) {
                    REQUIRE(sdf::apply_operation(operation, mode, a, b, k) ==
                            hard_api_result(operation, a, b, k));
                }
            }
        }
    }
}

TEST_CASE("CPU CSG preserves the Lipschitz bound for all profiles", "[sdf][boolean][csg_api]") {
    const sdf::Vec3 minimum(-1.6f, -1.0f, -0.9f);
    const sdf::Vec3 maximum(1.4f, 1.0f, 0.9f);
    for (const auto operation : kApiOperations) {
        for (const auto mode : kBlendModes) {
            DYNAMIC_SECTION("op=" << static_cast<unsigned>(operation)
                            << " blend=" << static_cast<unsigned>(mode)) {
                sdf_test::require_grid_lipschitz([&](sdf::Vec3 p) {
                    return sdf::apply_operation(operation, mode, sphere_field(p), box_field(p), kBlendWidth);
                }, minimum, maximum);
                for (const float direction : {1.0f, -1.0f}) {
                    CAPTURE(direction);
                    // Нормали параллельны или противоположны, у обоих полей единичный градиент.
                    sdf_test::require_grid_lipschitz([&](sdf::Vec3 p) {
                        const float x = p.x;
                        return sdf::apply_operation(operation, mode, x, direction * x + 0.125f, kBlendWidth);
                    }, minimum, maximum);
                }
            }
        }
    }
}

TEST_CASE("CPU CSG respects the band limit and inset depth", "[sdf][boolean][csg_api]") {
    constexpr float band = 8.0f;
    constexpr float k = 2.0f;
    for (const auto mode : kBlendModes) {
        CAPTURE(static_cast<unsigned>(mode));
        for (int i = -32; i <= 32; ++i) {
            const float a = i * 0.25f;
            for (const float b : {band + k, band + k + 1.0f}) {
                CAPTURE(a, b);
                REQUIRE(sdf::apply_operation(Operation::Union, mode, a, b, k) == a);
                REQUIRE(sdf::apply_operation(Operation::Difference, mode, a, b, k) == a);
                REQUIRE(sdf::apply_operation(Operation::Inset, mode, a, b, k) == a);
                const float intersection = sdf::apply_operation(Operation::Intersect, mode, a, b, k);
                REQUIRE(std::clamp(intersection, -band, band) == band);
            }

            for (int j = -32; j <= 32; ++j) {
                const float b = j * 0.25f;
                const float inset = sdf::apply_operation(Operation::Inset, mode, a, b, k);
                CAPTURE(a, b, inset);
                REQUIRE(inset >= a);
                REQUIRE(inset <= a + k);
            }
        }
    }
}

TEST_CASE("CPU CSG leaves the input field intact for invalid operation or blend", "[sdf][boolean][csg_api]") {
    constexpr auto invalid = std::numeric_limits<std::uint32_t>::max();
    constexpr float a = -0.125f;
    constexpr float b = -0.25f;
    for (const auto mode : kBlendModes) {
        CAPTURE(static_cast<unsigned>(mode));
        REQUIRE(sdf::apply_operation(Operation::COUNT, mode, a, b, 2.0f) == a);
        REQUIRE(sdf::apply_operation(static_cast<Operation>(invalid), mode, a, b, 2.0f) == a);
    }
    for (const auto operation : kApiOperations) {
        CAPTURE(static_cast<unsigned>(operation));
        REQUIRE(sdf::apply_operation(operation, BlendMode::COUNT, a, b, 2.0f) == a);
        REQUIRE(sdf::apply_operation(operation, static_cast<BlendMode>(invalid), a, b, 2.0f) == a);
    }
}

TEST_CASE("P-033.1 Shell packing preserves material bits and 1-Lipschitz shell field", "[sdf][shell][p033]") {
    using sdf_engine::Edit;
    using sdf_engine::EditMaterial;
    using sdf_engine::PrimitiveType;
    using sdf_engine::pack_shell_half_u12;
    using sdf_engine::unpack_shell_half_u12;
    using sdf_engine::set_edit_shell_half;
    using sdf_engine::pack_edit_material;
    using sdf_engine::unpack_edit_material;
    using sdf_engine::edits_geometry_equal;

    REQUIRE(pack_shell_half_u12(0.0f) == 0u);
    REQUIRE(unpack_shell_half_u12(0u) == 0.0f);
    for (const float h : {0.01f, 0.05f, 0.25f, 1.0f, 3.75f, 12.5f, 64.0f, 320.0f}) {
        Edit e{};
        set_edit_shell_half(e, h);
        const float u = unpack_shell_half_u12(e._pad[2]);
        CAPTURE(h, u);
        REQUIRE(std::abs(u - h) <= std::max(1e-4f, h * 0.005f));
    }

    // Material pack and empty material clear must preserve bits 20..31 (shell half thickness).
    Edit e1{};
    set_edit_shell_half(e1, 1.5f);
    const float h_before = unpack_shell_half_u12(e1._pad[2]);
    EditMaterial mat{};
    mat.has_color = true;
    mat.rgb = {120, 45, 210};
    mat.has_pbr = true;
    mat.rough = 0.25f;
    mat.metal = 0.85f;
    mat.material_id = 3u;
    mat.affect_color = true;
    pack_edit_material(e1, mat);
    REQUIRE(unpack_shell_half_u12(e1._pad[2]) == h_before);
    REQUIRE(unpack_edit_material(e1).rgb == mat.rgb);

    Edit e2 = e1;
    mat.rgb = {10, 20, 30};
    pack_edit_material(e2, mat);
    REQUIRE(edits_geometry_equal(e1, e2));

    EditMaterial empty{};
    pack_edit_material(e2, empty);
    REQUIRE(unpack_shell_half_u12(e2._pad[2]) == h_before);
    REQUIRE(edits_geometry_equal(e1, e2));

    set_edit_shell_half(e2, 2.5f);
    REQUIRE_FALSE(edits_geometry_equal(e1, e2));

    // Hollow shell Box: outer half-extent 10mm, h=1.0mm (wall=2.0mm) -> outer face 10mm, inner cavity face 8mm.
    Edit box{};
    box.type = PrimitiveType::Box;
    box.transform = sdf::make_transform({0.0f, 0.0f, 0.0f}, {0, 0, 0, 1}, 1.0f);
    box.params[0] = 20.0f;
    box.params[1] = 20.0f;
    box.params[2] = 20.0f;
    set_edit_shell_half(box, 1.0f);

    REQUIRE_THAT(sdf::eval_primitive_world_edit(box.type, sdf::Vec3(10.0f, 0.0f, 0.0f), box.transform, box.params, box._pad[2]),
                 WithinAbs(0.0f, 1e-5f));
    REQUIRE_THAT(sdf::eval_primitive_world_edit(box.type, sdf::Vec3(8.0f, 0.0f, 0.0f), box.transform, box.params, box._pad[2]),
                 WithinAbs(0.0f, 1e-5f));
    REQUIRE_THAT(sdf::eval_primitive_world_edit(box.type, sdf::Vec3(9.0f, 0.0f, 0.0f), box.transform, box.params, box._pad[2]),
                 WithinAbs(-1.0f, 1e-5f));
    REQUIRE(sdf::eval_primitive_world_edit(box.type, sdf::Vec3(0.0f, 0.0f, 0.0f), box.transform, box.params, box._pad[2]) > 7.99f);

    sdf_test::require_grid_lipschitz([&](sdf::Vec3 p) {
        return sdf::eval_primitive_world_edit(box.type, p, box.transform, box.params, box._pad[2]);
    }, sdf::Vec3(-12.0f, -12.0f, -12.0f), sdf::Vec3(12.0f, 12.0f, 12.0f));
}
