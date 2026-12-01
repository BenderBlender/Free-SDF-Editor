#include "rig/creature_rig.h"
#include "doc/scene_document.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>
#include <unordered_set>

namespace sdf_studio::rig {

namespace {

constexpr double kPi = 3.14159265358979323846;

float round4(float v) noexcept {
    return std::round(v * 10000.0f) / 10000.0f;
}

bool valid_node_id(const std::string& id) {
    if (id.empty()) return false;
    const unsigned char c0 = static_cast<unsigned char>(id[0]);
    if (!std::isalpha(c0)) return false;
    for (unsigned char ch : id) {
        if (!std::isalnum(ch) && ch != '_') return false;
    }
    return true;
}

std::string side_id(int sign, const char* base) {
    return std::string(base) + (sign < 0 ? "L" : "R");
}

CreatureNode make_node(std::string id,
                       std::string parent,
                       std::array<float, 3> p,
                       float r,
                       CreatureShape shape = CreatureShape::Capsule,
                       bool body = true,
                       CreatureJoint joint = CreatureJoint::Ball,
                       float limit = 60.0f,
                       std::string label = {},
                       std::string group = "body",
                       float sx = 1.0f,
                       float sz = 1.0f,
                       char hinge_axis = 'x',
                       float hinge_min = -90.0f,
                       float hinge_max = 90.0f,
                       std::string color = {}) {
    CreatureNode n{};
    n.id = std::move(id);
    n.parent = std::move(parent);
    n.label = std::move(label);
    n.group = std::move(group);
    n.p = {round4(p[0]), round4(p[1]), round4(p[2])};
    n.r = r;
    n.shape = shape;
    n.body = body;
    n.joint = joint;
    n.limit = limit;
    n.hinge_axis = hinge_axis;
    n.hinge_min = hinge_min;
    n.hinge_max = hinge_max;
    n.sx = sx;
    n.sz = sz;
    n.color = std::move(color);
    return n;
}

using Vec3d = std::array<double, 3>;
using Mat3d = std::array<Vec3d, 3>; // column-major

Vec3d mat3_mul_vec(const Mat3d& m, const Vec3d& v) noexcept {
    return {
        m[0][0] * v[0] + m[1][0] * v[1] + m[2][0] * v[2],
        m[0][1] * v[0] + m[1][1] * v[1] + m[2][1] * v[2],
        m[0][2] * v[0] + m[1][2] * v[1] + m[2][2] * v[2],
    };
}

Mat3d mat3_mul(const Mat3d& a, const Mat3d& b) noexcept {
    return {
        mat3_mul_vec(a, b[0]),
        mat3_mul_vec(a, b[1]),
        mat3_mul_vec(a, b[2]),
    };
}

Mat3d mat3_axis_angle(const std::array<float, 3>& axis_in, float degrees) noexcept {
    if (std::abs(degrees) <= 1e-6f) {
        return {{{1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}}};
    }
    double ax = axis_in[0], ay = axis_in[1], az = axis_in[2];
    const double len = std::sqrt(ax * ax + ay * ay + az * az);
    if (len <= 1e-12) {
        ax = 1.0; ay = 0.0; az = 0.0;
    } else {
        ax /= len; ay /= len; az /= len;
    }
    const double rad = static_cast<double>(degrees) * kPi / 180.0;
    const double c = std::cos(rad);
    const double s = std::sin(rad);
    const double t = 1.0 - c;
    // Column-major Rodrigues matrix
    Mat3d m;
    m[0] = {t * ax * ax + c,      t * ax * ay + s * az, t * ax * az - s * ay};
    m[1] = {t * ax * ay - s * az, t * ay * ay + c,      t * ay * az + s * ax};
    m[2] = {t * ax * az + s * ay, t * ay * az - s * ax, t * az * az + c};
    return m;
}

std::array<float, 9> mat3_from_y_direction(const Vec3d& dir_in) noexcept {
    double dx = dir_in[0], dy = dir_in[1], dz = dir_in[2];
    const double l = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (l <= 1e-9) {
        return {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    }
    dx /= l; dy /= l; dz /= l;
    const Vec3d uy{dx, dy, dz};
    Vec3d ref = (std::abs(uy[1]) < 0.99) ? Vec3d{0.0, 1.0, 0.0} : Vec3d{0.0, 0.0, 1.0};
    // uz = normalize(cross(ref_or_x, uy))
    Vec3d ux{
        ref[1] * uy[2] - ref[2] * uy[1],
        ref[2] * uy[0] - ref[0] * uy[2],
        ref[0] * uy[1] - ref[1] * uy[0],
    };
    const double lx = std::sqrt(ux[0] * ux[0] + ux[1] * ux[1] + ux[2] * ux[2]);
    if (lx <= 1e-9) {
        ux = {1.0, 0.0, 0.0};
    } else {
        ux = {ux[0] / lx, ux[1] / lx, ux[2] / lx};
    }
    const Vec3d uz{
        ux[1] * uy[2] - ux[2] * uy[1],
        ux[2] * uy[0] - ux[0] * uy[2],
        ux[0] * uy[1] - ux[1] * uy[0],
    };
    return {
        static_cast<float>(ux[0]), static_cast<float>(ux[1]), static_cast<float>(ux[2]),
        static_cast<float>(uy[0]), static_cast<float>(uy[1]), static_cast<float>(uy[2]),
        static_cast<float>(uz[0]), static_cast<float>(uz[1]), static_cast<float>(uz[2]),
    };
}

bool parse_hex_color(const std::string& hex, std::array<uint8_t, 3>& out_rgb) {
    if (hex.size() != 7 || hex[0] != '#') return false;
    unsigned int r = 0, g = 0, b = 0;
    if (std::sscanf(hex.c_str() + 1, "%02x%02x%02x", &r, &g, &b) != 3) return false;
    out_rgb = {static_cast<uint8_t>(r), static_cast<uint8_t>(g), static_cast<uint8_t>(b)};
    return true;
}

std::array<uint8_t, 3> group_default_color(const std::string& grp) {
    if (grp == "torso" || grp == "body" || grp == "корпус") {
        return {114u, 48u, 42u};
    }
    if (grp == "head" || grp == "голова") {
        return {214u, 218u, 212u};
    }
    if (grp == "arm" || grp == "рука") {
        return {186u, 194u, 204u};
    }
    if (grp == "leg" || grp == "нога") {
        return {154u, 162u, 174u};
    }
    return {185u, 192u, 194u};
}

void add_tail(CreatureSpec& spec, float length, int segments, float radius, float lift, const std::string& from) {
    const CreatureNode* root = nullptr;
    for (const auto& n : spec.nodes) {
        if (n.id == from) { root = &n; break; }
    }
    if (!root) return;
    const auto base_p = root->p;
    std::string parent = from;
    for (int i = 1; i <= segments; ++i) {
        const std::string id = "tail" + std::to_string(i);
        const float r = radius * (1.0f - 0.45f * float(i) / float(segments));
        spec.nodes.push_back(make_node(
            id, parent,
            {0.0f, base_p[1] + lift * float(i), base_p[2] - (length / float(segments)) * float(i)},
            r, CreatureShape::Capsule, true, CreatureJoint::Ball, 30.0f,
            "Tail " + std::to_string(i), "torso"));
        parent = id;
    }
}

void add_ears(CreatureSpec& spec, float size = 1.0f) {
    const CreatureNode* head = nullptr;
    for (const auto& n : spec.nodes) {
        if (n.id == "head") { head = &n; break; }
    }
    if (!head) return;
    const auto hp = head->p;
    const float hr = head->r;
    for (int s : {-1, 1}) {
        spec.nodes.push_back(make_node(
            side_id(s, "earBase"), "head",
            {float(s) * hr * 0.7f, hp[1] + hr * 0.4f, hp[2] - 0.02f},
            0.02f, CreatureShape::Capsule, false));
        spec.nodes.push_back(make_node(
            side_id(s, "ear"), side_id(s, "earBase"),
            {float(s) * hr * 1.15f, hp[1] + hr * 1.5f * size, hp[2] - 0.03f},
            0.025f * size, CreatureShape::Box, true, CreatureJoint::Ball, 45.0f,
            s < 0 ? "Left Ear" : "Right Ear", "head", 0.4f, 1.3f));
    }
}

void add_horns(CreatureSpec& spec, float size = 1.0f) {
    const CreatureNode* head = nullptr;
    for (const auto& n : spec.nodes) {
        if (n.id == "head") { head = &n; break; }
    }
    if (!head) return;
    const auto hp = head->p;
    const float hr = head->r;
    for (int s : {-1, 1}) {
        spec.nodes.push_back(make_node(
            side_id(s, "hornBase"), "head",
            {float(s) * hr * 0.6f, hp[1] + hr * 0.7f, hp[2] - 0.02f},
            0.02f * size, CreatureShape::Capsule, false));
        spec.nodes.push_back(make_node(
            side_id(s, "horn"), side_id(s, "hornBase"),
            {float(s) * hr * 1.1f, hp[1] + hr * 1.6f * size, hp[2] - 0.05f},
            0.015f * size, CreatureShape::Capsule, true, CreatureJoint::Stiff, 20.0f,
            s < 0 ? "Left Horn" : "Right Horn", "head"));
    }
}

CreatureSpec make_quadruped(std::string name, float length, float leg_height, float thick,
                            float neck_rise, float neck_len, float head_len, float splay,
                            float tail_len, int tail_segs, float snout, float front_drop) {
    CreatureSpec spec{};
    spec.name = std::move(name);
    const float y = leg_height;
    const float z = length * 0.5f;

    spec.nodes.push_back(make_node("pelvis", "", {0.0f, y + 0.05f, -z}, 0.11f * thick,
        CreatureShape::Box, true, CreatureJoint::Ball, 60.0f, "Pelvis", "torso", 1.1f, 1.1f));
    spec.nodes.push_back(make_node("chest", "pelvis", {0.0f, y + 0.08f, z}, 0.13f * thick,
        CreatureShape::Box, true, CreatureJoint::Ball, 25.0f, "Chest", "torso", 1.0f, 1.15f));
    spec.nodes.push_back(make_node("neck", "chest", {0.0f, y + 0.08f + neck_rise, z + neck_len * 0.55f}, 0.06f * thick,
        CreatureShape::Capsule, true, CreatureJoint::Ball, 45.0f, "Neck", "head"));
    spec.nodes.push_back(make_node("head", "neck", {0.0f, y + 0.06f + neck_rise, z + neck_len * 0.55f + head_len},
        0.075f * thick * snout, CreatureShape::Box, true, CreatureJoint::Ball, 40.0f, "Head", "head", 1.05f, 0.95f));

    for (bool front : {true, false}) {
        const std::string parent = front ? "chest" : "pelvis";
        const float zz = front ? (z - 0.04f) : (-z + 0.02f);
        const char* pre = front ? "front" : "back";
        const std::string grp = front ? "arm" : "leg";
        for (int s : {-1, 1}) {
            const float x = float(s) * (0.09f * thick + splay);
            const std::array<float, 3> top{float(s) * 0.09f * thick, y, zz};
            const std::array<float, 3> mid{x + float(s) * splay * 0.6f, y * (front ? 0.44f : 0.55f), zz + (front ? -0.03f : 0.06f)};
            const std::array<float, 3> low{x + float(s) * splay * 0.8f, front ? (0.04f - front_drop) : 0.14f, zz + (front ? 0.01f : -0.05f)};
            const std::array<float, 3> toe{x + float(s) * splay * 0.8f, front ? (0.025f - front_drop) : 0.025f, zz + (front ? 0.07f : 0.01f)};

            const std::string hip_id = side_id(s, (std::string(pre) + "Hip").c_str());
            const std::string up_id = side_id(s, (std::string(pre) + "Upper").c_str());
            const std::string low_id = side_id(s, (std::string(pre) + "Lower").c_str());
            const std::string paw_id = side_id(s, (std::string(pre) + "Paw").c_str());

            spec.nodes.push_back(make_node(hip_id, parent, top, 0.06f * thick, CreatureShape::Capsule, false));
            spec.nodes.push_back(make_node(up_id, hip_id, mid, 0.048f * thick, CreatureShape::Capsule, true,
                                           CreatureJoint::Ball, 70.0f, up_id, grp));
            spec.nodes.push_back(make_node(low_id, up_id, low, 0.034f * thick, CreatureShape::Capsule, true,
                                           CreatureJoint::Hinge, 60.0f, low_id, grp, 1.0f, 1.0f, 'x',
                                           front ? -20.0f : -140.0f, front ? 140.0f : 20.0f));
            spec.nodes.push_back(make_node(paw_id, low_id, toe, 0.03f * thick, CreatureShape::Box, true,
                                           CreatureJoint::Ball, 40.0f, paw_id, grp, 1.2f, 0.6f));
        }
    }
    if (tail_len > 0.0f) {
        add_tail(spec, tail_len, tail_segs, 0.04f * thick, 0.06f, "pelvis");
    }
    return normalize_creature_spec(spec);
}

CreatureSpec make_biped(std::string name, float height = 1.7f, float thick = 1.0f, float head_s = 1.0f, float arm_s = 1.0f) {
    CreatureSpec spec{};
    spec.name = std::move(name);
    const float y = height * 0.52f;
    spec.nodes.push_back(make_node("pelvis", "", {0.0f, y, 0.0f}, 0.11f * thick,
        CreatureShape::Box, true, CreatureJoint::Ball, 60.0f, "Pelvis", "torso", 1.15f, 1.0f));
    spec.nodes.push_back(make_node("spine", "pelvis", {0.0f, y + height * 0.15f, 0.0f}, 0.10f * thick,
        CreatureShape::Capsule, true, CreatureJoint::Ball, 60.0f, "Spine", "torso"));
    spec.nodes.push_back(make_node("chest", "spine", {0.0f, y + height * 0.30f, 0.0f}, 0.14f * thick,
        CreatureShape::Box, true, CreatureJoint::Ball, 60.0f, "Chest", "torso", 1.2f, 1.0f));
    spec.nodes.push_back(make_node("neck", "chest", {0.0f, y + height * 0.41f, 0.0f}, 0.045f * thick,
        CreatureShape::Capsule, true, CreatureJoint::Ball, 60.0f, "Neck", "head"));
    spec.nodes.push_back(make_node("head", "neck", {0.0f, y + height * 0.49f, 0.0f}, 0.095f * thick * head_s,
        CreatureShape::Box, true, CreatureJoint::Ball, 60.0f, "Head", "head", 1.0f, 1.1f));

    for (int s : {-1, 1}) {
        const std::array<float, 3> sh{float(s) * 0.18f * thick, y + height * 0.28f, 0.0f};
        const std::array<float, 3> el{float(s) * 0.30f * thick * arm_s, y + height * 0.12f, 0.0f};
        const std::array<float, 3> wr{float(s) * 0.36f * thick * arm_s, y - height * 0.02f, 0.0f};

        spec.nodes.push_back(make_node(side_id(s, "shoulder"), "chest", sh, 0.055f * thick, CreatureShape::Capsule, false));
        spec.nodes.push_back(make_node(side_id(s, "upperArm"), side_id(s, "shoulder"), el, 0.045f * thick,
            CreatureShape::Capsule, true, CreatureJoint::Ball, 70.0f, side_id(s, "upperArm"), "arm"));
        spec.nodes.push_back(make_node(side_id(s, "forearm"), side_id(s, "upperArm"), wr, 0.035f * thick,
            CreatureShape::Capsule, true, CreatureJoint::Hinge, 90.0f, side_id(s, "forearm"), "arm"));
        spec.nodes.push_back(make_node(side_id(s, "hand"), side_id(s, "forearm"), {wr[0], wr[1] - 0.12f, wr[2]},
            0.035f * thick, CreatureShape::Box, true, CreatureJoint::Ball, 60.0f, side_id(s, "hand"), "arm", 1.0f, 1.25f));

        spec.nodes.push_back(make_node(side_id(s, "thigh"), "pelvis", {float(s) * 0.08f * thick, y - height * 0.12f, 0.0f},
            0.06f * thick, CreatureShape::Capsule, true, CreatureJoint::Ball, 70.0f, side_id(s, "thigh"), "leg"));
        spec.nodes.push_back(make_node(side_id(s, "shin"), side_id(s, "thigh"), {float(s) * 0.09f * thick, height * 0.25f, 0.0f},
            0.045f * thick, CreatureShape::Capsule, true, CreatureJoint::Hinge, 90.0f, side_id(s, "shin"), "leg"));
        spec.nodes.push_back(make_node(side_id(s, "foot"), side_id(s, "shin"), {float(s) * 0.09f * thick, 0.04f, 0.10f},
            0.04f * thick, CreatureShape::Box, true, CreatureJoint::Ball, 60.0f, side_id(s, "foot"), "leg", 1.0f, 1.6f));
    }
    return normalize_creature_spec(spec);
}

CreatureSpec make_spider(std::string name = "Spider", int legs = 8, float body = 0.16f) {
    CreatureSpec spec{};
    spec.name = std::move(name);
    spec.nodes.push_back(make_node("pelvis", "", {0.0f, 0.32f, 0.05f}, body,
        CreatureShape::Sphere, true, CreatureJoint::Ball, 60.0f, "Cephalothorax", "torso"));
    spec.nodes.push_back(make_node("abdomenBase", "pelvis", {0.0f, 0.33f, -body * 0.9f}, 0.08f,
        CreatureShape::Capsule, false));
    spec.nodes.push_back(make_node("abdomen", "abdomenBase", {0.0f, 0.36f, -body * 2.6f}, body * 1.15f,
        CreatureShape::Sphere, true, CreatureJoint::Ball, 60.0f, "Abdomen", "torso"));

    const int half = std::max(2, legs / 2);
    for (int i = 0; i < half * 2; ++i) {
        const int s = (i < half) ? -1 : 1;
        const int k = i % half;
        const float angle = ((-50.0f + float(k) * 100.0f / float(half - 1)) * static_cast<float>(kPi)) / 180.0f;
        const float dx = float(s) * std::cos(angle);
        const float dz = std::sin(angle);
        const std::string lid = "leg" + std::to_string(k + 1);
        auto at = [&](float r, float y) -> std::array<float, 3> {
            return {dx * r, y, 0.05f + dz * r};
        };
        spec.nodes.push_back(make_node(side_id(s, (lid + "Base").c_str()), "pelvis", at(body * 0.9f, 0.32f), 0.035f, CreatureShape::Capsule, false));
        spec.nodes.push_back(make_node(side_id(s, (lid + "Femur").c_str()), side_id(s, (lid + "Base").c_str()),
            at(body + 0.24f, 0.50f), 0.03f, CreatureShape::Capsule, true, CreatureJoint::Ball, 60.0f, lid, "leg"));
        spec.nodes.push_back(make_node(side_id(s, (lid + "Tibia").c_str()), side_id(s, (lid + "Femur").c_str()),
            at(body + 0.42f, 0.20f), 0.022f, CreatureShape::Capsule, true, CreatureJoint::Hinge, 60.0f, lid, "leg"));
        spec.nodes.push_back(make_node(side_id(s, (lid + "Tarsus").c_str()), side_id(s, (lid + "Tibia").c_str()),
            at(body + 0.50f, 0.02f), 0.012f, CreatureShape::Capsule, true, CreatureJoint::Ball, 60.0f, lid, "leg"));
    }
    return normalize_creature_spec(spec);
}

CreatureSpec make_octopus(std::string name = "Octopus", int arms = 8, int segments = 5) {
    CreatureSpec spec{};
    spec.name = std::move(name);
    spec.nodes.push_back(make_node("pelvis", "", {0.0f, 0.62f, 0.0f}, 0.20f,
        CreatureShape::Sphere, true, CreatureJoint::Ball, 60.0f, "Mantle", "torso"));
    spec.nodes.push_back(make_node("head", "pelvis", {0.0f, 0.98f, -0.06f}, 0.17f,
        CreatureShape::Sphere, true, CreatureJoint::Ball, 60.0f, "Head", "head"));

    for (int i = 0; i < arms; ++i) {
        const float a = (float(i) * static_cast<float>(kPi) * 2.0f) / float(arms) + static_cast<float>(kPi) / float(arms);
        const std::string base = "arm" + std::to_string(i + 1) + "Base";
        spec.nodes.push_back(make_node(base, "pelvis", {std::cos(a) * 0.16f, 0.50f, std::sin(a) * 0.16f}, 0.06f,
            CreatureShape::Capsule, false));
        std::string parent = base;
        for (int j = 1; j <= segments; ++j) {
            const float r = 0.16f + float(j) * 0.15f;
            const std::string id = "arm" + std::to_string(i + 1) + "_" + std::to_string(j);
            spec.nodes.push_back(make_node(id, parent,
                {std::cos(a) * r, std::max(0.04f, 0.50f - float(j) * 0.11f), std::sin(a) * r},
                std::max(0.012f, 0.055f - float(j) * 0.009f), CreatureShape::Capsule, true,
                CreatureJoint::Ball, 60.0f, id, "arm"));
            parent = id;
        }
    }
    return normalize_creature_spec(spec);
}

CreatureSpec make_snake(std::string name = "Snake", int segments = 10, float length = 2.0f, float radius = 0.06f) {
    CreatureSpec spec{};
    spec.name = std::move(name);
    spec.nodes.push_back(make_node("pelvis", "", {0.0f, radius, 0.0f}, radius * 1.1f,
        CreatureShape::Capsule, true, CreatureJoint::Ball, 60.0f, "Body", "torso"));
    std::string parent = "pelvis";
    for (int i = 1; i <= segments; ++i) {
        const std::string id = "body" + std::to_string(i);
        spec.nodes.push_back(make_node(id, parent,
            {0.0f, radius, -(float(i) * length) / float(segments) * 0.5f},
            radius * (1.0f - 0.55f * float(i) / float(segments)),
            CreatureShape::Capsule, true, CreatureJoint::Ball, 60.0f, id, "torso"));
        parent = id;
    }
    spec.nodes.push_back(make_node("neck", "pelvis", {0.0f, radius * 1.2f, length / float(segments)},
        radius * 0.95f, CreatureShape::Capsule, true, CreatureJoint::Ball, 60.0f, "Neck", "head"));
    spec.nodes.push_back(make_node("head", "neck", {0.0f, radius * 1.3f, (length / float(segments)) * 1.8f},
        radius * 1.25f, CreatureShape::Box, true, CreatureJoint::Ball, 60.0f, "Head", "head", 1.2f, 0.7f));
    return normalize_creature_spec(spec);
}

std::vector<std::string> collect_descendants(const CreatureSpec& spec, std::string_view root_id) {
    std::vector<std::string> out{std::string(root_id)};
    for (size_t i = 0; i < out.size(); ++i) {
        for (const auto& n : spec.nodes) {
            if (n.parent == out[i]) out.push_back(n.id);
        }
    }
    return out;
}

const CreatureNode* find_node_const(const CreatureSpec& spec, const std::string& id) {
    for (const auto& n : spec.nodes) {
        if (n.id == id) return &n;
    }
    return nullptr;
}

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else out.push_back(static_cast<char>(c));
    }
    return out;
}

std::string fmt_f(float v) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.6g", static_cast<double>(v));
    return buf;
}

