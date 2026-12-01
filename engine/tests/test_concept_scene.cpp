#include "brick_program.h"
#include "sdf_cpu_api.h"
#include "../bench/concept_scene.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <set>
#include <span>
#include <string>
#include <type_traits>
#include <vector>

namespace {
using Point = std::array<float, 3>;
using sdf_engine::BlendMode;
using sdf_engine::Edit;
using sdf_engine::Operation;
using sdf_engine::PrimitiveType;
using sdf::BrickInstruction;
using sdf::BrickInstructionKind;

constexpr float field_band = 4.0f;
constexpr float selected_tolerance = 1e-5f;

struct ExpectedProbe {
    const char* name;
    Point point;
    int sign;
};

constexpr std::array<ExpectedProbe, 5> expected_probes{{
    {"outside_domain_margin", {55, 41, 27}, 1},
    {"reactor_cavity", {12, 6, 2}, 1},
    {"reactor_rear_wall", {0, 15, -7}, -1},
    {"left_front_foot", {-35, -25, -21}, -1},
    {"service_pull_tab_center", {47, -29, -7}, -1},
}};

bool same_edit_bytes(std::span<const Edit> a, std::span<const Edit> b) {
    return a.size() == b.size() &&
        std::memcmp(a.data(), b.data(), a.size_bytes()) == 0;
}

bool same_instruction_bytes(std::span<const BrickInstruction> a,
                            std::span<const BrickInstruction> b) {
    return a.size() == b.size() &&
        std::memcmp(a.data(), b.data(), a.size_bytes()) == 0;
}

sdf::Vec3 to_vec3(const Point& p) {
    return sdf::Vec3(p[0], p[1], p[2]);
}

void require_field_sign(const sdf::BrickProgram& program, const Point& point, int expected) {
    const float value = program.eval_full(to_vec3(point));
    CAPTURE(point, expected, value);
    REQUIRE(std::abs(value) > 0.05f);
    REQUIRE((value < 0 ? -1 : 1) == expected);
}

template <std::size_t N>
void compare_selected_region(const sdf::BrickProgram& program, const char* name,
                             const sdf::Bounds3& region, const std::array<Point, N>& points) {
    const auto selected = program.select(region);
    for (const auto& point : points) {
        for (int axis = 0; axis < 3; ++axis) {
            CAPTURE(name, point, axis, region.lower[axis], region.upper[axis]);
            REQUIRE(point[axis] >= region.lower[axis]);
            REQUIRE(point[axis] <= region.upper[axis]);
        }
        const float full = program.eval_full(to_vec3(point));
        const float partial = program.eval_selected(std::span<const BrickInstruction>(selected),
                                                    to_vec3(point));
        CAPTURE(name, point, full, partial);
        REQUIRE(std::abs(full - partial) <= selected_tolerance);
    }
}

void check_level_structure_and_probes(const ConceptScene& scene) {
    REQUIRE_FALSE(scene.name.empty());
    REQUIRE_FALSE(scene.edits.empty());
    REQUIRE(scene.edit_names.size() == scene.edits.size());

    std::set<std::string> names;
    for (const auto& name : scene.edit_names) {
        REQUIRE_FALSE(name.empty());
        REQUIRE(names.insert(name).second);
    }

    std::array<bool, static_cast<std::size_t>(PrimitiveType::COUNT)> primitive_types{};
    std::array<bool, static_cast<std::size_t>(Operation::COUNT)> operations{};
    std::array<bool, static_cast<std::size_t>(BlendMode::COUNT)> blends{};
    std::vector<bool> referenced(scene.edits.size(), false);
    bool has_active_blend = false;
    unsigned depth = 0;
    unsigned max_depth = 0;

    for (const auto& instruction : scene.instructions) {
        switch (instruction.kind) {
        case BrickInstructionKind::Begin:
            ++depth;
            max_depth = std::max(max_depth, depth);
            break;
        case BrickInstructionKind::Edit: {
            REQUIRE(instruction.edit_index < scene.edits.size());
            referenced[instruction.edit_index] = true;
            const auto& edit = scene.edits[instruction.edit_index];
            const auto type = static_cast<std::size_t>(edit.type);
            const auto operation = static_cast<std::size_t>(edit.op);
            const auto blend = static_cast<std::size_t>(edit.blend);
            REQUIRE(type < primitive_types.size());
            REQUIRE(operation < operations.size());
            REQUIRE(blend < blends.size());
            primitive_types[type] = true;
            operations[operation] = true;
            blends[blend] = true;
            has_active_blend |= edit.blend != BlendMode::None && edit.blend_radius_k > 0;
            break;
        }
        case BrickInstructionKind::End: {
            REQUIRE(depth > 0);
            const auto operation = static_cast<std::size_t>(instruction.op);
            const auto blend = static_cast<std::size_t>(instruction.blend);
            REQUIRE(operation < operations.size());
            REQUIRE(blend < blends.size());
            operations[operation] = true;
            blends[blend] = true;
            has_active_blend |= instruction.blend != BlendMode::None && instruction.k > 0;
            --depth;
            break;
        }
        default:
            FAIL("Исходный ConceptScene содержит недопустимую инструкцию");
        }
    }
    REQUIRE(depth == 0);
    REQUIRE(max_depth >= 2);
    REQUIRE(max_depth <= 8);
    REQUIRE(std::all_of(referenced.begin(), referenced.end(), [](bool value) { return value; }));
    REQUIRE(std::all_of(primitive_types.begin(), primitive_types.end(), [](bool value) { return value; }));

    REQUIRE(operations[static_cast<std::size_t>(Operation::Union)]);
    REQUIRE(operations[static_cast<std::size_t>(Operation::Difference)]);
    REQUIRE(operations[static_cast<std::size_t>(Operation::Intersect)]);
    REQUIRE(blends[static_cast<std::size_t>(BlendMode::None)]);
    REQUIRE(blends[static_cast<std::size_t>(BlendMode::Smooth)]);
    REQUIRE(blends[static_cast<std::size_t>(BlendMode::Chamfer)]);
    REQUIRE(has_active_blend);

    const sdf::BrickProgram program(scene.edits, scene.instructions, field_band);

    std::set<std::string> probe_names;
    for (const auto& probe : scene.probes) {
        REQUIRE_FALSE(probe.name.empty());
        REQUIRE(probe_names.insert(probe.name).second);
        REQUIRE((probe.expected_sign == -1 || probe.expected_sign == 1));
        require_field_sign(program, probe.point, probe.expected_sign);
    }
    for (const auto& expected : expected_probes) {
        const auto probe = std::find_if(scene.probes.begin(), scene.probes.end(), [&](const auto& item) {
            return item.name == expected.name;
        });
        REQUIRE(probe != scene.probes.end());
        REQUIRE(probe->point == expected.point);
        REQUIRE(probe->expected_sign == expected.sign);
    }

    const std::array required_camera_names{
        "hero", "rear_three_quarter", "front", "side", "top", "service_closeup"};
    std::set<std::string> camera_names;
    for (const auto& camera : scene.cameras) {
        REQUIRE_FALSE(camera.name.empty());
        REQUIRE(camera_names.insert(camera.name).second);
        const auto finite = [](const Point& p) {
            return std::all_of(p.begin(), p.end(), [](float x) { return std::isfinite(x); });
        };
        REQUIRE(finite(camera.eye));
        REQUIRE(finite(camera.target));
        REQUIRE(finite(camera.up));
        REQUIRE(camera.vertical_fov_degrees > 0);
        REQUIRE(camera.vertical_fov_degrees < 180);
        Point view{};
        for (int i = 0; i < 3; ++i) view[i] = camera.target[i] - camera.eye[i];
        const float view_length = std::sqrt(view[0] * view[0] + view[1] * view[1] + view[2] * view[2]);
        const float up_length = std::sqrt(camera.up[0] * camera.up[0] + camera.up[1] * camera.up[1] + camera.up[2] * camera.up[2]);
        const Point cross{
            view[1] * camera.up[2] - view[2] * camera.up[1],
            view[2] * camera.up[0] - view[0] * camera.up[2],
            view[0] * camera.up[1] - view[1] * camera.up[0]};
        const float cross_length = std::sqrt(cross[0] * cross[0] + cross[1] * cross[1] + cross[2] * cross[2]);
        REQUIRE(view_length > 0);
        REQUIRE(up_length > 0);
        REQUIRE(cross_length > 1e-4f);
    }
    for (const auto* camera_name : required_camera_names) {
        REQUIRE(camera_names.count(camera_name) == 1);
    }
}
} // namespace

