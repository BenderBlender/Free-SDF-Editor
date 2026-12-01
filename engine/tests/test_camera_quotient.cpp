#include "../bench/camera_quotient_fixture.h"
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <iterator>

TEST_CASE("Camera quotient brackets exact one-third and tiny dyadic offsets", "[camera_quotient]") {
    const auto third_event = camera_event_face(1, 0x00000000u, 0x40400000u);
    const auto third = camera_event_interval(third_event);
    REQUIRE(third.valid == 1);
    REQUIRE(third.reason == camera_quotient_bracket);
    REQUIRE(std::bit_cast<std::uint64_t>(third.lo) == 0x3fd5555555555555ull);
    REQUIRE(std::bit_cast<std::uint64_t>(third.hi) == 0x3fd5555555555556ull);

    // 2^-100 меньше half-ULP около единицы; обе границы проверяются независимо от q.
    const auto perturbed_event = camera_event_face(1, 0x8d800000u, 0x3f800000u);
    const auto perturbed = camera_event_interval(perturbed_event);
    REQUIRE(perturbed.valid == 1);
    REQUIRE(perturbed.reason == camera_quotient_bracket);
    REQUIRE(std::bit_cast<std::uint64_t>(perturbed.lo) == 0x3ff0000000000000ull);
    REQUIRE(std::bit_cast<std::uint64_t>(perturbed.hi) == 0x3ff0000000000001ull);

    const auto negative_zero = camera_event_interval(camera_event_parameter(0x80000000u));
    REQUIRE(negative_zero.valid == 1);
    REQUIRE(negative_zero.reason == camera_quotient_exact);
    REQUIRE(std::bit_cast<std::uint64_t>(negative_zero.lo) == 0);
    REQUIRE(std::bit_cast<std::uint64_t>(negative_zero.hi) == 0);
}

TEST_CASE("Seeded quotient checks domain, zero, four steps and honest fifth refusal", "[camera_quotient]") {
    const auto third = camera_event_face(1, 0x00000000u, 0x40400000u);

    const auto domain = camera_event_interval_seeded(third, std::ldexp(1.0, 281));
    REQUIRE(domain.valid == 0);
    REQUIRE(domain.reason == camera_quotient_seed_domain);
    REQUIRE(domain.steps == 0);

    const auto zero = camera_event_interval_seeded(third, 0.0);
    REQUIRE(zero.valid == 0);
    REQUIRE(zero.reason == camera_quotient_zero_seed);
    REQUIRE(zero.steps == 0);

    // 1 + 2^-50 равно четвёртому nextUp от 1.0 и должно быть найдено на шаге 4.
    const auto four_step_event = camera_event_face(1, 0xa6800000u, 0x3f800000u);
    const auto four_step = camera_event_interval_seeded(four_step_event, 1.0);
    REQUIRE(four_step.valid == 1);
    REQUIRE(four_step.reason == camera_quotient_exact);
    REQUIRE(four_step.steps == 4);
    REQUIRE(std::bit_cast<std::uint64_t>(four_step.lo) == 0x3ff0000000000004ull);
    REQUIRE(std::bit_cast<std::uint64_t>(four_step.hi) == 0x3ff0000000000004ull);

    // Точное 1/3 лежит выше нижнего соседнего double. Из позиции на пять ULP
    // выше него четыре шага вниз ещё не пересекают корень: нужен явный отказ.
    double five_ulps_high = std::bit_cast<double>(std::uint64_t{0x3fd5555555555555ull});
    for (int i = 0; i < 5; ++i)
        five_ulps_high = std::nextafter(five_ulps_high, std::numeric_limits<double>::infinity());
    const auto refused = camera_event_interval_seeded(third, five_ulps_high);
    REQUIRE(refused.valid == 0);
    REQUIRE(refused.reason == camera_quotient_step_budget);
    REQUIRE(refused.steps == 4);
}

TEST_CASE("Unsigned quotient neighbor stepping matches nextafter across signs and carries", "[camera_quotient]") {
    constexpr std::array<std::uint64_t, 10> raw_values{
        0x0000000000000000ull, 0x8000000000000000ull,
        0x0000000000000001ull, 0x8000000000000001ull,
        0x3fefffffffffffffull, 0x3ff0000000000000ull,
        0xbfe0000000000001ull, 0xbff0000000000000ull,
        0x3fe00000ffffffffull, 0xbfe00000ffffffffull};

    for (const auto bits : raw_values) {
        const double value = std::bit_cast<double>(bits);
        const double up = camera_quotient_next(value, true);
        const double down = camera_quotient_next(value, false);
        CAPTURE(bits, std::bit_cast<std::uint64_t>(up), std::bit_cast<std::uint64_t>(down));
        REQUIRE(std::bit_cast<std::uint64_t>(up) ==
                std::bit_cast<std::uint64_t>(std::nextafter(value, std::numeric_limits<double>::infinity())));
        REQUIRE(std::bit_cast<std::uint64_t>(down) ==
                std::bit_cast<std::uint64_t>(std::nextafter(value, -std::numeric_limits<double>::infinity())));
    }
}

TEST_CASE("Camera quotient CPU results match the independent Fraction corpus", "[camera_quotient]") {
    using namespace camera_quotient_fixture;
    REQUIRE(std::size(camera_quotient_cases) > 0);
    std::size_t native = 0, seeded = 0;
    for (std::uint32_t i = 0; i < std::size(camera_quotient_cases); ++i) {
        const auto& test = camera_quotient_cases[i];
        INFO(test.name);
        REQUIRE(verify(test, cpu_packet(test, i), i));
        seeded += test.seeded != 0;
        native += test.seeded == 0;
    }
    REQUIRE(native > 0);
    REQUIRE(seeded > 0);
}