// Lightweight standalone JSON parser for pose-lab-ragdoll v1
struct JVal {
    enum class Type { Null, Bool, Num, Str, Arr, Obj } type = Type::Null;
    bool b = false;
    double num = 0.0;
    std::string s;
    std::vector<JVal> arr;
    std::vector<std::pair<std::string, JVal>> obj;

    const JVal* find(std::string_view k) const {
        if (type != Type::Obj) return nullptr;
        for (const auto& [ok, ov] : obj) {
            if (ok == k) return &ov;
        }
        return nullptr;
    }
};

struct JParser {
    std::string_view src;
    size_t i = 0;

    void skip_ws() {
        while (i < src.size()) {
            const unsigned char c = static_cast<unsigned char>(src[i]);
            if (c <= ' ') { ++i; continue; }
            if (c == '/' && i + 1 < src.size() && src[i + 1] == '/') {
                i += 2;
                while (i < src.size() && src[i] != '\n') ++i;
                continue;
            }
            break;
        }
    }

    bool parse_string(std::string& out, std::string* err) {
        skip_ws();
        if (i >= src.size() || src[i] != '"') {
            if (err) *err = "Expected '\"' in creature JSON";
            return false;
        }
        ++i;
        out.clear();
        while (i < src.size()) {
            const char c = src[i++];
            if (c == '"') return true;
            if (c == '\\') {
                if (i >= src.size()) {
                    if (err) *err = "Unterminated string escape";
                    return false;
                }
                const char e = src[i++];
                if (e == '"' || e == '\\' || e == '/') out.push_back(e);
                else if (e == 'n') out.push_back('\n');
                else if (e == 'r') out.push_back('\r');
                else if (e == 't') out.push_back('\t');
                else out.push_back(e);
            } else {
                out.push_back(c);
            }
        }
        if (err) *err = "Unterminated string in creature JSON";
        return false;
    }

