#include "../bench/camera_event_fixture.h"
#include <catch2/catch_test_macros.hpp>
#include <limits>

TEST_CASE("In-place event expansion retains the lowest uncancelled term", "[camera_event]") {
    const double terms[8]{0x1p160, 0x1p80, 1, 0x1p-80, -0x1p160, -0x1p80, -1, -0x1p-80};
    const auto remainder = camera_event_terms_order(terms, 7);
    REQUIRE(remainder.valid == 1);
    REQUIRE(remainder.order == 1);
    const auto tie = camera_event_terms_order(terms, 8);
    REQUIRE(tie.valid == 1);
    REQUIRE(tie.order == 0);
    REQUIRE(camera_event_terms_order(terms, 9).valid == 0);
}

TEST_CASE("Camera raw decoder preserves binary32 extrema and signed subnormals", "[camera_event]") {
    struct Value { uint32_t source; uint64_t expected; };
    constexpr Value values[]{
        {0, 0}, {0x80000000u, 0x8000000000000000ull},
        {1, 0x36a0000000000000ull}, {0x80000001u, 0xb6a0000000000000ull},
        {0x007fffffu, 0x380fffffc0000000ull}, {0x00800000u, 0x3810000000000000ull},
        {0x3f800000u, 0x3ff0000000000000ull}, {0xbf800000u, 0xbff0000000000000ull},
        {0x7f7fffffu, 0x47efffffe0000000ull}, {0xff7fffffu, 0xc7efffffe0000000ull}};
    for (auto v : values) {
        const auto result = camera_event_decode(v.source);
        REQUIRE(result.valid == 1);
        REQUIRE(std::bit_cast<uint64_t>(result.value) == v.expected);
    }
    for (uint32_t bits : {0x7f800000u, 0xff800000u, 0x7fc00000u, 0xffc00001u, 0x7f800001u}) {
        const auto result = camera_event_decode(bits);
        REQUIRE(result.valid == 0);
        REQUIRE(std::bit_cast<uint64_t>(result.value) == 0);
    }
}

TEST_CASE("Camera event order survives identical rounded quotients and exact scaled ties", "[camera_event]") {
    // Каждое время округляется к1 в double, но события1+{1,2,3}/2^100 различны.
    const auto a = camera_event_face(1, 0xf1800000u, 0x71800000u);
    const auto b = camera_event_face(2, 0xf1800000u, 0x71800000u);
    const auto c = camera_event_face(3, 0xf1800000u, 0x71800000u);
    for (const auto event : {a, b, c}) {
        REQUIRE(event.valid == 1);
        REQUIRE((event.numerator_hi + event.numerator_lo) / event.denominator == 1);
    }
    const auto equal_a = camera_event_face(2, 0xf2000000u, 0x72000000u);
    REQUIRE(camera_event_compare(a, equal_a).valid == 1);
    REQUIRE(camera_event_compare(a, equal_a).order == 0);
    for (const auto pair : {std::array{a, b}, std::array{b, c}, std::array{a, c}}) {
        REQUIRE(camera_event_compare(pair[0], pair[1]).valid == 1);
        REQUIRE(camera_event_compare(pair[0], pair[1]).order == -1);
        REQUIRE(camera_event_compare(pair[1], pair[0]).order == 1);
    }
    const auto negative_a = camera_event_face(1, 0x71800000u, 0xf1800000u);
    const auto negative_b = camera_event_face(2, 0x71800000u, 0xf1800000u);
    REQUIRE(camera_event_compare(negative_a, negative_b).order == 1);
}

TEST_CASE("Camera invalid events cannot become exact ties", "[camera_event]") {
    const auto zero = camera_event_parameter(0);
    const auto negative_zero = camera_event_parameter(0x80000000u);
    REQUIRE(camera_event_compare(zero, negative_zero).valid == 1);
    REQUIRE(camera_event_compare(zero, negative_zero).order == 0);
    for (const auto bad : {camera_event_face(0, 0, 0), camera_event_face(0, 0, 0x80000000u),
                          camera_event_face(0, 0x7fc00000u, 0x3f800000u),
                          camera_event_face(0, 0, 0x7f800000u), camera_event_parameter(0xff800000u)}) {
        REQUIRE(bad.valid == 0);
        REQUIRE(bad.numerator_hi == 0);
        REQUIRE(bad.numerator_lo == 0);
        REQUIRE(bad.denominator == 0);
        REQUIRE(camera_event_compare(bad, zero).valid == 0);
        REQUIRE(camera_event_compare(zero, bad).valid == 0);
        REQUIRE(camera_event_compare(bad, bad).valid == 0);
    }
}

TEST_CASE("Camera events compare rational boundaries against raw near and far parameters", "[camera_event]") {
    const auto third = camera_event_face(1, 0, 0x40400000u);
    REQUIRE(camera_event_compare(third, camera_event_parameter(0x3eaaaaaau)).order == 1);
    REQUIRE(camera_event_compare(third, camera_event_parameter(0x3eaaaaabu)).order == -1);
    const auto large = camera_event_face(std::numeric_limits<int32_t>::max(), 0xff7fffffu, 1);
    const auto tiny = camera_event_face(0, 0x80000001u, 0x7f7fffffu);
    REQUIRE(camera_event_compare(large, tiny).valid == 1);
    REQUIRE(camera_event_compare(large, tiny).order == 1);
    REQUIRE(camera_event_compare(tiny, camera_event_parameter(0)).order == 1);
    REQUIRE(camera_event_compare(tiny, camera_event_parameter(1)).order == -1);
}

TEST_CASE("Camera event decisions and decoder bits agree with independent Fraction corpus", "[camera_event]") {
    using namespace camera_event_fixture;
    for (uint32_t i = 0; i < std::size(camera_event_cases); ++i) {
        const auto& test = camera_event_cases[i];
        INFO(test.name);
        REQUIRE(verify(test, cpu_packet(test, i), i));
        const auto reversed = camera_event_compare(make(test.b), make(test.a));
        REQUIRE(reversed.valid == test.expected_valid);
        REQUIRE(reversed.order == -test.expected_order);
    }
}
