#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace sdf_studio::doc {
struct SceneDocument;
}

namespace sdf_studio::rig {

enum class CreatureShape : uint8_t {
    Capsule = 0,
    Box = 1,
    Sphere = 2,
};

enum class CreatureJoint : uint8_t {
    Ball = 0,
    Hinge = 1,
    Stiff = 2,
};

enum class CreatureTemplate : uint8_t {
    Gibbon = 0,
    Human = 1,
    Quadruped = 2,
    Spider = 3,
    Octopus = 4,
    Snake = 5,
};

struct CreatureNode {
    std::string id;
    std::string parent; // empty for root ('pelvis')
    std::string label;
    std::string group = "body";
    std::array<float, 3> p{0.0f, 0.0f, 0.0f}; // pose-lab-ragdoll coordinates (m, Y-up)
    float r = 0.05f;
    CreatureShape shape = CreatureShape::Capsule;
    bool body = true;
    CreatureJoint joint = CreatureJoint::Ball;
    float limit = 60.0f;
    char hinge_axis = 'x';
    float hinge_min = -90.0f;
    float hinge_max = 90.0f;
    float sx = 1.0f;
    float sz = 1.0f;
    std::string color; // optional #rrggbb hex
};

struct BonePose {
    std::array<float, 3> axis{1.0f, 0.0f, 0.0f};
    float degrees = 0.0f;
};

struct CreatureSpec {
    std::string format = "pose-lab-ragdoll";
    int version = 1;
    std::string name = "MechGibbon";
    float mm_scale = 75.0f;
    float blend_mm = 3.2f;
    std::vector<CreatureNode> nodes;
    std::map<std::string, BonePose> pose;
};

struct BoneDeltaXform {
    std::array<double, 3> j_rest{0.0, 0.0, 0.0};
    std::array<double, 3> j_pose{0.0, 0.0, 0.0};
    // Column-major 3x3 rotation matrix R_pose (world_posed = j_pose + R_pose * (world_rest - j_rest))
    std::array<std::array<double, 3>, 3> r_pose{{
        {1.0, 0.0, 0.0},
        {0.0, 1.0, 0.0},
        {0.0, 0.0, 1.0},
    }};
};

class RigTransformTable {
public:
    bool empty() const noexcept { return map_.empty(); }
    void insert(std::string id, const BoneDeltaXform& xf) { map_.emplace(std::move(id), xf); }
    const BoneDeltaXform* find(const std::string& bone_id) const noexcept {
        if (bone_id.empty()) return nullptr;
        const auto it = map_.find(bone_id);
        return (it != map_.end()) ? &it->second : nullptr;
    }

    std::array<double, 3> apply_point(const std::string& bone_id,
                                      const std::array<double, 3>& world_rest_mm) const noexcept;
    std::array<std::array<double, 3>, 3> apply_rot_col_major(
        const std::string& bone_id,
        const std::array<std::array<double, 3>, 3>& rest_cols) const noexcept;

private:
    std::map<std::string, BoneDeltaXform> map_;
};

bool validate_creature_spec(const CreatureSpec& spec, std::string* out_error = nullptr);
CreatureSpec normalize_creature_spec(const CreatureSpec& input);

CreatureSpec make_creature_template(CreatureTemplate tmpl);
bool template_from_name(std::string_view name, CreatureTemplate* out_tmpl);
CreatureSpec spec_from_description(std::string_view prompt, std::vector<std::string>* out_notes = nullptr);

void apply_pose_preset(CreatureSpec& spec, std::string_view preset_name);
void apply_proportion(CreatureSpec& spec, std::string_view prop_name, float factor);
void symmetrize_spec(CreatureSpec& spec, char from_side = 'L');
void scale_spec(CreatureSpec& spec, float factor);
void stretch_branch(CreatureSpec& spec, std::string_view root_id, float factor);
void ground_spec(CreatureSpec& spec);

RigTransformTable compute_rig_deltas(const CreatureSpec& spec);

bool parse_creature_json(std::string_view json_text, CreatureSpec* out_spec, std::string* out_error = nullptr);
std::string serialize_creature_json(const CreatureSpec& spec);

// Строит неразрушающий CSG-документ из графа `spec` с привязкой `op.bone_id` (z_up_coords=false, Y-up).
void build_creature_into_document(doc::SceneDocument& doc, const CreatureSpec& spec);

} // namespace sdf_studio::rig