    bool parse_val(JVal& out, std::string* err, int depth = 0) {
        if (depth > 32) {
            if (err) *err = "Creature JSON nesting too deep";
            return false;
        }
        skip_ws();
        if (i >= src.size()) {
            if (err) *err = "Unexpected EOF in creature JSON";
            return false;
        }
        const char c = src[i];
        if (c == '"') {
            out.type = JVal::Type::Str;
            return parse_string(out.s, err);
        }
        if (c == '{') {
            out.type = JVal::Type::Obj;
            ++i;
            skip_ws();
            if (i < src.size() && src[i] == '}') { ++i; return true; }
            while (i < src.size()) {
                std::string k;
                if (!parse_string(k, err)) return false;
                skip_ws();
                if (i >= src.size() || src[i] != ':') {
                    if (err) *err = "Expected ':' after object key";
                    return false;
                }
                ++i;
                JVal v;
                if (!parse_val(v, err, depth + 1)) return false;
                out.obj.emplace_back(std::move(k), std::move(v));
                skip_ws();
                if (i < src.size() && src[i] == ',') { ++i; skip_ws(); }
                if (i < src.size() && src[i] == '}') { ++i; return true; }
            }
            if (err) *err = "Expected '}' in object";
            return false;
        }
        if (c == '[') {
            out.type = JVal::Type::Arr;
            ++i;
            skip_ws();
            if (i < src.size() && src[i] == ']') { ++i; return true; }
            while (i < src.size()) {
                JVal v;
                if (!parse_val(v, err, depth + 1)) return false;
                out.arr.push_back(std::move(v));
                skip_ws();
                if (i < src.size() && src[i] == ',') { ++i; skip_ws(); }
                if (i < src.size() && src[i] == ']') { ++i; return true; }
            }
            if (err) *err = "Expected ']' in array";
            return false;
        }
        if (src.substr(i).starts_with("null")) { i += 4; out.type = JVal::Type::Null; return true; }
        if (src.substr(i).starts_with("true")) { i += 4; out.type = JVal::Type::Bool; out.b = true; return true; }
        if (src.substr(i).starts_with("false")) { i += 5; out.type = JVal::Type::Bool; out.b = false; return true; }

        const size_t start = i;
        while (i < src.size() && (std::isdigit(static_cast<unsigned char>(src[i])) ||
               src[i] == '-' || src[i] == '+' || src[i] == '.' || src[i] == 'e' || src[i] == 'E')) {
            ++i;
        }
        if (i == start) {
            if (err) *err = "Unexpected token in creature JSON";
            return false;
        }
        std::string tmp(src.substr(start, i - start));
        char* endp = nullptr;
        const double dv = std::strtod(tmp.c_str(), &endp);
        if (endp == tmp.c_str() || !std::isfinite(dv)) {
            if (err) *err = "Invalid number in creature JSON";
            return false;
        }
        out.type = JVal::Type::Num;
        out.num = dv;
        return true;
    }
};

