#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <limits>
#include <stdexcept>

#include "sdf_cpu_api.h"
#include "sdf_test_helpers.h"
#include "sdf_types.h"

using Catch::Matchers::WithinAbs;
using hlslpp::float4;
using sdf::Vec3;
using sdf_engine::PrimitiveType;

namespace {

// Параметры бокса задают полные размеры, локальные полуразмеры равны (1, 2, 3).
constexpr float kBoxParams[8] = {2.0f, 4.0f, 6.0f};
constexpr float kTolerance = 2.0e-5f;

void require_point(Vec3 actual, Vec3 expected) {
    REQUIRE_THAT(float(actual.x), WithinAbs(float(expected.x), kTolerance));
    REQUIRE_THAT(float(actual.y), WithinAbs(float(expected.y), kTolerance));
    REQUIRE_THAT(float(actual.z), WithinAbs(float(expected.z), kTolerance));
}

} // Общие проверки преобразования координат.

TEST_CASE("Identity transform preserves point and primitive distance", "[sdf][transform]") {
    const auto transform = sdf::make_transform(Vec3(0.0f), float4(0.0f, 0.0f, 0.0f, 1.0f), 1.0f);
    const Vec3 point(0.25f, 2.5f, -0.75f);
    require_point(sdf::apply_transform(point, transform), point);
    REQUIRE(sdf::eval_primitive_world(PrimitiveType::Box, point, transform, kBoxParams) ==
            sdf::eval_primitive(PrimitiveType::Box, point, kBoxParams));
}

TEST_CASE("World box combines translation, quarter turn and uniform scale", "[sdf][transform]") {
    const Vec3 origin(10.0f, -7.0f, 4.0f);
    const auto transform = sdf::make_transform(origin, float4(0.0f, 0.0f, 1.0f, 1.0f), 2.0f);
    struct Sample {
        Vec3 world;
        Vec3 local;
        float distance;
    };
    // При повороте на +90° локальный X смотрит вдоль мирового Y, а локальный Y вдоль −X.
    const Sample samples[] = {
        {origin, Vec3(0.0f), -2.0f},
        {Vec3(10.0f, -5.0f, 4.0f), Vec3(1.0f, 0.0f, 0.0f), 0.0f},
        {Vec3(10.0f, -4.0f, 4.0f), Vec3(1.5f, 0.0f, 0.0f), 1.0f},
        {Vec3(5.0f, -7.0f, 4.0f), Vec3(0.0f, 2.5f, 0.0f), 1.0f},
        {Vec3(6.0f, -5.0f, 10.0f), Vec3(1.0f, 2.0f, 3.0f), 0.0f},
    };
    for (const auto& sample : samples) {
        CAPTURE(float(sample.world.x), float(sample.world.y), float(sample.world.z));
        require_point(sdf::apply_transform(sample.world, transform), sample.local);
        REQUIRE_THAT(sdf::eval_primitive_world(PrimitiveType::Box, sample.world, transform, kBoxParams),
                     WithinAbs(sample.distance, kTolerance));
    }
}

TEST_CASE("Quaternion signs agree for a cyclic rotation and a fractional scale", "[sdf][transform]") {
    const Vec3 origin(-3.0f, 5.0f, -2.0f);
    // Поворот на 120° вокруг (1, 1, 1) отображает (x, y, z) в (z, x, y).
    const Vec3 world(-2.75f, 5.375f, -2.125f);
    const Vec3 local(1.5f, -0.5f, 1.0f);
    for (const float sign : {1.0f, -1.0f}) {
        CAPTURE(sign);
        const auto transform = sdf::make_transform(origin, float4(sign, sign, sign, sign), 0.25f);
        require_point(sdf::apply_transform(world, transform), local);
        REQUIRE_THAT(sdf::eval_primitive_world(PrimitiveType::Box, world, transform, kBoxParams),
                     WithinAbs(0.125f, kTolerance));
    }
}

TEST_CASE("World transform preserves a representable offset at a large origin", "[sdf][transform]") {
    const Vec3 origin(1048576.0f, -1048576.0f, 1048576.0f);
    const auto transform = sdf::make_transform(origin, float4(0.0f, 0.0f, 0.6f, 0.8f), 0.5f);
    const Vec3 world = origin + Vec3(0.25f, -0.375f, 0.5f);
    // После вычитания начала применяется обратный поворот с cos=0.28 и sin=0.96.
    require_point(sdf::apply_transform(world, transform), Vec3(-0.58f, -0.69f, 1.0f));
    REQUIRE_THAT(sdf::eval_primitive_world(PrimitiveType::Box, world, transform, kBoxParams),
                 WithinAbs(-0.21f, kTolerance));
}

TEST_CASE("Transform construction rejects invalid or unrepresentable inputs", "[sdf][transform]") {
    const Vec3 origin(0.0f);
    const float4 identity(0.0f, 0.0f, 0.0f, 1.0f);
    constexpr float infinity = std::numeric_limits<float>::infinity();
    constexpr float nan = std::numeric_limits<float>::quiet_NaN();
    constexpr float unrepresentable_inverse = std::numeric_limits<float>::denorm_min();

    REQUIRE_THROWS_AS(sdf::make_transform(origin, float4(0.0f), 1.0f), std::invalid_argument);
    for (const float scale : {0.0f, -1.0f, infinity, nan, unrepresentable_inverse, 4.0e-39f, 1.0e38f}) {
        CAPTURE(scale);
        REQUIRE_THROWS_AS(sdf::make_transform(origin, identity, scale), std::invalid_argument);
    }
    for (const float nonfinite : {infinity, nan}) {
        CAPTURE(nonfinite);
        REQUIRE_THROWS_AS(sdf::make_transform(Vec3(0.0f, nonfinite, 0.0f), identity, 1.0f),
                          std::invalid_argument);
        REQUIRE_THROWS_AS(sdf::make_transform(origin, float4(nonfinite, 0.0f, 0.0f, 1.0f), 1.0f),
                          std::invalid_argument);
    }
}

TEST_CASE("Large normal scale preserves the axes of a rotated frame", "[sdf][transform]") {
    constexpr float scale = 7.0e37f;
    const auto transform = sdf::make_transform(Vec3(0.0f), float4(0.0f, 0.0f, 0.38268343f, 0.92387953f), scale);
    require_point(sdf::apply_transform(Vec3(scale, 0.0f, 0.0f), transform), Vec3(0.70710678f, -0.70710678f, 0.0f));
}

TEST_CASE("World primitive dispatch preserves the invalid type sentinel", "[sdf][transform]") {
    const Vec3 origin(0.0f);
    const auto transform = sdf::make_transform(origin, float4(0.0f, 0.0f, 0.0f, 1.0f), 2.0f);
    REQUIRE(sdf::eval_primitive_world(PrimitiveType::COUNT, origin, transform, kBoxParams) ==
            std::numeric_limits<float>::max());
}

TEST_CASE("World primitive distance remains 1-Lipschitz under a similarity transform", "[sdf][transform]") {
    const Vec3 origin(3.0f, -4.0f, 5.0f);
    const float4 rotation(1.0f, -2.0f, 3.0f, 4.0f);
    for (const float scale : {0.5f, 2.0f}) {
        CAPTURE(scale);
        const auto transform = sdf::make_transform(origin, rotation, scale);
        const auto distance = [&](Vec3 world) {
            return sdf::eval_primitive_world(PrimitiveType::Box, world, transform, kBoxParams);
        };
        const Vec3 extent(4.0f * scale);
        sdf_test::require_grid_lipschitz(distance, origin - extent, origin + extent);
    }
}
