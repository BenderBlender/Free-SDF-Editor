#include "dirty_region.h"
#include "sdf_bounds.h"

#include <catch2/catch_test_macros.hpp>
#include <cmath>

namespace {

sdf_engine::Edit make_rot_roundcone(std::array<float, 3> pos, float yaw, float k) {
    sdf_engine::Edit e{};
    e.type = sdf_engine::PrimitiveType::RoundCone;
    e.op = sdf_engine::Operation::Union;
    e.blend = (k > 0.0f) ? sdf_engine::BlendMode::Smooth : sdf_engine::BlendMode::None;
    e.blend_radius_k = k;
    const float h = 0.5f * yaw;
    e.transform = sdf::make_transform({pos[0], pos[1], pos[2]}, {0.0f, std::sin(h), 0.0f, std::cos(h)}, 1.25f);
    e.params[0] = 0.0f; e.params[1] = -2.0f; e.params[2] = 0.0f;
    e.params[3] = 0.0f; e.params[4] =  2.0f; e.params[5] = 0.0f;
    e.params[6] = 1.0f; e.params[7] = 0.6f;
    return e;
}

} // namespace

TEST_CASE("DirtyRegion coalesces overlapping boxes and keeps disjoint edits separate", "[sdf][dirty_region]") {
    sdf::DirtyRegion dirty;
    REQUIRE(dirty.empty());

    dirty.add_box({{0.0f, 0.0f, 0.0f}, {5.0f, 5.0f, 5.0f}});
    dirty.add_box({{4.5f, 1.0f, 1.0f}, {9.0f, 4.0f, 4.0f}});
    REQUIRE(dirty.boxes().size() == 1u);
    REQUIRE(dirty.boxes()[0].lower[0] == 0.0f);
    REQUIRE(dirty.boxes()[0].upper[0] == 9.0f);

    dirty.add_box({{50.0f, 50.0f, 50.0f}, {55.0f, 55.0f, 55.0f}});
    REQUIRE(dirty.boxes().size() == 2u);

    const sdf::Bounds3 domain{{0.0f, 0.0f, 0.0f}, {100.0f, 100.0f, 100.0f}};
    const float ratio = dirty.dirty_volume_ratio(domain);
    REQUIRE(ratio > 0.0f);
    REQUIRE(ratio < 0.01f);
}

TEST_CASE("DirtyRegion bounds max coalesced count and handles Intersect / unbounded escalation", "[sdf][dirty_region]") {
    sdf::DirtyRegion dirty;
    for (int i = 0; i < 80; ++i) {
        const float x = float(i) * 10.0f;
        dirty.add_box({{x, 0.0f, 0.0f}, {x + 2.0f, 2.0f, 2.0f}});
    }
    REQUIRE(!dirty.full_dirty());
    REQUIRE(dirty.boxes().size() <= sdf::DirtyRegion::max_coalesced_boxes);

    const auto rc0 = make_rot_roundcone({0.0f, 0.0f, 0.0f}, 0.6f, 0.5f);
    const auto b0 = sdf::edit_influence_bounds0(rc0);
    REQUIRE(b0.has_value());
    REQUIRE(b0->lower[0] < -1.0f);
    REQUIRE(b0->upper[0] > 1.0f);

    // Bounded Intersect expands only to parent group box.
    sdf::DirtyRegion grp_dirty;
    const sdf::Bounds3 parent{{-10.0f, -10.0f, -10.0f}, {10.0f, 10.0f, 10.0f}};
    grp_dirty.add_edit_change(b0, b0, true, parent);
    REQUIRE(!grp_dirty.full_dirty());
    REQUIRE(grp_dirty.boxes().size() == 1u);
    REQUIRE(grp_dirty.boxes()[0].lower[0] == -10.0f);
    REQUIRE(grp_dirty.boxes()[0].upper[0] == 10.0f);

    // Intersect without bounded parent falls back to full_dirty.
    grp_dirty.add_edit_change(b0, b0, true, std::nullopt);
    REQUIRE(grp_dirty.full_dirty());
}

TEST_CASE("DirtyRegion keeps diagonal touching pen segments from collapsing into one huge AABB", "[sdf][dirty_region]") {
    sdf::DirtyRegion stroke;
    for (int i = 0; i < 20; ++i) {
        const float p = float(i) * 1.5f;
        stroke.add_box({{p, p, p}, {p + 1.5f, p + 1.5f, p + 1.5f}});
    }
    REQUIRE(!stroke.full_dirty());
    REQUIRE(stroke.boxes().size() == 20u);
    const sdf::Bounds3 domain{{0.0f, 0.0f, 0.0f}, {60.0f, 60.0f, 60.0f}};
    REQUIRE(stroke.dirty_volume_ratio(domain) < 0.01f);
}