bool icontains(std::string_view hay, std::string_view needle) {
    auto it = std::search(hay.begin(), hay.end(), needle.begin(), needle.end(),
                          [](char a, char b) {
                              return std::tolower(static_cast<unsigned char>(a)) ==
                                     std::tolower(static_cast<unsigned char>(b));
                          });
    return it != hay.end();
}

} // namespace

std::array<double, 3> RigTransformTable::apply_point(const std::string& bone_id,
                                                     const std::array<double, 3>& world_rest_mm) const noexcept {
    const auto* d = find(bone_id);
    if (!d) return world_rest_mm;
    const Vec3d rel{
        world_rest_mm[0] - d->j_rest[0],
        world_rest_mm[1] - d->j_rest[1],
        world_rest_mm[2] - d->j_rest[2],
    };
    const Vec3d rot = mat3_mul_vec(d->r_pose, rel);
    return {
        d->j_pose[0] + rot[0],
        d->j_pose[1] + rot[1],
        d->j_pose[2] + rot[2],
    };
}

std::array<std::array<double, 3>, 3> RigTransformTable::apply_rot_col_major(
    const std::string& bone_id,
    const std::array<std::array<double, 3>, 3>& rest_cols) const noexcept {
    const auto* d = find(bone_id);
    if (!d) return rest_cols;
    return mat3_mul(d->r_pose, rest_cols);
}

