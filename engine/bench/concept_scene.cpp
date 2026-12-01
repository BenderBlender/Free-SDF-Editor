#include "concept_scene.h"

#include "sdf_cpu_api.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <stdexcept>
#include <utility>

namespace {
using P = std::array<float, 3>;
using Type = sdf_engine::PrimitiveType;
using Op = sdf_engine::Operation;
using Blend = sdf_engine::BlendMode;
using Kind = sdf::BrickInstructionKind;
constexpr float pi = 3.14159265358979323846f;

std::string numbered(const std::string& prefix, int a, int b = -1, int c = -1) {
    auto result = prefix + "_" + std::to_string(a);
    if (b >= 0) result += "_" + std::to_string(b);
    if (c >= 0) result += "_" + std::to_string(c);
    return result;
}

struct Builder {
    ConceptScene scene{};
    uint32_t group = 0;
    std::vector<uint32_t> groups;

    uint32_t add(const std::string& name, Type type, P center,
                 std::initializer_list<float> params, Op op = Op::Union,
                 Blend blend = Blend::None, float k = 0, float degrees = 0,
                 P rotation_axis = {0, 0, 1}) {
        sdf_engine::Edit edit{};
        edit.type = type;
        edit.op = op;
        edit.blend = blend;
        edit.blend_radius_k = k;
        const float half = degrees * pi / 360.0f;
        const float sine = std::sin(half);
        edit.transform = sdf::make_transform(sdf::Vec3(center[0], center[1], center[2]),
            hlslpp::float4(rotation_axis[0] * sine, rotation_axis[1] * sine,
                          rotation_axis[2] * sine, std::cos(half)), 1);
        std::copy(params.begin(), params.end(), edit.params);
        edit.group_id = groups.empty() ? 0 : groups.back();
        const auto index = static_cast<uint32_t>(scene.edits.size());
        scene.edits.push_back(edit);
        scene.edit_names.push_back(name);
        scene.instructions.push_back({Kind::Edit, index});
        return index;
    }

    void begin() {
        groups.push_back(++group);
        scene.instructions.push_back({Kind::Begin});
    }

    void end(Op op = Op::Union, Blend blend = Blend::None, float k = 0) {
        scene.instructions.push_back({Kind::End, 0, op, blend, k});
        groups.pop_back();
    }

    uint32_t box(const std::string& name, P center, P size, Op op = Op::Union,
                 float round = 0, float degrees = 0) {
        return add(name, round > 0 ? Type::RoundedBox : Type::Box, center,
                   {size[0], size[1], size[2], round}, op, Blend::None, 0, degrees);
    }

    void orient_y(uint32_t index, int axis) {
        auto& t = scene.edits[index].transform;
        // Кратный 90 градусам поворот задаём точно: округлённый кватернион
        // лишил бы обычные осевые цилиндры доказанного influence-culling.
        if (axis == 2) {
            t.to_local[1][1] = 0; t.to_local[1][2] = 1;
            t.to_local[2][1] = -1; t.to_local[2][2] = 0;
        } else if (axis == 0) {
            t.to_local[0][0] = 0; t.to_local[0][1] = -1;
            t.to_local[1][0] = 1; t.to_local[1][1] = 0;
        }
    }

    void orient_z_x(uint32_t index) {
        auto& t = scene.edits[index].transform;
        t.to_local[0][0] = 0; t.to_local[0][2] = -1;
        t.to_local[2][0] = 1; t.to_local[2][2] = 0;
    }

    uint32_t cylinder(const std::string& name, P center, float radius, float height,
                      int axis, Op op = Op::Union, float rounding = 0) {
        const auto index = add(name, rounding > 0 ? Type::RoundedCylinder : Type::Cylinder,
                               center, {radius, height, rounding}, op);
        orient_y(index, axis);
        return index;
    }

    void torus(const std::string& name, P center, float major, float minor, int axis) {
        const auto index = add(name, Type::Torus, center, {major, minor});
        orient_y(index, axis);
    }

