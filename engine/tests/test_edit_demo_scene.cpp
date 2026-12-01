#include "../bench/edit_demo_scene.h"

#include <catch2/catch_test_macros.hpp>
#include <cmath>

TEST_CASE("Flange picking and reversible CSG drag follow the camera rays", "[edit-demo]") {
    EditDemoScene scene;
    constexpr unsigned width = 320, height = 180;
    const auto initial = scene.cut_position();
    const auto display = scene.display();
    const auto first_rays = scene.rays(width, height);
    scene.orbit(68, 32);
    CHECK(scene.rays(width, height) != first_rays);
    const auto project = [&](float x, float y) { return scene.project_on_face(x, y, width, height); };
    const auto wrong = project(0, 0);
    CHECK_FALSE(scene.begin_drag(wrong[0], wrong[1], width, height));
    // Grab off-centre. The click offset is preserved across the drag.
    const auto start = project(initial[0] + 1.0f, initial[1] - 0.5f);
    const auto mid = project(1.0f, -0.5f);
    const auto end = project(9.0f, 2.0f);
    REQUIRE(scene.begin_drag(start[0], start[1], width, height));
    CHECK_FALSE(scene.drag_to(start[0], start[1], width, height));
    REQUIRE(scene.drag_to(mid[0], mid[1], width, height));
    REQUIRE(scene.drag_to(end[0], end[1], width, height));
    CHECK(std::abs(scene.cut_position()[0] - 8.0f) < 1e-4f);
    CHECK(std::abs(scene.cut_position()[1] - 2.5f) < 1e-4f);
    scene.end_drag();
    REQUIRE(scene.undo());
    CHECK(scene.cut_position() == initial);
    CHECK_FALSE(scene.undo());
    scene.orbit(-68, -32);
    CHECK(scene.rays(width, height) == first_rays);
    CHECK(scene.display() == display);
}