bool validate_creature_spec(const CreatureSpec& spec, std::string* out_error) {
    if (spec.format != "pose-lab-ragdoll" || spec.version != 1 ||
        spec.nodes.size() < 2u || spec.nodes.size() > 96u) {
        if (out_error) *out_error = "Invalid creature spec: expected format='pose-lab-ragdoll', v1, 2..96 nodes";
        return false;
    }
    std::unordered_set<std::string> ids;
    size_t bodies = 0;
    for (const auto& n : spec.nodes) {
        if (!valid_node_id(n.id) || !ids.insert(n.id).second) {
            if (out_error) *out_error = "Invalid or duplicate creature node id: " + n.id;
            return false;
        }
        if (n.parent.empty()) {
            if (n.id != "pelvis") {
                if (out_error) *out_error = "Root node must have id 'pelvis'";
                return false;
            }
        } else if (!ids.contains(n.parent)) {
            if (out_error) *out_error = "Parent must precede child for node: " + n.id;
            return false;
        }
        for (float v : n.p) {
            if (!std::isfinite(v) || std::abs(v) > 6.0f) {
                if (out_error) *out_error = "Node position out of bounds [-6, 6]: " + n.id;
                return false;
            }
        }
        if (!std::isfinite(n.r) || n.r < 0.004f || n.r > 0.8f) {
            if (out_error) *out_error = "Invalid node radius: " + n.id;
            return false;
        }
        if (n.body) ++bodies;
    }
    if (bodies > 64u) {
        if (out_error) *out_error = "Creature exceeds 64 body segments limit";
        return false;
    }
    return true;
}

CreatureSpec normalize_creature_spec(const CreatureSpec& input) {
    CreatureSpec out = input;
    out.format = "pose-lab-ragdoll";
    out.version = 1;
    if (out.name.empty()) out.name = "Creature";
    out.mm_scale = std::clamp(out.mm_scale > 0.0f ? out.mm_scale : 75.0f, 5.0f, 400.0f);
    out.blend_mm = std::clamp(out.blend_mm, 0.0f, 32.0f);

    std::unordered_map<std::string, const CreatureNode*> by_id;
    for (const auto& n : input.nodes) {
        if (!n.id.empty()) by_id[n.id] = &n;
    }
    std::vector<const CreatureNode*> ordered;
    std::unordered_set<std::string> visited;
    auto visit = [&](auto& self, const CreatureNode* n, int depth) -> void {
        if (!n || visited.contains(n->id) || depth > 80) return;
        visited.insert(n->id);
        if (!n->parent.empty()) {
            const auto pit = by_id.find(n->parent);
            if (pit != by_id.end()) self(self, pit->second, depth + 1);
        }
        ordered.push_back(n);
    };
    for (const auto& n : input.nodes) {
        visit(visit, &n, 0);
    }

    out.nodes.clear();
    out.nodes.reserve(ordered.size());
    for (const auto* src : ordered) {
        CreatureNode d = *src;
        if (d.id == "pelvis") {
            d.parent.clear();
            d.body = true;
        }
        d.r = std::clamp(d.r, 0.004f, 0.8f);
        d.sx = std::clamp(d.sx, 0.15f, 4.0f);
        d.sz = std::clamp(d.sz, 0.15f, 4.0f);
        if (d.hinge_axis != 'x' && d.hinge_axis != 'z') d.hinge_axis = 'x';
        for (float& pv : d.p) pv = round4(pv);
        out.nodes.push_back(std::move(d));
    }
    return out;
}

CreatureSpec make_creature_template(CreatureTemplate tmpl) {
    switch (tmpl) {
    case CreatureTemplate::Gibbon:
        return make_quadruped("MechGibbon", 0.85f, 0.62f, 1.8f, 0.02f, 0.16f, 0.26f, 0.06f, 0.35f, 3, 0.85f, 0.12f);
    case CreatureTemplate::Human:
        return make_biped("Human");
    case CreatureTemplate::Quadruped:
        return make_quadruped("Quadruped", 0.75f, 0.45f, 1.0f, 0.25f, 0.25f, 0.25f, 0.0f, 0.6f, 4, 1.0f, 0.0f);
    case CreatureTemplate::Spider:
        return make_spider();
    case CreatureTemplate::Octopus:
        return make_octopus();
    case CreatureTemplate::Snake:
        return make_snake();
    default:
        return make_creature_template(CreatureTemplate::Gibbon);
    }
}

bool template_from_name(std::string_view name, CreatureTemplate* out_tmpl) {
    if (!out_tmpl) return false;
    if (icontains(name, "gibbon") || icontains(name, "mech")) { *out_tmpl = CreatureTemplate::Gibbon; return true; }
    if (icontains(name, "human") || icontains(name, "biped")) { *out_tmpl = CreatureTemplate::Human; return true; }
    if (icontains(name, "quadruped") || icontains(name, "beast")) { *out_tmpl = CreatureTemplate::Quadruped; return true; }
    if (icontains(name, "spider")) { *out_tmpl = CreatureTemplate::Spider; return true; }
    if (icontains(name, "octopus")) { *out_tmpl = CreatureTemplate::Octopus; return true; }
    if (icontains(name, "snake")) { *out_tmpl = CreatureTemplate::Snake; return true; }
    return false;
}

void scale_spec(CreatureSpec& spec, float factor) {
    for (auto& n : spec.nodes) {
        for (float& pv : n.p) pv = round4(pv * factor);
        n.r = std::clamp(round4(n.r * factor), 0.004f, 0.8f);
    }
}

void stretch_branch(CreatureSpec& spec, std::string_view root_id, float factor) {
    const CreatureNode* start = find_node_const(spec, std::string(root_id));
    if (!start) return;
    std::array<float, 3> base = start->p;
    if (!start->parent.empty()) {
        if (const auto* par = find_node_const(spec, start->parent)) base = par->p;
    }
    for (const auto& nid : collect_descendants(spec, root_id)) {
        for (auto& n : spec.nodes) {
            if (n.id == nid) {
                for (int a = 0; a < 3; ++a) {
                    n.p[a] = round4((n.p[a] - base[a]) * factor + base[a]);
                }
            }
        }
    }
}

void ground_spec(CreatureSpec& spec) {
    if (spec.nodes.empty()) return;
    float low = 1e9f;
    for (const auto& n : spec.nodes) low = std::min(low, n.p[1] - n.r);
    if (std::abs(low) > 1e-4f) {
        for (auto& n : spec.nodes) n.p[1] = round4(n.p[1] - low);
    }
}

void symmetrize_spec(CreatureSpec& spec, char from_side) {
    const char from = (from_side == 'R' || from_side == 'r') ? 'R' : 'L';
    const char to = (from == 'L') ? 'R' : 'L';
    auto has_source = [&](std::string_view base) {
        for (const auto& n : spec.nodes) {
            if (n.id.size() == base.size() + 1 && n.id.compare(0, base.size(), base) == 0 && n.id.back() == from) {
                return true;
            }
        }
        return false;
    };
    spec.nodes.erase(
        std::remove_if(spec.nodes.begin(), spec.nodes.end(), [&](const CreatureNode& n) {
            return !n.id.empty() && n.id.back() == to &&
                   has_source(std::string_view(n.id).substr(0, n.id.size() - 1));
        }),
        spec.nodes.end());
    std::vector<CreatureNode> copies;
    for (const auto& n : spec.nodes) {
        if (n.id.empty() || n.id.back() != from) continue;
        CreatureNode tw = n;
        tw.id.back() = to;
        tw.p[0] = -tw.p[0];
        if (!tw.parent.empty() && tw.parent.back() == from) tw.parent.back() = to;
        copies.push_back(std::move(tw));
    }
    spec.nodes.insert(spec.nodes.end(), copies.begin(), copies.end());
    spec = normalize_creature_spec(spec);
}