TEST_CASE("Concept scene levels are deterministic and semantically populated", "[concept_scene]") {
    constexpr std::array levels{ConceptLevel::Blockout, ConceptLevel::Detailed, ConceptLevel::Stress};
    std::array<std::size_t, levels.size()> edit_counts{};

    for (std::size_t i = 0; i < levels.size(); ++i) {
        const auto first = make_concept_scene(levels[i]);
        const auto second = make_concept_scene(levels[i]);
        CAPTURE(i, first.name, first.edits.size());
        REQUIRE(first.level == second.level);
        REQUIRE(first.name == second.name);
        REQUIRE(first.edit_names == second.edit_names);
        REQUIRE(first.movable_edit == second.movable_edit);
        REQUIRE(first.move_delta == second.move_delta);
        REQUIRE(same_edit_bytes(first.edits, second.edits));
        REQUIRE(same_instruction_bytes(first.instructions, second.instructions));
        check_level_structure_and_probes(first);
        edit_counts[i] = first.edits.size();
    }

    REQUIRE(edit_counts[0] < edit_counts[1]);
    REQUIRE(edit_counts[1] < edit_counts[2]);
}

TEST_CASE("Selected ConceptScene fields match full evaluation around shell and thin details", "[concept_scene]") {
    constexpr std::array levels{ConceptLevel::Blockout, ConceptLevel::Detailed, ConceptLevel::Stress};
    for (const auto level : levels) {
        const auto scene = make_concept_scene(level);
        const sdf::BrickProgram program(scene.edits, scene.instructions, field_band);

        compare_selected_region(program, "reactor_cavity",
            {{10, 4, 0}, {14, 8, 4}},
            std::array{Point{12, 6, 2}, Point{11, 6, 2}, Point{13, 7, 3}});
        compare_selected_region(program, "reactor_rear_wall",
            {{-2, 13, -9}, {2, 17, -5}},
            std::array{Point{0, 15, -7}, Point{0, 14, -7}, Point{1, 16, -8}});

        const std::array thin_comb_points{
            Point{-15, 25, -10.5f}, Point{-15.75f, 25, -10.5f}, Point{-14.25f, 25, -10.5f}};
        compare_selected_region(program, "resolution_comb_0",
            {{-16, 24, -11.5f}, {-14, 26, -9.5f}}, thin_comb_points);
        require_field_sign(program, thin_comb_points[0], -1);
        require_field_sign(program, thin_comb_points[1], 1);
        require_field_sign(program, thin_comb_points[2], 1);

        const std::array regular_comb_points{
            Point{0, 25, -10.5f}, Point{-2, 25, -10.5f}, Point{2, 25, -10.5f}};
        compare_selected_region(program, "resolution_comb_3",
            {{-2.5f, 24, -11.5f}, {2.5f, 26, -9.5f}}, regular_comb_points);
        require_field_sign(program, regular_comb_points[0], -1);
        require_field_sign(program, regular_comb_points[1], 1);
        require_field_sign(program, regular_comb_points[2], 1);

        compare_selected_region(program, "service_pull_tab_before_after",
            {{44, -32, -11}, {53, -26, -3}},
            std::array{Point{45, -29, -7}, Point{51.5f, -29, -7}});
    }
}