    void capsule(const std::string& name, P a, P b, float radius,
                 Blend blend = Blend::None, float k = 0) {
        add(name, Type::Capsule, {0, 0, 0},
            {a[0], a[1], a[2], b[0], b[1], b[2], radius}, Op::Union, blend, k);
    }
};

void reactor(Builder& b, int level) {
    b.begin();
    b.box("reactor_outer_shell", {0, 0, 1}, {48, 34, 30}, Op::Union, 3);
    b.box("reactor_inner_cavity", {0, 0, 1}, {40, 26, 22}, Op::Difference);
    b.cylinder("reactor_top_throat", {0, 0, 15}, 3.2f, 10, 2, Op::Difference);

    // Дочерняя группа отверстий сначала объединяется и обрезается;
    // только её готовое поле вычитается из оболочки.
    b.begin();
    for (int i = 0; i < 3; ++i)
        b.cylinder(numbered("front_window", i), {-14.0f + 14.0f * i, -16, 4.5f},
                   4.5f, 12, 1);
    b.box("front_window_clip", {0, -16, 4.5f}, {42, 14, 7}, Op::Intersect);
    b.end(Op::Difference);
    for (int side = 0; side < 2; ++side) {
        const float s = side == 0 ? -1.0f : 1.0f;
        b.cylinder(numbered("rear_window", side), {s * 12, 16, 5}, 3.5f, 12, 1,
                   Op::Difference);
        b.cylinder(numbered("side_window", side), {s * 23, 0, 5}, 5, 12, 0,
                   Op::Difference);
    }
    const int vents = std::array{5, 15, 31}[level];
    const int vent_rows = level + 1;
    for (int side = 0; side < 2; ++side) {
        const float s = side == 0 ? -1.0f : 1.0f;
        for (int row = 0; row < vent_rows; ++row) {
            for (int i = 0; i < vents; ++i) {
                const float x = -20 + 40.0f * (i + 0.5f) / vents;
                const float z = -11.5f + 3.0f * (row + 0.5f) / vent_rows;
                const float radius = std::array{1.0f, 0.65f, 0.35f}[level];
                b.cylinder(numbered("lower_vent", side, row, i), {x, s * 16, z},
                           radius, 10, 1, Op::Difference);
            }
        }
    }
    b.end();

    b.add("living_core", Type::Bicapsule, {0, 0, -6}, {4.5f, 3.5f, 7});
    b.torus("core_suspension", {0, 0, 0}, 8, 1.5f, 2);
    for (int side = 0; side < 2; ++side) {
        const float s = side == 0 ? -1.0f : 1.0f;
        b.capsule(numbered("core_tendon", side), {s * 3, 0, -3}, {s * 18, 0, -7},
                  1.5f, side == 0 ? Blend::Smooth : Blend::None, side == 0 ? 1.0f : 0);
    }
    b.begin();
    b.add("top_neck", Type::RoundedCone, {0, 0, 17}, {6, 4.5f, 8, 1});
    b.cylinder("top_neck_bore", {0, 0, 17}, 3.2f, 12, 2, Op::Difference);
    b.end();
    b.torus("upper_collector", {0, 0, 20}, 20, 2, 2);
    b.cylinder("collector_left_mount", {-20, 0, 17}, 2, 6, 2);
    b.cylinder("collector_right_mount", {20, 0, 17}, 2, 6, 2);
}

void chassis(Builder& b, int level) {
    for (int ix = 0; ix < 2; ++ix) {
        for (int iy = 0; iy < 2; ++iy) {
            const float x = ix == 0 ? -35.0f : 35.0f;
            const float y = iy == 0 ? -25.0f : 25.0f;
            b.box(numbered("foot", ix, iy), {x, y, -21}, {16, 14, 6});
            b.add(numbered("organic_leg", ix, iy), Type::RoundCone, {0, 0, 0},
                  {x, y, -18, x * 0.55f, y * 0.48f, -7, 3.0f, 4.0f});
            const int bolts = std::array{2, 4, 6}[level];
            for (int u = 0; u < bolts; ++u) {
                for (int v = 0; v < bolts; ++v) {
                    const float bx = x - 6 + 12.0f * (u + 0.5f) / bolts;
                    const float by = y - 5 + 10.0f * (v + 0.5f) / bolts;
                    const std::string name = numbered("foot_fastener", ix * 2 + iy, u, v);
                    b.cylinder(name, {bx, by, -17.8f},
                               std::array{0.9f, 0.65f, 0.42f}[level], 1.4f, 2);
                    b.box(name + "_slot", {bx, by, -17.05f},
                          {1.1f, 0.3f, 0.55f}, Op::Difference);
                }
            }
        }
    }
    for (int side = 0; side < 2; ++side) {
        const float s = side == 0 ? -1.0f : 1.0f;
        b.box(numbered("long_floor_rail", side), {0, s * 25, -17}, {78, 4, 4});
        b.box(numbered("end_floor_rail", side), {s * 35, 0, -17}, {4, 52, 4});
        b.box(numbered("tilted_brace", side), {s * 27, -19, -9}, {17, 4, 4},
              Op::Union, 0, s * 29);
    }
}

void auxiliary_modules(Builder& b, int level) {
    b.begin();
    b.cylinder("left_pump_body", {-35, -3, 0}, 10, 20, 0, Op::Union, 1.5f);
    b.cylinder("left_pump_flange", {-45, -3, 0}, 11, 3, 0);
    b.cylinder("left_pump_bore", {-35, -3, 0}, 7, 30, 0, Op::Difference);
    b.end();
    const int ring_bolts = std::array{8, 24, 48}[level];
    for (int i = 0; i < ring_bolts; ++i) {
        const float angle = 2 * pi * i / ring_bolts;
        b.cylinder(numbered("pump_flange_fastener", i),
                   {-47, -3 + 9.1f * std::cos(angle), 9.1f * std::sin(angle)},
                   std::array{0.9f, 0.65f, 0.35f}[level], 2, 0);
    }
    const int ribs = std::array{3, 8, 18}[level];
    for (int i = 0; i < ribs; ++i)
        b.torus(numbered("pump_cooling_ring", i), {-42 + 15.0f * i / ribs, -3, 0},
                10, std::array{0.8f, 0.55f, 0.3f}[level], 0);

    b.begin();
    b.add("rear_service_case", Type::StretchedCylinder, {31, 21, 1}, {26, 9, 16});
    b.add("rear_service_recess", Type::Box, {31, 21, 8}, {18, 11, 8},
          Op::Difference, Blend::Chamfer, 1.1f);
    b.box("rear_case_trim", {31, 21, 1}, {28, 18, 18}, Op::Intersect, 0, 17);
    b.end();
    b.add("rear_oblique_cover", Type::RoundedBox, {30, 21, -6}, {23, 15, 4, 1},
          Op::Union, Blend::None, 0, -17);
    b.add("rear_exhaust_cone", Type::Cone, {39, 21, 8}, {4, 9},
          Op::Union, Blend::None, 0, 90, {1, 0, 0});
    b.add("rear_lifting_eye", Type::Link, {31, 21, 13}, {2.5f, 3, 1.4f},
          Op::Union, Blend::None, 0, 90, {1, 0, 0});

    b.add("right_socket", Type::HexPrism, {34, -25, -8}, {6, 8});
    b.add("right_socket_cap", Type::Coin, {34, -25, -3.5f}, {6.5f, 3});
    b.box("tab_mount", {44, -29, -12}, {4, 5, 8});

    const std::array<P, 5> hose{{{-22, -11, 2}, {-28, -20, 1}, {-20, -29, -2},
                                {2, -31, -4}, {28, -25, -7}}};
    for (int i = 0; i < 4; ++i)
        b.capsule(numbered("front_hose", i), hose[i], hose[i + 1], 2.4f,
                  i == 2 ? Blend::Smooth : Blend::None, i == 2 ? 1.2f : 0);
    b.capsule("rear_feed", {21, 10, 1}, {29, 16, 4}, 2.6f);
    b.add("left_intake_transition", Type::RoundCone, {0, 0, 0},
          {-26, -3, -3, -20, -4, -7, 3, 2});

    // Открытый изгиб с двумя плоскими срезами даёт вложенную CSG-геометрию,
    // а не неограниченный торус, спрятанный внутри корпуса.
    b.begin();
    b.torus("right_open_elbow", {34, 0, 2}, 8, 2, 1);
    b.box("right_elbow_clip", {38, 0, 2}, {10, 7, 20}, Op::Intersect);
    b.end();
    b.box("elbow_support", {40, 0, -8}, {5, 5, 5});
    b.add("right_ellipsoid_sensor", Type::Ellipsoid, {41, 6, -5}, {4.0f, 2.5f, 3.0f});
    b.add("right_elliptic_duct", Type::EllipticCylinder, {41, -6, -5}, {3.5f, 2.0f, 3.0f, 0.3f});
    b.add("right_wedge_bracket", Type::TriQuadPrism, {41, 0, -13}, {2.0f, 0.8f, 0.2f, 1.5f, 3.0f, 0.1f});
    b.add("right_kite_vane", Type::Rhombus, {44, 10, -12}, {3.0f, 4.5f, 1.8f, 0.7f, 0.25f});
    b.add("right_bellows_hose", Type::TubeSeg, {44, -14, -12},
          {3.5f, 1.6f, 1.8f, 1.0f, 1.4f, 0.35f, 0.0f, float(2 | (1 << 4) | (1 << 6) | (8 << 8))});
    b.add("right_bend_hose", Type::TubeArc, {44, -20, -12},
          {4.2f, 0.85f, 1.5f, 1.5f, 1.0f, 1.4f, 0.35f, float(2 | (1 << 4) | (1 << 6) | (8 << 8))});
    b.add("right_star_cap", Type::PolygonPrism, {44, -2, -12},
          {2.4f, 2.4f, 2.0f, 5.0f, 0.35f, 0.12f, 0.0f});
    b.add("right_chamfer_lug", Type::ProfileSweep, {44, 4, -12},
          {2.2f, 1.4f, 1.8f, 0.45f, 0.0f, 0.0f, 0.0f, 0.0f});
    b.add("right_contour_emblem", Type::Contour2D, {44, 16, -12},
          {0.0f, 0.0f, 2.0f, 0.25f, 3.0f, 2.5f, 0.0f, 0.0f});
    b.add("right_tube_curve", Type::TubeCurve, {44, -16, -12},
          {0.0f, 0.0f, 1.5f, 1.5f, 2.0f, 0.0f, 0.0f, 0.0f});
    b.add("right_gear_drive", Type::Gear, {44, -8, -12},
          {1.8f, 1.4f, 0.45f, 0.34906585f, 0.05f, 0.0f, 0.4f, 12.0f});
}

bool blocks_window(int side, float x, float z, float hx, float hz) {
    const std::array<float, 3> centers = side == 0
        ? std::array<float, 3>{-14, 0, 14} : std::array<float, 3>{-12, 12, 1000};
    const float radius = side == 0 ? 4.6f : 3.6f;
    for (const float cx : centers) {
        const float dx = std::max(std::abs(x - cx) - hx, 0.0f);
        const float dz = std::max(std::abs(z - (side == 0 ? 4.5f : 5.0f)) - hz, 0.0f);
        if (dx * dx + dz * dz < radius * radius) return true;
    }
    return false;
}

void surface_detail(Builder& b, int level) {
    const int columns = std::array{3, 8, 15}[level];
    const int rows = std::array{2, 5, 10}[level];
    const float pitch_x = 44.0f / columns;
    const float pitch_z = 18.0f / rows;
    const float width = pitch_x - 0.65f;
    const float height = pitch_z - 0.65f;
    const float fastener_radius = std::array{0.8f, 0.45f, 0.22f}[level];
    for (int side = 0; side < 2; ++side) {
        const float s = side == 0 ? -1.0f : 1.0f;
        for (int row = 0; row < rows; ++row) {
            for (int col = 0; col < columns; ++col) {
                const float x = -22 + pitch_x * (col + 0.5f);
                const float z = -6 + pitch_z * (row + 0.5f);
                if (blocks_window(side, x, z, width * 0.5f, height * 0.5f)) continue;
                const auto name = numbered("service_panel", side, row, col);
                b.box(name, {x, s * 17.7f, z}, {width, 2, height});
                for (int corner = 0; corner < 4; ++corner) {
                    const float bx = x + ((corner & 1) ? 0.3f : -0.3f) * width;
                    const float bz = z + ((corner & 2) ? 0.3f : -0.3f) * height;
                    b.cylinder(numbered(name + "_fastener", corner), {bx, s * 19.2f, bz},
                               fastener_radius, 1.5f, 1);
                }
                b.box(name + "_recess", {x, s * 18.5f, z},
                      {width * 0.45f, 1.0f, height * 0.22f}, Op::Difference);
            }
        }
    }

    const int top_rows = std::array{2, 5, 10}[level];
    const float py = 28.0f / top_rows;
    for (int row = 0; row < top_rows; ++row) {
        for (int col = 0; col < columns; ++col) {
            const float x = -22 + pitch_x * (col + 0.5f);
            const float y = -14 + py * (row + 0.5f);
            const float dx = std::max(std::abs(x) - width * 0.5f, 0.0f);
            const float dy = std::max(std::abs(y) - (py - 0.65f) * 0.5f, 0.0f);
            if (dx * dx + dy * dy < 49) continue;
            const auto name = numbered("top_panel", row, col);
            b.box(name, {x, y, 16.2f}, {width, py - 0.65f, 1.6f});
            for (int corner = 0; corner < 4; ++corner) {
                b.cylinder(numbered(name + "_fastener", corner),
                           {x + ((corner & 1) ? 0.3f : -0.3f) * width,
                            y + ((corner & 2) ? 0.3f : -0.3f) * (py - 0.65f), 17.4f},
                           fastener_radius, 1.4f, 2);
            }
        }
    }

    const int rail_ribs = std::array{8, 24, 52}[level];
    for (int side = 0; side < 2; ++side) {
        const float s = side == 0 ? -1.0f : 1.0f;
        for (int i = 0; i < rail_ribs; ++i) {
            const float x = -32 + 64.0f * (i + 0.5f) / rail_ribs;
            b.box(numbered("rail_rib", side, i), {x, s * 25, -14.3f},
                  {std::array{2.5f, 1.4f, 0.55f}[level], 5.5f, 2.4f});
        }
    }

    // Ряд толщин остаётся одним и тем же на всех уровнях. 0.5 и 1 мм
    // намеренно не обещаются видимыми в кэше с шагом 1 мм.
    for (int i = 0; i < 4; ++i) {
        const float thickness = std::array{0.5f, 1.0f, 2.0f, 3.0f}[i];
        b.box(numbered("resolution_comb", i), {-15 + 5.0f * i, 25, -10.5f},
              {thickness, 3.0f, 6.0f});
    }
}
} // namespace