CreatureSpec spec_from_description(std::string_view prompt, std::vector<std::string>* out_notes) {
    CreatureTemplate tmpl = CreatureTemplate::Quadruped;
    std::string base_name = "Quadruped";
    if (icontains(prompt, "gibbon") || icontains(prompt, "гиббон") || icontains(prompt, "мех")) {
        tmpl = CreatureTemplate::Gibbon;
        base_name = "MechGibbon";
    } else if (icontains(prompt, "spider") || icontains(prompt, "паук")) {
        tmpl = CreatureTemplate::Spider;
        base_name = "Spider";
    } else if (icontains(prompt, "octopus") || icontains(prompt, "спрут")) {
        tmpl = CreatureTemplate::Octopus;
        base_name = "Octopus";
    } else if (icontains(prompt, "snake") || icontains(prompt, "зме")) {
        tmpl = CreatureTemplate::Snake;
        base_name = "Snake";
    } else if (icontains(prompt, "human") || icontains(prompt, "человек") || icontains(prompt, "робот") || icontains(prompt, "robot")) {
        tmpl = CreatureTemplate::Human;
        base_name = "Human";
    }
    CreatureSpec spec = make_creature_template(tmpl);
    if (out_notes) out_notes->push_back(base_name);

    if (icontains(prompt, "huge") || icontains(prompt, "огром") || icontains(prompt, "гигант")) {
        scale_spec(spec, 1.3f);
        if (out_notes) out_notes->push_back("huge");
    }
    if (icontains(prompt, "small") || icontains(prompt, "tiny") || icontains(prompt, "маленьк")) {
        scale_spec(spec, 0.72f);
        if (out_notes) out_notes->push_back("small");
    }
    if (icontains(prompt, "bulky") || icontains(prompt, "толст") || icontains(prompt, "массив")) {
        for (auto& n : spec.nodes) n.r = std::clamp(round4(n.r * 1.22f), 0.004f, 0.8f);
        if (out_notes) out_notes->push_back("bulky");
    }
    if (icontains(prompt, "horn") || icontains(prompt, "рог")) {
        add_horns(spec);
        if (out_notes) out_notes->push_back("horns");
    }
    if (icontains(prompt, "ear") || icontains(prompt, "уш")) {
        add_ears(spec);
        if (out_notes) out_notes->push_back("ears");
    }
    if (icontains(prompt, "long arm") || icontains(prompt, "длин") ) {
        for (const char* bid : {"frontUpperL", "frontUpperR", "upperArmL", "upperArmR"}) {
            stretch_branch(spec, bid, 1.3f);
        }
        if (out_notes) out_notes->push_back("long_arms");
    }
    return normalize_creature_spec(spec);
}

void apply_pose_preset(CreatureSpec& spec, std::string_view preset_name) {
    spec.pose.clear();
    if (preset_name == "gibbon") {
        spec.pose["chest"] = {{1.0f, 0.0f, 0.0f}, 28.0f};
        spec.pose["neck"] = {{1.0f, 0.0f, 0.0f}, -14.0f};
        spec.pose["head"] = {{1.0f, 0.0f, 0.0f}, -8.0f};
        spec.pose["frontUpperL"] = {{1.0f, 0.0f, 0.0f}, -28.0f};
        spec.pose["frontUpperR"] = {{1.0f, 0.0f, 0.0f}, -28.0f};
        spec.pose["frontLowerL"] = {{1.0f, 0.0f, 0.0f}, 12.0f};
        spec.pose["frontLowerR"] = {{1.0f, 0.0f, 0.0f}, 12.0f};
        spec.pose["backUpperL"] = {{1.0f, 0.0f, 0.0f}, 12.0f};
        spec.pose["backUpperR"] = {{1.0f, 0.0f, 0.0f}, 12.0f};
    } else if (preset_name == "reach") {
        spec.pose["chest"] = {{1.0f, 0.0f, 0.0f}, 14.0f};
        spec.pose["frontUpperL"] = {{1.0f, 0.0f, 0.0f}, -38.0f};
        spec.pose["frontUpperR"] = {{1.0f, 0.0f, 0.0f}, -38.0f};
        spec.pose["frontLowerL"] = {{1.0f, 0.0f, 0.0f}, 8.0f};
        spec.pose["frontLowerR"] = {{1.0f, 0.0f, 0.0f}, 8.0f};
    }
}

void apply_proportion(CreatureSpec& spec, std::string_view prop_name, float factor) {
    const float k = std::clamp(factor, 0.4f, 2.5f);
    if (prop_name == "height") {
        scale_spec(spec, k);
    } else if (prop_name == "thick") {
        for (auto& n : spec.nodes) n.r = std::clamp(round4(n.r * k), 0.004f, 0.8f);
    } else if (prop_name == "width") {
        for (auto& n : spec.nodes) n.p[0] = round4(n.p[0] * k);
    } else if (prop_name == "head") {
        for (const auto& nid : collect_descendants(spec, "head")) {
            for (auto& n : spec.nodes) {
                if (n.id == nid) n.r = std::clamp(round4(n.r * k), 0.004f, 0.8f);
            }
        }
        stretch_branch(spec, "head", k);
    } else if (prop_name == "arms") {
        for (const char* bid : {"frontUpperL", "frontUpperR", "upperArmL", "upperArmR"}) {
            stretch_branch(spec, bid, k);
        }
    } else if (prop_name == "legs") {
        for (const char* bid : {"backUpperL", "backUpperR", "thighL", "thighR"}) {
            stretch_branch(spec, bid, k);
        }
    }
}

RigTransformTable compute_rig_deltas(const CreatureSpec& spec) {
    RigTransformTable out;
    const double s = static_cast<double>(spec.mm_scale > 0.0f ? spec.mm_scale : 75.0f);
    struct SolvedNode {
        Vec3d p_rest;
        Vec3d p_pose;
        Mat3d r_pose;
    };
    std::unordered_map<std::string, SolvedNode> solved;
    solved.reserve(spec.nodes.size());

    for (const auto& n : spec.nodes) {
        const Vec3d p_rest{double(n.p[0]) * s, double(n.p[1]) * s, double(n.p[2]) * s};
        Mat3d r_parent{{{1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}}};
        Vec3d j_rest = p_rest;
        Vec3d j_pose = p_rest;

        if (!n.parent.empty()) {
            const auto pit = solved.find(n.parent);
            if (pit != solved.end()) {
                r_parent = pit->second.r_pose;
                j_rest = pit->second.p_rest;
                j_pose = pit->second.p_pose;
            }
        }

        float deg = 0.0f;
        std::array<float, 3> axis{1.0f, 0.0f, 0.0f};
        const auto p_it = spec.pose.find(n.id);
        if (p_it != spec.pose.end()) {
            axis = p_it->second.axis;
            if (n.joint == CreatureJoint::Hinge) {
                deg = std::clamp(p_it->second.degrees, n.hinge_min, n.hinge_max);
            } else {
                const float lim = std::max(1.0f, n.limit);
                deg = std::clamp(p_it->second.degrees, -lim, lim);
            }
        }

        const Mat3d r_loc = mat3_axis_angle(axis, deg);
        const Mat3d r_world = mat3_mul(r_parent, r_loc);
        const Vec3d rel{p_rest[0] - j_rest[0], p_rest[1] - j_rest[1], p_rest[2] - j_rest[2]};
        const Vec3d off = mat3_mul_vec(r_world, rel);
        const Vec3d p_pose{j_pose[0] + off[0], j_pose[1] + off[1], j_pose[2] + off[2]};

        solved.emplace(n.id, SolvedNode{p_rest, p_pose, r_world});
        out.insert(n.id, BoneDeltaXform{j_rest, j_pose, r_world});
    }
    return out;
}

