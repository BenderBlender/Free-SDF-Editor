#pragma once

#include "../doc/document_compiler.h"
#include "../doc/scene_document.h"
#include "agent_json.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace sdf_studio::agent {

struct SurfaceProbeQuery {
    enum class Kind : uint8_t { Ray = 0, ClosestPoint = 1, SdfEval = 2 };
    Kind kind = Kind::Ray;
    std::array<float, 3> origin_yup{0.0f, 0.0f, 0.0f};
    std::array<float, 3> dir_yup{0.0f, 0.0f, -1.0f};
    std::array<float, 3> point_yup{0.0f, 0.0f, 0.0f};
    float max_dist_mm = 8000.0f;
    std::vector<uint32_t> exclude_object_ids;
    uint32_t exclude_op_id = 0u;
};

struct SurfaceProbeHit {
    bool hit = false;
    float distance_mm = 0.0f;
    float signed_distance_mm = 0.0f;
    std::array<float, 3> point_yup{0.0f, 0.0f, 0.0f};
    std::array<float, 3> normal_yup{0.0f, 1.0f, 0.0f};
    uint32_t object_id = 0u;
    uint32_t op_id = 0u;
    uint32_t array_index = 0u;
    uint8_t mirror_copy_mask = 0u;
    std::string object_name;
};

struct QaOptions {
    float floor_y_mm = 0.0f;
    float floor_tol_mm = 1.5f;
    float gap_tol_mm = 1.5f;
    float collision_tol_mm = 8.0f;
    uint32_t samples_per_body = 192u;
    bool check_tube_endpoints = true;
    bool check_mirror_seams = true;
    std::vector<uint32_t> grounded_object_ids;
};

struct QaBodySummary {
    uint32_t body_index = 0u;
    uint32_t object_id = 0u;
    uint32_t array_index = 0u;
    uint8_t mirror_copy_mask = 0u;
    std::string label;
    std::array<float, 3> bounds_min_yup{0.0f, 0.0f, 0.0f};
    std::array<float, 3> bounds_max_yup{0.0f, 0.0f, 0.0f};
    std::array<float, 3> center_yup{0.0f, 0.0f, 0.0f};
    bool empty_after_csg = false;
    bool grounded = false;
    bool floor_penetration = false;
    bool connected_to_ground = false;
    float floor_clearance_mm = 0.0f;
    uint32_t surface_sample_count = 0u;
};

struct QaPairIssue {
    std::string kind; // "clean_touch", "seating_contact", "excessive_collision", "near_miss_gap"
    uint32_t body_a = 0u;
    uint32_t body_b = 0u;
    std::string label_a;
    std::string label_b;
    float gap_mm = 0.0f;
    float penetration_mm = 0.0f;
    float deep_fraction = 0.0f;
    std::array<float, 3> witness_yup{0.0f, 0.0f, 0.0f};
};

struct QaFloatingIssue {
    uint32_t body_index = 0u;
    uint32_t object_id = 0u;
    std::string label;
    uint32_t nearest_connected_body = 0u;
    std::string nearest_connected_label;
    float nearest_gap_mm = 0.0f;
    std::array<float, 3> correction_delta_yup{0.0f, 0.0f, 0.0f};
};

struct QaTubeEndpointIssue {
    uint32_t object_id = 0u;
    uint32_t op_id = 0u;
    std::string object_name;
    std::string op_name;
    std::string end_name; // "start" or "end"
    std::array<float, 3> endpoint_yup{0.0f, 0.0f, 0.0f};
    bool seated = false;
    float gap_mm = 0.0f;
    float penetration_mm = 0.0f;
    std::string nearest_target_label;
    std::array<float, 3> correction_delta_yup{0.0f, 0.0f, 0.0f};
};

struct QaMirrorSeamIssue {
    uint32_t object_id = 0u;
    uint32_t op_id = 0u;
    std::string object_name;
    std::string op_name;
    int axis = 0; // 0=X, 1=Y, 2=Z
    std::string kind; // "mirror_near_gap_sliver" | "mirror_seam_overlap"
    float seam_dist_mm = 0.0f;
};

struct StudioQaReport {
    bool ok = true;
    bool has_scene_bounds = false;
    std::array<float, 3> scene_bounds_min_yup{0.0f, 0.0f, 0.0f};
    std::array<float, 3> scene_bounds_max_yup{0.0f, 0.0f, 0.0f};
    std::vector<QaBodySummary> bodies;
    std::vector<QaPairIssue> contacts;
    std::vector<QaPairIssue> issues;
    std::vector<QaFloatingIssue> floating;
    std::vector<QaTubeEndpointIssue> tube_endpoints;
    std::vector<QaMirrorSeamIssue> mirror_seams;
    std::vector<std::string> warnings;

    uint32_t empty_csg_count = 0u;
    uint32_t floating_count = 0u;
    uint32_t floor_penetration_count = 0u;
    uint32_t clean_touch_count = 0u;
    uint32_t seating_contact_count = 0u;
    uint32_t excessive_collision_count = 0u;
    uint32_t near_miss_gap_count = 0u;
    uint32_t unseated_tube_endpoint_count = 0u;
    uint32_t mirror_seam_warning_count = 0u;

    JsonValue to_json() const;
};

class SceneEvalContext {
public:
    bool build(const doc::SceneDocument& doc);

    const doc::CompiledStudioScene& compiled() const noexcept { return compiled_; }
    SurfaceProbeHit probe(const SurfaceProbeQuery& q) const;
    float eval_world_sdf(const std::array<float, 3>& p_yup,
                         const std::vector<uint32_t>& exclude_object_ids = {},
                         uint32_t exclude_op_id = 0u,
                         uint32_t* out_hit_object_id = nullptr,
                         uint32_t* out_hit_op_id = nullptr,
                         uint32_t* out_hit_array_idx = nullptr,
                         uint8_t* out_hit_mirror_mask = nullptr) const;
    std::array<float, 3> eval_normal(const std::array<float, 3>& p_yup,
                                     const std::vector<uint32_t>& exclude_object_ids = {},
                                     uint32_t exclude_op_id = 0u) const;

private:
    const doc::SceneDocument* doc_ = nullptr;
    doc::CompiledStudioScene compiled_{};
    struct CompiledSlice {
        std::vector<uint32_t> edit_indices;
        std::vector<sdf::BrickInstruction> instructions;
        sdf::Bounds3 bounds{};
        bool valid = false;
    };
    CompiledSlice geom_all_{};
};

StudioQaReport run_studio_qa(const doc::SceneDocument& doc, const QaOptions& opts = {});

} // namespace sdf_studio::agent