ConceptScene make_concept_scene(ConceptLevel level) {
    int detail;
    switch (level) {
    case ConceptLevel::Blockout: detail = 0; break;
    case ConceptLevel::Detailed: detail = 1; break;
    case ConceptLevel::Stress: detail = 2; break;
    default: throw std::invalid_argument("Unknown concept scene level");
    }
    Builder b;
    b.scene.level = level;
    b.scene.name = std::array{"biomechanical_pump_blockout", "biomechanical_pump_detailed",
                              "biomechanical_pump_stress"}[detail];
    reactor(b, detail);
    chassis(b, detail);
    auxiliary_modules(b, detail);
    surface_detail(b, detail);

    // Последняя правка намеренно не входит в последующий blend/group:
    // её локальное перемещение проверяет доказанный отсев обычного Box.
    b.scene.movable_edit = b.box("service_pull_tab", {47, -29, -7}, {6, 5, 6});
    b.scene.move_delta = {3, 0, 0};
    b.scene.probes = {
        {"outside_domain_margin", {55, 41, 27}, 1},
        {"reactor_cavity", {12, 6, 2}, 1},
        {"reactor_rear_wall", {0, 15, -7}, -1},
        {"left_front_foot", {-35, -25, -21}, -1},
        {"service_pull_tab_center", {47, -29, -7}, -1},
    };
    b.scene.cameras = {
        {"hero", {145, -175, 115}, {0, 0, -1}, {0, 0, 1}, 45},
        {"rear_three_quarter", {-145, 165, 100}, {0, 0, 0}, {0, 0, 1}, 45},
        {"front", {0, -185, 3}, {0, 0, 3}, {0, 0, 1}, 40},
        {"side", {190, 0, 0}, {0, 0, 0}, {0, 0, 1}, 40},
        {"top", {0, 0, 185}, {0, 0, 0}, {0, 1, 0}, 40},
        {"service_closeup", {-77, -65, 38}, {-24, -6, 1}, {0, 0, 1}, 42},
    };
    return std::move(b.scene);
}