bool parse_creature_json(std::string_view json_text, CreatureSpec* out_spec, std::string* out_error) {
    if (!out_spec) return false;
    JParser parser{json_text, 0};
    JVal root;
    if (!parser.parse_val(root, out_error) || root.type != JVal::Type::Obj) {
        if (out_error && out_error->empty()) *out_error = "Creature JSON root must be an object";
        return false;
    }
    CreatureSpec spec{};
    if (const auto* f = root.find("format"); f && f->type == JVal::Type::Str) spec.format = f->s;
    if (const auto* v = root.find("version"); v && v->type == JVal::Type::Num) spec.version = static_cast<int>(v->num);
    if (const auto* nm = root.find("name"); nm && nm->type == JVal::Type::Str) spec.name = nm->s;
    if (const auto* sc = root.find("mm_scale"); sc && sc->type == JVal::Type::Num) spec.mm_scale = static_cast<float>(sc->num);
    if (const auto* bl = root.find("blend_mm"); bl && bl->type == JVal::Type::Num) spec.blend_mm = static_cast<float>(bl->num);

    const auto* nodes_v = root.find("nodes");
    if (!nodes_v || nodes_v->type != JVal::Type::Arr) {
        if (out_error) *out_error = "Creature JSON missing 'nodes' array";
        return false;
    }
    for (const auto& nv : nodes_v->arr) {
        if (nv.type != JVal::Type::Obj) continue;
        CreatureNode cn{};
        if (const auto* x = nv.find("id"); x && x->type == JVal::Type::Str) cn.id = x->s;
        if (const auto* x = nv.find("parent"); x && x->type == JVal::Type::Str) cn.parent = x->s;
        if (const auto* x = nv.find("label"); x && x->type == JVal::Type::Str) cn.label = x->s;
        if (const auto* x = nv.find("group"); x && x->type == JVal::Type::Str) cn.group = x->s;
        if (const auto* x = nv.find("color"); x && x->type == JVal::Type::Str) cn.color = x->s;
        if (const auto* x = nv.find("p"); x && x->type == JVal::Type::Arr && x->arr.size() >= 3u) {
            for (size_t a = 0; a < 3u; ++a) {
                if (x->arr[a].type == JVal::Type::Num) cn.p[a] = static_cast<float>(x->arr[a].num);
            }
        }
        if (const auto* x = nv.find("r"); x && x->type == JVal::Type::Num) cn.r = static_cast<float>(x->num);
        if (const auto* x = nv.find("sx"); x && x->type == JVal::Type::Num) cn.sx = static_cast<float>(x->num);
        if (const auto* x = nv.find("sz"); x && x->type == JVal::Type::Num) cn.sz = static_cast<float>(x->num);
        if (const auto* x = nv.find("limit"); x && x->type == JVal::Type::Num) cn.limit = static_cast<float>(x->num);
        if (const auto* x = nv.find("hingeMin"); x && x->type == JVal::Type::Num) cn.hinge_min = static_cast<float>(x->num);
        if (const auto* x = nv.find("hingeMax"); x && x->type == JVal::Type::Num) cn.hinge_max = static_cast<float>(x->num);
        if (const auto* x = nv.find("hingeAxis"); x && x->type == JVal::Type::Str && !x->s.empty()) cn.hinge_axis = x->s[0];
        if (const auto* x = nv.find("body"); x && x->type == JVal::Type::Bool) cn.body = x->b;
        if (const auto* x = nv.find("shape"); x && x->type == JVal::Type::Str) {
            if (x->s == "box") cn.shape = CreatureShape::Box;
            else if (x->s == "sphere") cn.shape = CreatureShape::Sphere;
            else cn.shape = CreatureShape::Capsule;
        }
        if (const auto* x = nv.find("joint"); x && x->type == JVal::Type::Str) {
            if (x->s == "hinge") cn.joint = CreatureJoint::Hinge;
            else if (x->s == "stiff") cn.joint = CreatureJoint::Stiff;
            else cn.joint = CreatureJoint::Ball;
        }
        spec.nodes.push_back(std::move(cn));
    }

    if (const auto* pv = root.find("pose"); pv && pv->type == JVal::Type::Obj) {
        for (const auto& [bk, bv] : pv->obj) {
            if (bv.type != JVal::Type::Obj) continue;
            BonePose bp{};
            if (const auto* ax = bv.find("axis"); ax && ax->type == JVal::Type::Arr && ax->arr.size() >= 3u) {
                for (size_t a = 0; a < 3u; ++a) {
                    if (ax->arr[a].type == JVal::Type::Num) bp.axis[a] = static_cast<float>(ax->arr[a].num);
                }
            }
            if (const auto* dg = bv.find("degrees"); dg && dg->type == JVal::Type::Num) {
                bp.degrees = static_cast<float>(dg->num);
            }
            spec.pose[bk] = bp;
        }
    }

    spec = normalize_creature_spec(spec);
    if (!validate_creature_spec(spec, out_error)) return false;
    *out_spec = std::move(spec);
    return true;
}

std::string serialize_creature_json(const CreatureSpec& spec) {
    auto shape_str = [](CreatureShape s) {
        if (s == CreatureShape::Box) return "box";
        if (s == CreatureShape::Sphere) return "sphere";
        return "capsule";
    };
    auto joint_str = [](CreatureJoint j) {
        if (j == CreatureJoint::Hinge) return "hinge";
        if (j == CreatureJoint::Stiff) return "stiff";
        return "ball";
    };

    std::string out = "{\n";
    out += "  \"format\": \"" + json_escape(spec.format) + "\",\n";
    out += "  \"version\": " + std::to_string(spec.version) + ",\n";
    out += "  \"name\": \"" + json_escape(spec.name) + "\",\n";
    out += "  \"mm_scale\": " + fmt_f(spec.mm_scale) + ",\n";
    out += "  \"blend_mm\": " + fmt_f(spec.blend_mm) + ",\n";
    out += "  \"nodes\": [\n";
    for (size_t i = 0; i < spec.nodes.size(); ++i) {
        const auto& n = spec.nodes[i];
        out += "    {\"id\": \"" + json_escape(n.id) + "\", \"parent\": ";
        if (n.parent.empty()) out += "null";
        else out += "\"" + json_escape(n.parent) + "\"";
        out += ", \"p\": [" + fmt_f(n.p[0]) + ", " + fmt_f(n.p[1]) + ", " + fmt_f(n.p[2]) + "]";
        out += ", \"r\": " + fmt_f(n.r);
        out += ", \"shape\": \"" + std::string(shape_str(n.shape)) + "\"";
        out += ", \"body\": " + std::string(n.body ? "true" : "false");
        out += ", \"joint\": \"" + std::string(joint_str(n.joint)) + "\"";
        out += ", \"limit\": " + fmt_f(n.limit);
        out += ", \"hingeAxis\": \"" + std::string(1, n.hinge_axis) + "\"";
        out += ", \"hingeMin\": " + fmt_f(n.hinge_min) + ", \"hingeMax\": " + fmt_f(n.hinge_max);
        out += ", \"sx\": " + fmt_f(n.sx) + ", \"sz\": " + fmt_f(n.sz);
        if (!n.label.empty()) out += ", \"label\": \"" + json_escape(n.label) + "\"";
        if (!n.group.empty()) out += ", \"group\": \"" + json_escape(n.group) + "\"";
        if (!n.color.empty()) out += ", \"color\": \"" + json_escape(n.color) + "\"";
        out += "}";
        out += (i + 1 < spec.nodes.size()) ? ",\n" : "\n";
    }
    out += "  ],\n  \"pose\": {";
    size_t pi = 0;
    for (const auto& [bk, bp] : spec.pose) {
        if (pi++ > 0) out += ", ";
        out += "\"" + json_escape(bk) + "\": {\"axis\": [" + fmt_f(bp.axis[0]) + ", " +
               fmt_f(bp.axis[1]) + ", " + fmt_f(bp.axis[2]) + "], \"degrees\": " + fmt_f(bp.degrees) + "}";
    }
    out += "}\n}\n";
    return out;
}