TEST_CASE("Moving and undoing the movable service tab changes only its local field", "[concept_scene]") {
    auto scene = make_concept_scene(ConceptLevel::Blockout);
    REQUIRE(scene.movable_edit < scene.edits.size());
    REQUIRE(scene.movable_edit == scene.edits.size() - 1);
    REQUIRE(scene.edit_names[scene.movable_edit] == "service_pull_tab");

    const auto original_edits = scene.edits;
    const auto original_instructions = scene.instructions;
    const auto original_names = scene.edit_names;
    const auto original_probes = scene.probes;
    const auto& original = original_edits[scene.movable_edit];
    REQUIRE(original.type == PrimitiveType::Box);
    REQUIRE(original.op == Operation::Union);
    REQUIRE(original.blend == BlendMode::None);
    REQUIRE(original.blend_radius_k == 0);
    REQUIRE(original.transform.position[0] == 47);
    REQUIRE(original.transform.position[1] == -29);
    REQUIRE(original.transform.position[2] == -7);
    const Point expected_move_delta{3, 0, 0};
    REQUIRE(scene.move_delta == expected_move_delta);

    const sdf::BrickProgram before(scene.edits, scene.instructions, field_band);
    const Point old_only{45.5f, -29, -7};
    const Point new_only{51.5f, -29, -7};
    const float old_before = before.eval_full(to_vec3(old_only));
    const float new_before = before.eval_full(to_vec3(new_only));

    const auto movable_probe = std::find_if(scene.probes.begin(), scene.probes.end(), [](const auto& probe) {
        return probe.name == "service_pull_tab_center";
    });
    REQUIRE(movable_probe != scene.probes.end());

    for (int axis = 0; axis < 3; ++axis) {
        scene.edits[scene.movable_edit].transform.position[axis] += scene.move_delta[axis];
    }
    REQUIRE(scene.edits[scene.movable_edit].transform.position[0] == 50);
    REQUIRE(scene.edits[scene.movable_edit].transform.position[1] == -29);
    REQUIRE(scene.edits[scene.movable_edit].transform.position[2] == -7);
    for (int axis = 0; axis < 3; ++axis) movable_probe->point[axis] += scene.move_delta[axis];
    const auto moved_probe = std::find_if(scene.probes.begin(), scene.probes.end(), [](const auto& probe) {
        return probe.name == "service_pull_tab_center";
    });
    REQUIRE(moved_probe != scene.probes.end());
    const Point moved_probe_point{50, -29, -7};
    REQUIRE(moved_probe->point == moved_probe_point);
    for (std::size_t i = 0; i < scene.edits.size(); ++i) {
        if (i != scene.movable_edit) {
            REQUIRE(std::memcmp(&scene.edits[i], &original_edits[i], sizeof(Edit)) == 0);
        }
    }
    REQUIRE(scene.instructions.size() == original_instructions.size());
    REQUIRE(same_instruction_bytes(scene.instructions, original_instructions));
    REQUIRE(scene.edit_names == original_names);

    const sdf::BrickProgram moved(scene.edits, scene.instructions, field_band);
    const float old_after = moved.eval_full(to_vec3(old_only));
    const float new_after = moved.eval_full(to_vec3(new_only));
    CAPTURE(old_before, old_after, new_before, new_after);
    REQUIRE(old_before < -0.05f);
    REQUIRE(old_after > 0.05f);
    REQUIRE(new_before > 0.05f);
    REQUIRE(new_after < -0.05f);
    require_field_sign(moved, moved_probe->point, -1);

    // Возврат исходного Edit должен восстановить все байты и весь sampled field.
    scene.edits[scene.movable_edit] = original_edits[scene.movable_edit];
    scene.probes = original_probes;
    REQUIRE(same_edit_bytes(scene.edits, original_edits));
    REQUIRE(same_instruction_bytes(scene.instructions, original_instructions));
    REQUIRE(scene.edit_names == original_names);
    REQUIRE(scene.probes.size() == original_probes.size());
    for (std::size_t i = 0; i < scene.probes.size(); ++i) {
        REQUIRE(scene.probes[i].name == original_probes[i].name);
        REQUIRE(scene.probes[i].point == original_probes[i].point);
        REQUIRE(scene.probes[i].expected_sign == original_probes[i].expected_sign);
    }
    const sdf::BrickProgram restored(scene.edits, scene.instructions, field_band);
    std::vector<Point> snapshot_points{old_only, new_only};
    for (const auto& probe : scene.probes) snapshot_points.push_back(probe.point);
    snapshot_points.insert(snapshot_points.end(), {
        {-15, 25, -10.5f}, {-15.75f, 25, -10.5f}, {-14.25f, 25, -10.5f},
        {0, 25, -10.5f}, {-2, 25, -10.5f}, {2, 25, -10.5f}});
    for (const auto& point : snapshot_points) {
        const float expected = before.eval_full(to_vec3(point));
        const float actual = restored.eval_full(to_vec3(point));
        CAPTURE(point, expected, actual);
        REQUIRE(actual == expected);
    }
}
