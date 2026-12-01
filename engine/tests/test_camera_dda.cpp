#include "../bench/camera_dda_fixture.h"
#include <catch2/catch_test_macros.hpp>

TEST_CASE("Camera DDA traces match independent Fraction closed AABB enumeration", "[camera_dda]") {
    using namespace camera_dda_fixture;
    REQUIRE(std::size(camera_dda_cases) > 0);
    uint32_t segments = 0;
    for (uint32_t i = 0; i < std::size(camera_dda_cases); ++i) {
        const auto& test = camera_dda_cases[i];
        INFO(test.name);
        const auto packet = cpu_packet(test, i);
        REQUIRE(verify(test, packet, i));
        segments += packet[4];
    }
    REQUIRE(segments > 0);
}

TEST_CASE("Camera DDA exhausted segment budget is explicit and terminal", "[camera_dda]") {
    CameraRayBits ray{};
    ray.origin[0] = std::bit_cast<uint32_t>(-1.0f);
    ray.origin[1] = ray.origin[2] = std::bit_cast<uint32_t>(0.5f);
    ray.direction[0] = std::bit_cast<uint32_t>(1.0f);
    ray.far_bits = std::bit_cast<uint32_t>(8.0f);
    CameraDdaGrid grid{};
    grid.upper[0] = 3; grid.upper[1] = grid.upper[2] = 1; grid.pitch = 1;
    auto state = camera_dda_begin(ray, grid);
    REQUIRE(state.status == camera_dda_active);
    // Принудительно исчерпываем бюджет именно до следующего сегмента;
    // он не может превратиться в геометрический Miss или обычный Done.
    state.segment_bound = state.segments;
    state = camera_dda_advance(state);
    REQUIRE(state.status == camera_dda_unresolved);
    REQUIRE(state.reason == camera_dda_segment_budget);
    REQUIRE(camera_dda_terminal_unchanged(state, camera_dda_advance(state)));
}