void build_creature_into_document(doc::SceneDocument& doc, const CreatureSpec& raw_spec) {
    const CreatureSpec spec = normalize_creature_spec(raw_spec);
    doc = doc::SceneDocument{};
    doc.meta_version = "730";
    doc.z_up_coords = false; // Y-up matching pose-lab-ragdoll & Engine
    doc.has_rig = true;
    doc.rig = spec;

    // Studio creature PBR materials: 0=Torso Armor, 1=Limbs/Head, 2=Visor Glow
    doc::MaterialDef m0{}; m0.rough = 0.36f; m0.metal = 0.22f; m0.ior = 1.48f;
    doc::MaterialDef m1{}; m1.rough = 0.28f; m1.metal = 0.38f; m1.ior = 1.55f;
    doc::MaterialDef m2{}; m2.rough = 0.16f; m2.metal = 0.05f; m2.emit = 0.35f;
    doc.materials = {m0, m1, m2};

    doc::GroupDef grp{};
    grp.id = doc.allocate_id();
    grp.cid = 0u;
    grp.name = spec.name.empty() ? "Creature" : spec.name;

    std::unordered_map<std::string, const CreatureNode*> by_id;
    for (const auto& n : spec.nodes) by_id[n.id] = &n;
    auto find_parent_body = [&](const CreatureNode& n) -> const CreatureNode* {
        std::string cur = n.parent;
        int guard = 0;
        while (!cur.empty() && guard++ < 80) {
            const auto it = by_id.find(cur);
            if (it == by_id.end()) break;
            if (it->second->body) return it->second;
            cur = it->second->parent;
        }
        return nullptr;
    };

    const float sc = spec.mm_scale;
    const float blend_k = spec.blend_mm;

    for (const auto& n : spec.nodes) {
        if (!n.body) continue;
        const CreatureNode* par = find_parent_body(n);
        std::array<uint8_t, 3> col = group_default_color(n.group);
        if (!n.color.empty()) parse_hex_color(n.color, col);

        auto make_op = [&](const std::string& type_name, const std::string& nm) {
            doc::CsgOpNode op{};
            op.id = doc.allocate_id();
            op.type = type_name;
            op.name = nm;
            op.bone_id = n.id;
            op.has_rgb = true;
            op.rgb = col;
            if (blend_k > 1e-4f) {
                op.blend = blend_k;
                op.has_blend = true;
            }
            return op;
        };

        const float r_b = std::max(0.5f, n.r * sc);
        if (n.shape == CreatureShape::Sphere || !par) {
            auto op = make_op("sphere", n.label.empty() ? n.id : n.label);
            op.transform.t = {n.p[0] * sc, n.p[1] * sc, n.p[2] * sc};
            op.transform.s = {r_b * n.sx, r_b, r_b * n.sz};
            grp.ops.push_back(std::move(op));
            continue;
        }

        const Vec3d a{double(par->p[0]) * sc, double(par->p[1]) * sc, double(par->p[2]) * sc};
        const Vec3d b{double(n.p[0]) * sc, double(n.p[1]) * sc, double(n.p[2]) * sc};
        const Vec3d dir{b[0] - a[0], b[1] - a[1], b[2] - a[2]};
        const double len = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
        const float r_a = std::max(0.5f, par->r * sc);
        const auto basis = mat3_from_y_direction(dir);

        if (n.shape == CreatureShape::Box) {
            if (len > 3.2 * double(r_b)) {
                auto spine = make_op("capsule", (n.label.empty() ? n.id : n.label) + "Spine");
                spine.transform.t = {
                    static_cast<float>(0.5 * (a[0] + b[0])),
                    static_cast<float>(0.5 * (a[1] + b[1])),
                    static_cast<float>(0.5 * (a[2] + b[2])),
                };
                spine.transform.r = basis;
                const float r_sp = std::min(r_a, r_b);
                spine.transform.s = {r_sp, static_cast<float>(0.5 * len) + r_sp, r_sp};
                grp.ops.push_back(std::move(spine));

                auto endb = make_op("cube", n.label.empty() ? n.id : n.label);
                endb.transform.t = {static_cast<float>(b[0]), static_cast<float>(b[1]), static_cast<float>(b[2])};
                endb.transform.s = {r_b * n.sx, r_b, r_b * n.sz};
                endb.round_pct = 0.30f;
                endb.has_round_pct = true;
                grp.ops.push_back(std::move(endb));
            } else {
                auto bx = make_op("cube", n.label.empty() ? n.id : n.label);
                bx.transform.t = {
                    static_cast<float>(0.5 * (a[0] + b[0])),
                    static_cast<float>(0.5 * (a[1] + b[1])),
                    static_cast<float>(0.5 * (a[2] + b[2])),
                };
                bx.transform.r = basis;
                bx.transform.s = {r_b * n.sx, static_cast<float>(0.5 * (len + double(r_b) + double(r_a))), r_b * n.sz};
                bx.round_pct = 0.25f;
                bx.has_round_pct = true;
                grp.ops.push_back(std::move(bx));
            }

            if (n.id == "head") {
                // Emissive mech visor bar attached to head bone
                auto visor = make_op("cube", "Visor");
                visor.transform.t = {static_cast<float>(b[0]), static_cast<float>(b[1]) + r_b * 0.10f, static_cast<float>(b[2]) + r_b * n.sz * 0.85f};
                visor.transform.s = {r_b * n.sx * 0.72f, r_b * 0.28f, r_b * 0.25f};
                visor.round_pct = 0.4f;
                visor.has_round_pct = true;
                visor.rgb = {72u, 200u, 255u};
                visor.extra_fields.push_back({"mtl", "1", false});
                grp.ops.push_back(std::move(visor));
            }
            continue;
        }

        auto cap = make_op("capsule", n.label.empty() ? n.id : n.label);
        cap.transform.t = {
            static_cast<float>(0.5 * (a[0] + b[0])),
            static_cast<float>(0.5 * (a[1] + b[1])),
            static_cast<float>(0.5 * (a[2] + b[2])),
        };
        cap.transform.r = basis;
        cap.transform.s = {r_b, static_cast<float>(0.5 * len) + r_b, r_b};
        grp.ops.push_back(std::move(cap));
    }

    doc.groups.push_back(std::move(grp));

    doc::ObjectNode obj{};
    obj.id = doc.allocate_id();
    obj.cid = 0u;
    obj.name = spec.name.empty() ? "Creature" : spec.name;
    obj.res = 64u;
    obj.mid = 0u;
    obj.mid2 = 2u;
    doc.objects.push_back(std::move(obj));
}

} // namespace sdf_studio::rig
