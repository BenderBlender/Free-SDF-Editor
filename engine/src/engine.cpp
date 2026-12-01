#include "engine.h"

#include "../bench/lod_fp32_render.h"
#include "brick_program.h"
#include "dirty_region.h"
#include "export_obj.h"
#include "render_extras.h"
#include "sdf_bounds.h"
#include "sdf_cpu_api.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <variant>

namespace sdf_engine {
namespace {

using Clock = std::chrono::steady_clock;

double elapsed_ms(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

Result<void> validate_transform_ex(const Transform& t, bool allow_reflection) {
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 4; ++c) {
            if (!std::isfinite(t.to_local[r][c])) {
                return Result<void>::Err("Transform to_local contains non-finite value");
            }
        }
    }
    for (int a = 0; a < 3; ++a) {
        if (!std::isfinite(t.position[a])) {
            return Result<void>::Err("Transform position contains non-finite value");
        }
    }
    if (!std::isfinite(t.uniform_scale) || !std::isnormal(t.uniform_scale) ||
        t.uniform_scale < 1e-4f || t.uniform_scale > 1e4f) {
        return Result<void>::Err("Transform uniform_scale must be finite in [1e-4, 1e4]");
    }
    if (!std::isnormal(t.to_local[0][3]) || t.to_local[0][3] <= 0.0f) {
        return Result<void>::Err("Transform inverse scale (to_local[0][3]) must be positive normal float");
    }
    const double s_prod = static_cast<double>(t.uniform_scale) * static_cast<double>(t.to_local[0][3]);
    if (std::abs(s_prod - 1.0) > 1e-3) {
        return Result<void>::Err("Transform uniform_scale and inverse scale do not match");
    }
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            double dot = 0.0;
            for (int k = 0; k < 3; ++k) {
                dot += static_cast<double>(t.to_local[i][k]) * static_cast<double>(t.to_local[j][k]);
            }
            const double expected = (i == j) ? 1.0 : 0.0;
            if (std::abs(dot - expected) > 1e-3) {
                return Result<void>::Err("Transform rotation rows are not orthonormal");
            }
        }
    }
    const double r00 = t.to_local[0][0], r01 = t.to_local[0][1], r02 = t.to_local[0][2];
    const double r10 = t.to_local[1][0], r11 = t.to_local[1][1], r12 = t.to_local[1][2];
    const double r20 = t.to_local[2][0], r21 = t.to_local[2][1], r22 = t.to_local[2][2];
    const double det = r00 * (r11 * r22 - r12 * r21) - r01 * (r10 * r22 - r12 * r20) +
                       r02 * (r10 * r21 - r11 * r20);
    if (allow_reflection ? (std::abs(det) < 0.9) : (det < 0.9)) {
        return Result<void>::Err("Transform rotation must be orthogonal (|det| > 0)");
    }
    return Result<void>::Ok();
}

Result<void> validate_transform(const Transform& t) {
    return validate_transform_ex(t, false);
}

Result<void> validate_edit_fields(PrimitiveType type, Operation op, BlendMode blend, float blend_radius_k,
                                  const Transform& transform, const float params[8],
                                  bool in_group, float max_object_size, bool allow_reflection) {
    if (static_cast<uint32_t>(type) >= static_cast<uint32_t>(PrimitiveType::COUNT)) {
        return Result<void>::Err("Invalid primitive type");
    }
    if (static_cast<uint32_t>(op) >= static_cast<uint32_t>(Operation::COUNT)) {
        return Result<void>::Err("Invalid operation type");
    }
    if (static_cast<uint32_t>(blend) >= static_cast<uint32_t>(BlendMode::COUNT)) {
        return Result<void>::Err("Invalid blend mode");
    }
    if (!in_group && (op == Operation::Intersect || op == Operation::Inset)) {
        return Result<void>::Err("Intersect and Inset operations require an active group");
    }
    if (!std::isfinite(blend_radius_k) || blend_radius_k < 0.0f || blend_radius_k > 64.0f) {
        return Result<void>::Err("blend_radius_k must be finite and in [0, 64] mm");
    }
    if (const auto tr_ok = validate_transform_ex(transform, allow_reflection); !tr_ok) {
        return tr_ok;
    }
    for (int i = 0; i < 8; ++i) {
        if (!std::isfinite(params[i])) {
            return Result<void>::Err("Edit parameter is non-finite");
        }
    }

    const float* v = params;
    switch (type) {
    case PrimitiveType::Box:
        if (v[0] <= 0.0f || v[1] <= 0.0f || v[2] <= 0.0f)
            return Result<void>::Err("Box dimensions must be positive");
        break;
    case PrimitiveType::RoundedBox:
        if (v[0] <= 0.0f || v[1] <= 0.0f || v[2] <= 0.0f || v[3] < 0.0f)
            return Result<void>::Err("RoundedBox dimensions must be positive and rounding >= 0");
        break;
    case PrimitiveType::Cylinder:
        if (v[0] <= 0.0f || v[1] <= 0.0f)
            return Result<void>::Err("Cylinder radius and height must be positive");
        break;
    case PrimitiveType::RoundedCylinder:
        if (v[0] <= 0.0f || v[1] <= 0.0f || v[2] < 0.0f)
            return Result<void>::Err("RoundedCylinder dimensions must be positive and rounding >= 0");
        break;
    case PrimitiveType::Cone:
        if (v[0] <= 0.0f || v[1] <= 0.0f)
            return Result<void>::Err("Cone radius and height must be positive");
        break;
    case PrimitiveType::RoundedCone:
        if (v[0] < 0.0f || v[1] < 0.0f || (v[0] <= 0.0f && v[1] <= 0.0f) || v[2] <= 0.0f || v[3] < 0.0f)
            return Result<void>::Err("RoundedCone radii/height/rounding invalid");
        break;
    case PrimitiveType::Capsule:
        if (v[6] <= 0.0f)
            return Result<void>::Err("Capsule radius must be positive");
        break;
    case PrimitiveType::RoundCone:
        if (v[6] < 0.0f || v[7] < 0.0f || (v[6] <= 0.0f && v[7] <= 0.0f))
            return Result<void>::Err("RoundCone radii must be non-negative with at least one positive");
        break;
    case PrimitiveType::Torus:
        if (v[0] < 0.0f || v[1] <= 0.0f)
            return Result<void>::Err("Torus major radius >= 0 and minor radius > 0 required");
        break;
    case PrimitiveType::Link:
        if (v[0] < 0.0f || v[1] <= 0.0f || v[2] <= 0.0f)
            return Result<void>::Err("Link half_straight >= 0 and bend/tube radii > 0 required");
        break;
    case PrimitiveType::HexPrism:
        if (v[0] <= 0.0f || v[1] <= 0.0f)
            return Result<void>::Err("HexPrism apothem and height must be positive");
        break;
    case PrimitiveType::Coin:
        if (v[0] <= 0.0f || v[1] <= 0.0f)
            return Result<void>::Err("Coin radius and thickness must be positive");
        break;
    case PrimitiveType::StretchedCylinder:
        if (v[0] < 0.0f || v[1] <= 0.0f || v[2] <= 0.0f)
            return Result<void>::Err("StretchedCylinder dimensions invalid");
        break;
    case PrimitiveType::Bicapsule:
        if (v[0] <= 0.0f || v[1] <= 0.0f || v[2] < 0.0f)
            return Result<void>::Err("Bicapsule radii must be positive and span >= 0");
        break;
    case PrimitiveType::Ellipsoid:
        if (v[0] <= 0.0f || v[1] <= 0.0f || v[2] <= 0.0f)
            return Result<void>::Err("Ellipsoid diameters must be positive");
        break;
    case PrimitiveType::EllipticCylinder:
        if (v[0] <= 0.0f || v[1] <= 0.0f || v[2] <= 0.0f || v[3] < 0.0f)
            return Result<void>::Err("EllipticCylinder dimensions must be positive and rounding >= 0");
        break;
    case PrimitiveType::TriQuadPrism:
        if (v[0] <= 0.0f || v[1] < 0.0f || v[3] <= 0.0f || v[4] <= 0.0f || v[5] < 0.0f)
            return Result<void>::Err("TriQuadPrism base/height/depth must be positive and tw/rounding >= 0");
        break;
    case PrimitiveType::Rhombus:
        if (v[0] <= 0.0f || v[1] <= 0.0f || v[2] <= 0.0f ||
            std::abs(v[3]) > 0.5f * v[1] || v[4] < 0.0f)
            return Result<void>::Err("Rhombus dimensions must be positive, |y_mid| <= hy, rounding >= 0");
        break;
    case PrimitiveType::TubeSeg:
        if (v[0] < 0.0f || v[1] <= 0.0f || v[2] <= 0.0f || v[3] <= 0.0f ||
            v[4] < 0.0f || v[5] < 0.0f || v[6] < 0.0f || v[7] < 0.0f || v[7] > 16383.9999f)
            return Result<void>::Err("TubeSeg parameters invalid or flags out of range [0, 16383]");
        break;
    case PrimitiveType::TubeArc:
        if (v[0] <= 0.0f || v[1] <= 0.0f || v[1] > 1.5707964f || v[2] <= 0.0f || v[3] <= 0.0f ||
            v[4] <= 0.0f || v[5] < 0.0f || v[6] < 0.0f || v[7] < 0.0f || v[7] > 16383.9999f)
            return Result<void>::Err("TubeArc bend_radius/radii/angle invalid or flags out of range");
        break;
    case PrimitiveType::PolygonPrism:
        if (v[0] < 0.0f || v[1] < 0.0f || (v[0] <= 0.0f && v[1] <= 0.0f) || v[2] < 0.0f ||
            v[3] < 3.0f || v[3] > 64.0f || v[4] < 0.0f || v[4] > 0.92f || v[5] < 0.0f ||
            v[6] < 0.0f || v[6] > 2.5f)
            return Result<void>::Err("PolygonPrism radii/sides/star/mode parameters invalid");
        break;
    case PrimitiveType::ProfileSweep: {
        if (v[7] < 0.0f || v[7] > 15.5f)
            return Result<void>::Err("ProfileSweep mode flags out of range");
        const unsigned fl = static_cast<unsigned>(std::floor(v[7] + 0.5f));
        const unsigned sw = fl & 3u;
        const unsigned sk = (fl >> 2) & 3u;
        if (sw > 2u || sk > 2u)
            return Result<void>::Err("ProfileSweep invalid sweep/subkind mode");
        if (sk == 1u) {
            if (v[0] <= 0.0f || v[1] < 0.0f || v[3] <= 0.0f || v[4] < 0.0f || (sw == 0u && v[4] <= 0.0f) || v[5] < 0.0f || v[6] < 0.0f || v[6] > 1.0f)
                return Result<void>::Err("ProfileSweep(TriQuad) parameters invalid");
        } else if (sk == 2u) {
            if (v[0] <= 0.0f || v[1] <= 0.0f || v[2] < 0.0f || (sw == 0u && v[2] <= 0.0f) || std::abs(v[3]) > 0.95f * v[1] || v[4] < 0.0f || v[5] < 0.0f || v[5] > 1.0f)
                return Result<void>::Err("ProfileSweep(Rhombus) parameters invalid");
        } else {
            if (v[0] <= 0.0f || v[1] <= 0.0f || v[2] < 0.0f || (sw == 0u && v[2] <= 0.0f) || v[3] < 0.0f || v[4] < 0.0f || v[5] < 0.0f || v[5] > 1.0f || v[6] < 0.0f)
                return Result<void>::Err("ProfileSweep(ChamferRect) parameters invalid");
        }
        break;
    }
    case PrimitiveType::Contour2D:
        if (v[0] < 0.0f || v[1] < 0.0f || v[2] <= 0.0f || v[3] < 0.0f ||
            v[4] <= 0.0f || v[5] <= 0.0f || v[6] < 0.0f || v[7] < 0.0f || v[7] > 20.0f)
            return Result<void>::Err("Contour2D dimensions/segments invalid");
        break;
    case PrimitiveType::TubeCurve:
        if (v[0] < 0.0f || v[1] < 0.0f || v[2] <= 0.0f || v[3] <= 0.0f ||
            v[4] <= 0.0f || v[5] < 0.0f || v[6] < 0.0f || v[7] < 0.0f)
            return Result<void>::Err("TubeCurve dimensions/slices invalid");
        break;
    case PrimitiveType::Gear: {
        const unsigned bits = static_cast<unsigned>(std::floor(std::max(v[7], 0.0f) + 0.5f));
        const unsigned N = bits & 127u;
        if (v[0] <= 0.0f || v[1] <= 0.0f || v[2] <= 0.0f || v[3] < 0.0f ||
            v[4] < 0.0f || !std::isfinite(v[5]) || v[6] < 0.0f || v[7] < 4.0f ||
            N < 4u || N > 96u)
            return Result<void>::Err("Gear dimensions/tooth parameters invalid");
        break;
    }
    default:
        return Result<void>::Err("Unsupported primitive type");
    }

    Edit probe{};
    probe.type = type;
    probe.op = op;
    probe.blend = blend;
    probe.blend_radius_k = blend_radius_k;
    probe.transform = transform;
    std::memcpy(probe.params, params, sizeof(probe.params));
    const auto bounds = sdf::edit_influence_bounds0(probe);
    if (!bounds) {
        return Result<void>::Err("Edit geometry bounds are invalid or unbounded");
    }
    const float max_extent = std::max(max_object_size, 64.0f) * 2.0f;
    for (int a = 0; a < 3; ++a) {
        if (!std::isfinite(bounds->lower[a]) || !std::isfinite(bounds->upper[a]) ||
            (bounds->upper[a] - bounds->lower[a]) > max_extent) {
            return Result<void>::Err("Edit exceeds max_object_size limit");
        }
    }
    return Result<void>::Ok();
}

Result<void> validate_edit_desc(const EditDesc& desc, bool in_group, float max_object_size) {
    if (!std::isfinite(desc.shell_half_mm) || desc.shell_half_mm < 0.0f) {
        return Result<void>::Err("EditDesc shell_half_mm must be finite and >= 0");
    }
    return validate_edit_fields(desc.type, desc.op, desc.blend, desc.blend_radius_k,
                                desc.transform, desc.params, in_group, max_object_size, false);
}

Transform compose_transform(const Transform& parent, const Transform& local) {
    // parent: local_p = (1/s_p) * R_p^T * (world - P_p), so R_p(i,j) = parent.to_local[j][i]
    // combined scale = s_p * s_c
    // combined position = P_p + s_p * (R_p * P_c)
    // combined to_local(3x3) = R_c^T * R_p^T = local.to_local * parent.to_local
    Transform out{};
    const double sp = static_cast<double>(parent.uniform_scale);
    const double sc = static_cast<double>(local.uniform_scale);
    const double s_comb = sp * sc;
    out.uniform_scale = static_cast<float>(s_comb);

    for (int i = 0; i < 3; ++i) {
        double p_off = 0.0;
        for (int j = 0; j < 3; ++j) {
            p_off += static_cast<double>(parent.to_local[j][i]) * static_cast<double>(local.position[j]);
        }
        out.position[i] = static_cast<float>(static_cast<double>(parent.position[i]) + sp * p_off);
    }

    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            double v = 0.0;
            for (int k = 0; k < 3; ++k) {
                v += static_cast<double>(local.to_local[r][k]) * static_cast<double>(parent.to_local[k][c]);
            }
            out.to_local[r][c] = static_cast<float>(v);
        }
    }
    out.to_local[0][3] = static_cast<float>(1.0 / s_comb);
    out.to_local[1][3] = 0.0f;
    out.to_local[2][3] = 0.0f;
    return out;
}

Edit desc_to_world_edit(const EditDesc& desc, const Transform& group_world, GroupID group_id) {
    Edit e{};
    e.type = desc.type;
    e.op = desc.op;
    e.blend = desc.blend;
    e.blend_radius_k = desc.blend_radius_k;
    e.transform = compose_transform(group_world, desc.transform);
    std::memcpy(e.params, desc.params, sizeof(e.params));
    e.group_id = group_id;
    pack_edit_material(e, desc.material);
    if (desc.shell_half_mm > 0.0f) {
        set_edit_shell_half(e, desc.shell_half_mm);
    }
    return e;
}

sdf_lod::LodCameraParams to_lod_cam(const CameraView& cam, DebugView dbg) {
    sdf_lod::LodCameraParams c{};
    c.ortho_mode = cam.ortho ? 1u : 0u;
    c.eye = cam.eye;
    c.right = cam.right;
    c.up = cam.up;
    c.forward = cam.forward;
    c.near_t = cam.near_t;
    c.far_t = cam.far_t;
    c.proj_scale_x = cam.proj_scale_x;
    c.proj_scale_y = cam.proj_scale_y;
    c.lod_scale = cam.lod_scale;
    c.debug_mode = static_cast<uint32_t>(dbg);
    c.allow_void_solid = cam.allow_void_solid;
    c.freeze_stream = cam.freeze_stream;
    c.run_error_pass = cam.run_error_pass;
    c.error_full_frame = cam.error_full_frame;
    c.emit_depth_diag = cam.emit_depth_diag;
    c.enable_ssao = cam.enable_ssao;
    c.ssao_radius_mm = cam.ssao_radius_mm;
    c.ssao_strength = cam.ssao_strength;
    c.enable_hq_shadows = cam.enable_hq_shadows;
    return c;
}

CameraView from_lod_cam(const sdf_lod::LodCameraParams& lc) noexcept {
    CameraView c{};
    c.ortho = (lc.ortho_mode != 0u);
    c.eye = lc.eye;
    c.right = lc.right;
    c.up = lc.up;
    c.forward = lc.forward;
    c.near_t = lc.near_t;
    c.far_t = lc.far_t;
    c.proj_scale_x = lc.proj_scale_x;
    c.proj_scale_y = lc.proj_scale_y;
    c.lod_scale = lc.lod_scale;
    c.allow_void_solid = lc.allow_void_solid;
    c.freeze_stream = lc.freeze_stream;
    c.run_error_pass = lc.run_error_pass;
    c.error_full_frame = lc.error_full_frame;
    c.emit_depth_diag = lc.emit_depth_diag;
    c.enable_ssao = lc.enable_ssao;
    c.ssao_radius_mm = lc.ssao_radius_mm;
    c.ssao_strength = lc.ssao_strength;
    c.enable_hq_shadows = lc.enable_hq_shadows;
    return c;
}

struct ChildRef {
    bool is_group = false;
    uint32_t id = 0;
};

struct GroupNode {
    GroupID id = kRootGroup;
    GroupID parent_id = kRootGroup;
    Transform local_transform{};
    Operation op = Operation::Union;
    BlendMode blend = BlendMode::None;
    float blend_k = 0.0f;
    std::vector<ChildRef> children;
};

struct EditRecord {
    EditID id = 0;
    GroupID parent_group_id = kRootGroup;
    EditDesc desc{};
};

struct AddEditCmd {
    EditRecord rec;
    size_t child_index = 0;
};
struct ModifyEditCmd {
    EditID id = 0;
    EditDesc before{};
    EditDesc after{};
};
struct RemoveEditCmd {
    EditRecord rec;
    size_t child_index = 0;
};
struct BeginGroupCmd {
    GroupNode group;
    size_t child_index = 0;
    GroupID prev_last_group_id = kRootGroup;
};
struct EndGroupCmd {
    GroupID group_id = 0;
};
struct SetGroupTransformCmd {
    GroupID group_id = 0;
    Transform before{};
    Transform after{};
};
struct AddStrokeCmd {
    GroupNode group;
    std::vector<EditRecord> segments;
    size_t child_index = 0;
    GroupID prev_last_group_id = kRootGroup;
};

using HistoryCmd = std::variant<
    AddEditCmd,
    ModifyEditCmd,
    RemoveEditCmd,
    BeginGroupCmd,
    EndGroupCmd,
    SetGroupTransformCmd,
    AddStrokeCmd>;

struct DocState {
    std::unordered_map<EditID, EditRecord> edits;
    std::unordered_map<GroupID, GroupNode> groups;
    std::vector<GroupID> open_stack{kRootGroup};
    EditID next_edit_id = 1;
    GroupID next_group_id = 1;
    GroupID last_group_id = kRootGroup;

    DocState() {
        GroupNode root{};
        root.id = kRootGroup;
        groups.emplace(kRootGroup, std::move(root));
    }
};

struct CompiledGroupMeta {
    GroupID parent = kRootGroup;
    Operation op = Operation::Union;
    BlendMode blend = BlendMode::None;
    float end_k = 0.0f;
    float ancestor_end_k = 0.0f;
    sdf::Bounds3 bounds{};
    bool has_bounds = false;
};

struct CompiledScene {
    std::vector<Edit> world_edits;
    std::vector<EditID> gpu_to_edit_id;
    std::vector<GroupID> gpu_to_parent_group;
    std::vector<float> edit_ancestor_end_k;
    std::vector<sdf::BrickInstruction> instructions;
    std::vector<ContourSegGPU> contours;
    std::unordered_map<EditID, uint32_t> edit_id_to_gpu;
    std::unordered_map<GroupID, std::vector<uint32_t>> group_edit_indices;
    std::unordered_map<GroupID, sdf::Bounds3> group_bounds;
    std::unordered_map<GroupID, CompiledGroupMeta> group_meta;
    bool has_bounds = false;
    sdf::Bounds3 domain_bounds{};
};

bool subtree_has_edits(const DocState& doc, GroupID gid) {
    const auto it = doc.groups.find(gid);
    if (it == doc.groups.end()) return false;
    for (const auto& ch : it->second.children) {
        if (!ch.is_group) {
            if (doc.edits.contains(ch.id)) return true;
        } else {
            if (subtree_has_edits(doc, ch.id)) return true;
        }
    }
    return false;
}

void compile_group_recursive(const DocState& doc, GroupID gid, const Transform& world_tr, CompiledScene& out,
                             std::vector<GroupID>& active_group_chain, float ancestor_end_k) {
    const auto git = doc.groups.find(gid);
    if (git == doc.groups.end()) return;
    const GroupNode& g = git->second;

    const bool wrap = (gid != kRootGroup);
    if (wrap && !subtree_has_edits(doc, gid)) {
        return;
    }

    const Transform cur_world = wrap ? compose_transform(world_tr, g.local_transform) : Transform{};
    const float child_ancestor_k = wrap ? (ancestor_end_k + std::max(0.0f, g.blend_k)) : ancestor_end_k;
    if (wrap) {
        sdf::BrickInstruction begin_ins{};
        begin_ins.kind = sdf::BrickInstructionKind::Begin;
        out.instructions.push_back(begin_ins);
        active_group_chain.push_back(gid);
    }

    for (const auto& ch : g.children) {
        if (!ch.is_group) {
            const auto eit = doc.edits.find(ch.id);
            if (eit == doc.edits.end()) continue;
            const uint32_t idx = static_cast<uint32_t>(out.world_edits.size());
            const Edit we = desc_to_world_edit(eit->second.desc, cur_world, gid);
            out.world_edits.push_back(we);
            out.gpu_to_edit_id.push_back(eit->second.id);
            out.gpu_to_parent_group.push_back(gid);
            out.edit_ancestor_end_k.push_back(child_ancestor_k);
            out.edit_id_to_gpu.emplace(eit->second.id, idx);
            for (const GroupID ancestor : active_group_chain) {
                out.group_edit_indices[ancestor].push_back(idx);
            }

            sdf::BrickInstruction ins{};
            ins.kind = sdf::BrickInstructionKind::Edit;
            ins.edit_index = idx;
            out.instructions.push_back(ins);

            if (const auto b = sdf::edit_influence_bounds0(we)) {
                if (!out.has_bounds) {
                    out.domain_bounds = *b;
                    out.has_bounds = true;
                } else {
                    for (int a = 0; a < 3; ++a) {
                        out.domain_bounds.lower[a] = std::min(out.domain_bounds.lower[a], b->lower[a]);
                        out.domain_bounds.upper[a] = std::max(out.domain_bounds.upper[a], b->upper[a]);
                    }
                }
                for (const GroupID ancestor : active_group_chain) {
                    auto [bit, inserted] = out.group_bounds.emplace(ancestor, *b);
                    if (!inserted) {
                        for (int a = 0; a < 3; ++a) {
                            bit->second.lower[a] = std::min(bit->second.lower[a], b->lower[a]);
                            bit->second.upper[a] = std::max(bit->second.upper[a], b->upper[a]);
                        }
                    }
                }
            }
        } else {
            compile_group_recursive(doc, ch.id, cur_world, out, active_group_chain, child_ancestor_k);
        }
    }

    if (wrap) {
        sdf::BrickInstruction end_ins{};
        end_ins.kind = sdf::BrickInstructionKind::End;
        end_ins.op = g.op;
        end_ins.blend = g.blend;
        end_ins.k = g.blend_k;
        out.instructions.push_back(end_ins);

        CompiledGroupMeta gm{};
        gm.parent = g.parent_id;
        gm.op = g.op;
        gm.blend = g.blend;
        gm.end_k = g.blend_k;
        gm.ancestor_end_k = ancestor_end_k;
        if (const auto bit = out.group_bounds.find(gid); bit != out.group_bounds.end()) {
            gm.bounds = bit->second;
            gm.has_bounds = true;
        }
        out.group_meta.emplace(gid, gm);
        active_group_chain.pop_back();
    }
}

CompiledScene compile_doc(const DocState& doc) {
    CompiledScene out;
    std::vector<GroupID> chain;
    compile_group_recursive(doc, kRootGroup, Transform{}, out, chain, 0.0f);
    if (!out.has_bounds) {
        out.domain_bounds = sdf::Bounds3{{-16.0f, -16.0f, -16.0f}, {16.0f, 16.0f, 16.0f}};
    }
    return out;
}

bool contours_equal(std::span<const ContourSegGPU> a, std::span<const ContourSegGPU> b) {
    if (a.size() != b.size()) return false;
    return a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(ContourSegGPU)) == 0;
}

bool contour_slice_equal(const CompiledScene& prev, const Edit& old_e,
                         const CompiledScene& next, const Edit& new_e) {
    auto range_equal = [&](float fs0, float fc0, float fs1, float fc1) -> bool {
        const size_t s0 = static_cast<size_t>(std::floor(std::max(fs0, 0.0f) + 0.5f));
        const size_t c0 = static_cast<size_t>(std::floor(std::max(fc0, 0.0f) + 0.5f));
        const size_t s1 = static_cast<size_t>(std::floor(std::max(fs1, 0.0f) + 0.5f));
        const size_t c1 = static_cast<size_t>(std::floor(std::max(fc1, 0.0f) + 0.5f));
        if (c0 != c1) return false;
        if (c0 == 0u) return true;
        if (s0 + c0 > prev.contours.size() || s1 + c1 > next.contours.size()) return false;
        return std::memcmp(prev.contours.data() + s0, next.contours.data() + s1, c0 * sizeof(ContourSegGPU)) == 0;
    };
    if (old_e.type == PrimitiveType::Contour2D && new_e.type == PrimitiveType::Contour2D) {
        return range_equal(old_e.params[0], old_e.params[1], new_e.params[0], new_e.params[1]);
    }
    if (old_e.type == PrimitiveType::TubeCurve && new_e.type == PrimitiveType::TubeCurve) {
        return range_equal(old_e.params[0], old_e.params[1], new_e.params[0], new_e.params[1]) &&
               range_equal(old_e.params[5], old_e.params[6], new_e.params[5], new_e.params[6]);
    }
    return true;
}

bool same_topology_and_ops(const CompiledScene& a, const CompiledScene& b) {
    if (a.world_edits.size() != b.world_edits.size()) return false;
    if (a.instructions.size() != b.instructions.size()) return false;
    if (a.gpu_to_edit_id != b.gpu_to_edit_id) return false;
    if (!contours_equal(a.contours, b.contours)) return false;
    for (size_t i = 0; i < a.instructions.size(); ++i) {
        const auto& ia = a.instructions[i];
        const auto& ib = b.instructions[i];
        if (ia.kind != ib.kind || ia.edit_index != ib.edit_index ||
            ia.op != ib.op || ia.blend != ib.blend || ia.k != ib.k) {
            return false;
        }
    }
    for (size_t i = 0; i < a.world_edits.size(); ++i) {
        const auto op_a = a.world_edits[i].op;
        const auto op_b = b.world_edits[i].op;
        if (op_a != op_b) return false;
        if (op_a == Operation::Intersect && a.world_edits[i].blend != b.world_edits[i].blend) {
            return false;
        }
    }
    return true;
}

sdf::DirtyRegion compute_dirty_region(const CompiledScene& prev, const CompiledScene& next) {
    sdf::DirtyRegion dirty;

    bool order_changed = (prev.instructions.size() != next.instructions.size()) ||
                         (prev.gpu_to_edit_id != next.gpu_to_edit_id);
    if (!order_changed) {
        for (size_t i = 0; i < prev.instructions.size(); ++i) {
            if (prev.instructions[i].kind != next.instructions[i].kind ||
                prev.instructions[i].op != next.instructions[i].op ||
                prev.instructions[i].blend != next.instructions[i].blend ||
                prev.instructions[i].k != next.instructions[i].k) {
                order_changed = true;
                break;
            }
        }
    }

    auto expand_opt = [](std::optional<sdf::Bounds3> b, float pad) -> std::optional<sdf::Bounds3> {
        if (!b || !(pad > 0.0f)) return b;
        constexpr float inf = std::numeric_limits<float>::infinity();
        for (int a = 0; a < 3; ++a) {
            b->lower[a] = std::nextafter(b->lower[a] - pad, -inf);
            b->upper[a] = std::nextafter(b->upper[a] + pad, inf);
        }
        return b;
    };

    auto find_parent_bounds = [&](const CompiledScene& sc, GroupID gid) -> std::optional<sdf::Bounds3> {
        if (gid == kRootGroup) return std::nullopt;
        const auto mit = sc.group_meta.find(gid);
        if (mit == sc.group_meta.end() || !mit->second.has_bounds) return std::nullopt;
        return expand_opt(mit->second.bounds, std::max(0.0f, mit->second.end_k) + mit->second.ancestor_end_k);
    };

    auto mark_non_intersect_ancestor = [&](const CompiledScene& sc, GroupID start_parent) {
        GroupID cur = start_parent;
        while (cur != kRootGroup) {
            const auto it = sc.group_meta.find(cur);
            if (it == sc.group_meta.end()) {
                dirty.mark_full_dirty();
                return;
            }
            if (it->second.op != Operation::Intersect) {
                if (it->second.has_bounds) {
                    if (const auto b = expand_opt(it->second.bounds,
                                                  std::max(0.0f, it->second.end_k) + it->second.ancestor_end_k)) {
                        dirty.add_box(*b);
                    }
                } else {
                    dirty.mark_full_dirty();
                }
                return;
            }
            cur = it->second.parent;
        }
        if (sc.has_bounds) dirty.add_box(sc.domain_bounds);
        else dirty.mark_full_dirty();
    };

    for (const auto& [eid, prev_idx] : prev.edit_id_to_gpu) {
        const auto nit = next.edit_id_to_gpu.find(eid);
        const auto& old_e = prev.world_edits[prev_idx];
        const auto old_b = expand_opt(sdf::edit_influence_bounds0(old_e), prev.edit_ancestor_end_k[prev_idx]);
        if (nit == next.edit_id_to_gpu.end()) {
            const bool is_isect = (old_e.op == Operation::Intersect);
            dirty.add_edit_change(old_b, std::nullopt, is_isect,
                                  find_parent_bounds(prev, prev.gpu_to_parent_group[prev_idx]));
        } else {
            const uint32_t next_idx = nit->second;
            const auto& new_e = next.world_edits[next_idx];
            if (!edits_geometry_equal(old_e, new_e) ||
                !contour_slice_equal(prev, old_e, next, new_e) ||
                std::abs(prev.edit_ancestor_end_k[prev_idx] - next.edit_ancestor_end_k[next_idx]) > 1e-6f ||
                (order_changed && (old_e.op != Operation::Union || old_e.blend != BlendMode::None))) {
                const auto new_b = expand_opt(sdf::edit_influence_bounds0(new_e), next.edit_ancestor_end_k[next_idx]);
                const bool is_isect = (old_e.op == Operation::Intersect || new_e.op == Operation::Intersect);
                std::optional<sdf::Bounds3> p_b = find_parent_bounds(next, next.gpu_to_parent_group[next_idx]);
                if (!p_b) p_b = find_parent_bounds(prev, prev.gpu_to_parent_group[prev_idx]);
                dirty.add_edit_change(old_b, new_b, is_isect, p_b);
            }
        }
    }

    for (const auto& [eid, next_idx] : next.edit_id_to_gpu) {
        if (!prev.edit_id_to_gpu.contains(eid)) {
            const auto& new_e = next.world_edits[next_idx];
            const auto new_b = expand_opt(sdf::edit_influence_bounds0(new_e), next.edit_ancestor_end_k[next_idx]);
            const bool is_isect = (new_e.op == Operation::Intersect);
            dirty.add_edit_change(std::nullopt, new_b, is_isect,
                                  find_parent_bounds(next, next.gpu_to_parent_group[next_idx]));
        }
    }

    // Handle group end_k / op transitions and Intersect empty <-> non-empty transitions.
    for (const auto& [gid, pm] : prev.group_meta) {
        const auto nit = next.group_meta.find(gid);
        if (nit == next.group_meta.end()) {
            if (pm.has_bounds) {
                if (const auto b = expand_opt(pm.bounds, std::max(0.0f, pm.end_k) + pm.ancestor_end_k)) {
                    dirty.add_box(*b);
                }
            }
            if (pm.op == Operation::Intersect) {
                mark_non_intersect_ancestor(prev, pm.parent);
                mark_non_intersect_ancestor(next, pm.parent);
            }
        } else {
            const auto& nm = nit->second;
            const bool changed = (pm.op != nm.op) || (pm.blend != nm.blend) ||
                                 (std::abs(pm.end_k - nm.end_k) > 1e-6f) ||
                                 (std::abs(pm.ancestor_end_k - nm.ancestor_end_k) > 1e-6f);
            if (changed) {
                if (pm.has_bounds) {
                    if (const auto b = expand_opt(pm.bounds, std::max(0.0f, pm.end_k) + pm.ancestor_end_k)) {
                        dirty.add_box(*b);
                    }
                }
                if (nm.has_bounds) {
                    if (const auto b = expand_opt(nm.bounds, std::max(0.0f, nm.end_k) + nm.ancestor_end_k)) {
                        dirty.add_box(*b);
                    }
                }
                if (pm.op == Operation::Intersect || nm.op == Operation::Intersect) {
                    mark_non_intersect_ancestor(prev, pm.parent);
                    mark_non_intersect_ancestor(next, nm.parent);
                }
            }
        }
    }
    for (const auto& [gid, nm] : next.group_meta) {
        if (!prev.group_meta.contains(gid)) {
            if (nm.has_bounds) {
                if (const auto b = expand_opt(nm.bounds, std::max(0.0f, nm.end_k) + nm.ancestor_end_k)) {
                    dirty.add_box(*b);
                }
            }
            if (nm.op == Operation::Intersect) {
                mark_non_intersect_ancestor(prev, nm.parent);
                mark_non_intersect_ancestor(next, nm.parent);
            }
        }
    }

    return dirty;
}

bool ray_box_intersect(const std::array<float, 3>& o, const std::array<float, 3>& d,
                       const sdf::Bounds3& box, float t_near, float t_far,
                       float* out_enter, float* out_exit) {
    float t0 = t_near;
    float t1 = t_far;
    for (int a = 0; a < 3; ++a) {
        if (std::abs(d[a]) < 1e-12f) {
            if (o[a] < box.lower[a] || o[a] > box.upper[a]) return false;
        } else {
            const float inv = 1.0f / d[a];
            float a0 = (box.lower[a] - o[a]) * inv;
            float a1 = (box.upper[a] - o[a]) * inv;
            if (a0 > a1) std::swap(a0, a1);
            t0 = std::max(t0, a0);
            t1 = std::min(t1, a1);
            if (t0 > t1) return false;
        }
    }
    *out_enter = t0;
    *out_exit = t1;
    return true;
}

} // namespace

struct TailPickEntry {
    uint32_t edit_index = 0;
    sdf::Bounds3 bounds0{};
};

struct TailPickSpan {
    bool active = false;
    Operation op = Operation::Union;
    BlendMode blend = BlendMode::None;
    float blend_k = 0.0f;
    std::span<const TailPickEntry> entries;
};

struct Engine::Impl {
    mutable std::mutex cpu_mutex_;
    CreateParams params{};
    DocState doc;
    std::vector<HistoryCmd> undo_stack;
    std::vector<HistoryCmd> redo_stack;
    bool doc_dirty = true;
    bool has_gpu_scene = false;
    bool external_compiled_active = false;

    CompiledScene synced_scene;
    CompiledScene latest_compiled;
    std::vector<ContourSegGPU> synced_contours;
    CameraView cam{};
    DebugView debug_view = DebugView::Clay;
    std::vector<uint8_t> pending_matcap;
    bool has_matcap = false;
    void* swapchain = nullptr;

    sdf_lod::LodSceneConfig scene_config{};
    std::unique_ptr<sdf_lod::LodFp32Renderer> renderer;
    mutable FrameStats latest_stats{};
    std::vector<uint8_t> cached_frame_rgba;
    RenderEnvDesc render_env{};
    OidnDenoiser oidn;

    struct ActiveStrokeState {
        bool active = false;
        StrokeID id = 1;
        StrokeDesc desc{};
        GroupID group_id = kRootGroup;
        GroupID prev_last_group_id = kRootGroup;
        size_t child_index = 0;
        std::vector<StrokeSample> raw_samples;
        std::vector<EditRecord> segments;
        StrokeSample last_anchor{};
        bool has_anchor = false;
        size_t gpu_synced_segment_count = 0;
        bool can_use_tail_path = false;
        uint32_t base_edit_offset = 0;
        uint32_t base_inst_offset = 0;
        uint32_t base_group_offset = 0;
        float min_radius_mm = 1e9f;
    };
    ActiveStrokeState active_stroke;
    StrokeID next_stroke_id = 1;
    size_t committed_strokes = 0;
    sdf_lod::LodSceneData stroke_base_lod{};
    bool has_stroke_base_lod = false;
    bool need_merge_tail_to_base = false;

    bool tail_pick_active = false;
    uint32_t tail_pick_base_edit_offset = 0;
    Operation tail_pick_op = Operation::Union;
    BlendMode tail_pick_blend = BlendMode::None;
    float tail_pick_k = 0.0f;
    std::vector<TailPickEntry> tail_pick_entries;

    std::shared_ptr<const sdf::BrickProgram> cached_pick_prog;
    bool pick_prog_stale = true;
    uint32_t cached_pick_base_edit_count = 0;
    uint64_t pick_prog_rebuilds = 0;

    void ensure_base_pick_program() {
        constexpr float slab_band = 1.5f;
        if (tail_pick_active && has_stroke_base_lod) {
            if (!cached_pick_prog || pick_prog_stale ||
                cached_pick_base_edit_count != tail_pick_base_edit_offset) {
                cached_pick_prog = std::make_shared<sdf::BrickProgram>(
                    stroke_base_lod.edits, stroke_base_lod.instructions,
                    slab_band, sdf::CullingMode::ConservativeAll);
                cached_pick_base_edit_count = tail_pick_base_edit_offset;
                pick_prog_stale = false;
                ++pick_prog_rebuilds;
            }
            return;
        }
        if (pick_prog_stale || !cached_pick_prog) {
            cached_pick_prog = std::make_shared<sdf::BrickProgram>(
                synced_scene.world_edits, synced_scene.instructions,
                slab_band, sdf::CullingMode::ConservativeAll);
            cached_pick_base_edit_count = static_cast<uint32_t>(synced_scene.world_edits.size());
            pick_prog_stale = false;
            ++pick_prog_rebuilds;
        }
    }

    TailPickSpan current_tail_span() const noexcept {
        if (!tail_pick_active || tail_pick_entries.empty()) return {};
        return TailPickSpan{true, tail_pick_op, tail_pick_blend, tail_pick_k, tail_pick_entries};
    }

    explicit Impl(const CreateParams& p) : params(p), swapchain(p.dxgi_swapchain) {
        scene_config.max_coarse_bricks = std::max(64u, p.max_coarse_bricks);
        scene_config.min_coarse_level = std::min(p.min_coarse_level, 10u);
        scene_config.max_coarse_level = std::max(scene_config.min_coarse_level, std::min(p.max_coarse_level, 10u));
        scene_config.min_lod_level = std::min(p.min_lod_level, 10u);
        scene_config.domain_pad_mm = p.coarse_domain_pad_mm;

        sdf_lod::LodRendererOptions opt{};
        opt.max_bake_per_frame = p.max_bake_per_frame;
        opt.evict_target_free_slots = p.evict_target_free_slots;
        opt.non_blocking_frames = p.non_blocking_frames;
        opt.slot_shift_x = p.atlas_slot_shift_x;
        opt.slot_shift_y = p.atlas_slot_shift_y;
        opt.slot_count_z = p.atlas_slot_count_z;
        opt.meta_pool_cap = p.meta_pool_cap;
        opt.hash_table_pow2 = p.hash_table_pow2;
        opt.token_arena_words = p.token_arena_words;
        const uint32_t w = std::max(1u, p.initial_width);
        const uint32_t h = std::max(1u, p.initial_height);
        if (p.d3d12_device && p.d3d12_queue) {
            renderer = std::make_unique<sdf_lod::LodFp32Renderer>(
                static_cast<ID3D12Device*>(p.d3d12_device),
                static_cast<ID3D12CommandQueue*>(p.d3d12_queue),
                w, h, opt);
        } else {
            renderer = std::make_unique<sdf_lod::LodFp32Renderer>(w, h, opt);
        }
        renderer->force_min_lod_level(p.min_lod_level);
    }

    BenchGpuBudget* budget_ptr() const noexcept {
        return static_cast<BenchGpuBudget*>(params.gpu_budget);
    }

    void record_cmd(HistoryCmd cmd) {
        external_compiled_active = false;
        undo_stack.push_back(std::move(cmd));
        redo_stack.clear();
        doc_dirty = true;
    }

    static Transform compute_group_world_transform(const DocState& doc, GroupID gid) {
        std::vector<GroupID> chain;
        GroupID cur = gid;
        while (cur != kRootGroup) {
            const auto it = doc.groups.find(cur);
            if (it == doc.groups.end()) break;
            chain.push_back(cur);
            cur = it->second.parent_id;
        }
        Transform acc{};
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
            acc = compose_transform(acc, doc.groups.at(*it).local_transform);
        }
        return acc;
    }

    static Result<void> validate_group_subtree_transforms(const DocState& doc, GroupID gid, const Transform& world_tr) {
        if (const auto ok = validate_transform(world_tr); !ok) {
            return Result<void>::Err("Composed world transform degraded: " + ok.error());
        }
        const auto git = doc.groups.find(gid);
        if (git == doc.groups.end()) return Result<void>::Ok();
        for (const auto& ch : git->second.children) {
            if (!ch.is_group) {
                const auto eit = doc.edits.find(ch.id);
                if (eit == doc.edits.end()) continue;
                const Transform ew = compose_transform(world_tr, eit->second.desc.transform);
                if (const auto ok = validate_transform(ew); !ok) {
                    return Result<void>::Err("Composed edit world transform degraded: " + ok.error());
                }
            } else {
                const auto cit = doc.groups.find(ch.id);
                if (cit == doc.groups.end()) continue;
                const Transform cw = compose_transform(world_tr, cit->second.local_transform);
                if (const auto ok = validate_group_subtree_transforms(doc, ch.id, cw); !ok) {
                    return ok;
                }
            }
        }
        return Result<void>::Ok();
    }

    static void apply_cmd_forward(DocState& st, const HistoryCmd& cmd) {
        std::visit([&](const auto& c) {
            using T = std::decay_t<decltype(c)>;
            if constexpr (std::is_same_v<T, AddEditCmd>) {
                st.edits.emplace(c.rec.id, c.rec);
                auto& ch = st.groups.at(c.rec.parent_group_id).children;
                ch.insert(ch.begin() + static_cast<ptrdiff_t>(std::min(c.child_index, ch.size())),
                          ChildRef{false, c.rec.id});
            } else if constexpr (std::is_same_v<T, ModifyEditCmd>) {
                st.edits.at(c.id).desc = c.after;
            } else if constexpr (std::is_same_v<T, RemoveEditCmd>) {
                auto& ch = st.groups.at(c.rec.parent_group_id).children;
                std::erase_if(ch, [&](const ChildRef& r) { return !r.is_group && r.id == c.rec.id; });
                st.edits.erase(c.rec.id);
            } else if constexpr (std::is_same_v<T, BeginGroupCmd>) {
                st.groups.emplace(c.group.id, c.group);
                auto& ch = st.groups.at(c.group.parent_id).children;
                ch.insert(ch.begin() + static_cast<ptrdiff_t>(std::min(c.child_index, ch.size())),
                          ChildRef{true, c.group.id});
                st.open_stack.push_back(c.group.id);
                st.last_group_id = std::max(st.last_group_id, c.group.id);
            } else if constexpr (std::is_same_v<T, EndGroupCmd>) {
                if (!st.open_stack.empty() && st.open_stack.back() == c.group_id) {
                    st.open_stack.pop_back();
                }
            } else if constexpr (std::is_same_v<T, SetGroupTransformCmd>) {
                st.groups.at(c.group_id).local_transform = c.after;
            } else if constexpr (std::is_same_v<T, AddStrokeCmd>) {
                st.groups.emplace(c.group.id, c.group);
                auto& ch = st.groups.at(c.group.parent_id).children;
                ch.insert(ch.begin() + static_cast<ptrdiff_t>(std::min(c.child_index, ch.size())),
                          ChildRef{true, c.group.id});
                for (const auto& seg : c.segments) {
                    st.edits.emplace(seg.id, seg);
                }
                st.last_group_id = std::max(st.last_group_id, c.group.id);
            }
        }, cmd);
    }

    static void apply_cmd_inverse(DocState& st, const HistoryCmd& cmd) {
        std::visit([&](const auto& c) {
            using T = std::decay_t<decltype(c)>;
            if constexpr (std::is_same_v<T, AddEditCmd>) {
                auto& ch = st.groups.at(c.rec.parent_group_id).children;
                std::erase_if(ch, [&](const ChildRef& r) { return !r.is_group && r.id == c.rec.id; });
                st.edits.erase(c.rec.id);
            } else if constexpr (std::is_same_v<T, ModifyEditCmd>) {
                st.edits.at(c.id).desc = c.before;
            } else if constexpr (std::is_same_v<T, RemoveEditCmd>) {
                st.edits.emplace(c.rec.id, c.rec);
                auto& ch = st.groups.at(c.rec.parent_group_id).children;
                ch.insert(ch.begin() + static_cast<ptrdiff_t>(std::min(c.child_index, ch.size())),
                          ChildRef{false, c.rec.id});
            } else if constexpr (std::is_same_v<T, BeginGroupCmd>) {
                if (!st.open_stack.empty() && st.open_stack.back() == c.group.id) {
                    st.open_stack.pop_back();
                }
                auto& ch = st.groups.at(c.group.parent_id).children;
                std::erase_if(ch, [&](const ChildRef& r) { return r.is_group && r.id == c.group.id; });
                st.groups.erase(c.group.id);
                st.last_group_id = c.prev_last_group_id;
            } else if constexpr (std::is_same_v<T, EndGroupCmd>) {
                st.open_stack.push_back(c.group_id);
            } else if constexpr (std::is_same_v<T, SetGroupTransformCmd>) {
                st.groups.at(c.group_id).local_transform = c.before;
            } else if constexpr (std::is_same_v<T, AddStrokeCmd>) {
                auto& ch = st.groups.at(c.group.parent_id).children;
                std::erase_if(ch, [&](const ChildRef& r) { return r.is_group && r.id == c.group.id; });
                for (const auto& seg : c.segments) {
                    st.edits.erase(seg.id);
                }
                st.groups.erase(c.group.id);
                st.last_group_id = c.prev_last_group_id;
            }
        }, cmd);
    }

    static EditDesc make_round_cone_desc(const StrokeSample& s0,
                                           const StrokeSample& s1,
                                           const EditMaterial& mat = {}) {
        const float mx = 0.5f * (float(s0.position.x) + float(s1.position.x));
        const float my = 0.5f * (float(s0.position.y) + float(s1.position.y));
        const float mz = 0.5f * (float(s0.position.z) + float(s1.position.z));
        EditDesc desc{};
        desc.type = PrimitiveType::RoundCone;
        desc.op = Operation::Union;
        desc.blend = BlendMode::None;
        desc.blend_radius_k = 0.0f;
        desc.transform.position[0] = mx;
        desc.transform.position[1] = my;
        desc.transform.position[2] = mz;
        desc.params[0] = float(s0.position.x) - mx;
        desc.params[1] = float(s0.position.y) - my;
        desc.params[2] = float(s0.position.z) - mz;
        desc.params[3] = float(s1.position.x) - mx;
        desc.params[4] = float(s1.position.y) - my;
        desc.params[5] = float(s1.position.z) - mz;
        desc.params[6] = s0.radius_mm;
        desc.params[7] = s1.radius_mm;
        desc.material = mat;
        return desc;
    }

    static std::optional<sdf::Bounds3> expand_box_opt(const std::optional<sdf::Bounds3>& b, float k) {
        if (!b || k <= 0.0f) return b;
        sdf::Bounds3 out = *b;
        for (int a = 0; a < 3; ++a) {
            out.lower[a] -= k;
            out.upper[a] += k;
        }
        return out;
    }

    void sync_scene_to_gpu() {
        if (!doc_dirty && has_gpu_scene && !need_merge_tail_to_base) return;
        const auto t_start = Clock::now();
        const bool sync_wait = !params.non_blocking_frames && params.wait_on_edit_sync;

        // Если в пустой сцене начат мазок, поднимаем лёгкую пустую грубую сетку вокруг первых сэмплов с запасом +32мм.
        if (!has_gpu_scene && active_stroke.active && !active_stroke.segments.empty()) {
            sdf::Bounds3 est_dom{};
            bool have = false;
            for (const auto& seg : active_stroke.segments) {
                Edit we = desc_to_world_edit(seg.desc, Transform{}, active_stroke.group_id);
                if (const auto b = sdf::edit_influence_bounds0(we)) {
                    if (!have) { est_dom = *b; have = true; }
                    else {
                        for (int a = 0; a < 3; ++a) {
                            est_dom.lower[a] = std::min(est_dom.lower[a], b->lower[a]);
                            est_dom.upper[a] = std::max(est_dom.upper[a], b->upper[a]);
                        }
                    }
                }
            }
            if (have) {
                sdf_lod::LodSceneConfig seed_cfg = scene_config;
                seed_cfg.domain_pad_mm = std::max(scene_config.domain_pad_mm, 32.0f);
                Edit seed_dummy{};
                seed_dummy.type = PrimitiveType::Box;
                seed_dummy.op = Operation::Union;
                seed_dummy.transform.position[0] = 0.5f * (est_dom.lower[0] + est_dom.upper[0]);
                seed_dummy.transform.position[1] = 0.5f * (est_dom.lower[1] + est_dom.upper[1]);
                seed_dummy.transform.position[2] = 0.5f * (est_dom.lower[2] + est_dom.upper[2]);
                seed_dummy.params[0] = std::max(4.0f, est_dom.upper[0] - est_dom.lower[0]);
                seed_dummy.params[1] = std::max(4.0f, est_dom.upper[1] - est_dom.lower[1]);
                seed_dummy.params[2] = std::max(4.0f, est_dom.upper[2] - est_dom.lower[2]);
                const std::array<Edit, 1> dummy_edits{seed_dummy};
                const std::array<sdf::BrickInstruction, 1> dummy_inst{
                    sdf::BrickInstruction{sdf::BrickInstructionKind::Edit, 0u}
                };
                auto grid_lod = sdf_lod::build_lod_scene_data(dummy_edits, dummy_inst, seed_cfg);
                grid_lod.edits.clear();
                grid_lod.instructions.clear();
                grid_lod.all_edit_bounds.clear();
                grid_lod.bvh_bytes.clear();
                grid_lod.bvh_node_count = 0;
                grid_lod.bvh_edit_count = 0;
                grid_lod.bvh_indices_offset = 0;
                grid_lod.bvh_bounds_offset = 0;
                grid_lod.edit_to_seq.clear();
                grid_lod.seq_to_bvh_leaf.clear();
                grid_lod.seq_to_group.clear();
                grid_lod.edit_to_seqs.clear();
                grid_lod.config = scene_config;
                grid_lod.config.domain_pad_mm = seed_cfg.domain_pad_mm;
                renderer->set_scene(grid_lod, budget_ptr());
                has_gpu_scene = true;
                synced_scene = CompiledScene{};
                stroke_base_lod = renderer->scene();
                has_stroke_base_lod = true;
                active_stroke.can_use_tail_path = true;
                active_stroke.base_edit_offset = 0;
                active_stroke.base_inst_offset = 0;
                active_stroke.base_group_offset = 0;
                cached_pick_prog = std::make_shared<sdf::BrickProgram>(
                    std::span<const Edit>{}, std::span<const sdf::BrickInstruction>{},
                    1.5f, sdf::CullingMode::ConservativeAll);
                cached_pick_base_edit_count = 0;
                pick_prog_stale = false;
                tail_pick_entries.clear();
                ++pick_prog_rebuilds;
            }
        }

        // Быстрый путь TailBVH при активном мазке (или однократный долив перед слиянием после end_stroke).
        if (has_gpu_scene && active_stroke.active && active_stroke.can_use_tail_path &&
            has_stroke_base_lod && active_stroke.segments.size() <= 2048u) {
            const size_t prev_cnt = active_stroke.gpu_synced_segment_count;
            const size_t new_cnt = active_stroke.segments.size();
            if (new_cnt == prev_cnt) {
                doc_dirty = false;
                return;
            }

            if (prev_cnt == 0u) {
                sdf::BrickInstruction begin_ins{};
                begin_ins.kind = sdf::BrickInstructionKind::Begin;
                synced_scene.instructions.push_back(begin_ins);

                sdf::BrickInstruction end_ins{};
                end_ins.kind = sdf::BrickInstructionKind::End;
                end_ins.op = active_stroke.desc.op;
                end_ins.blend = active_stroke.desc.blend;
                end_ins.k = active_stroke.desc.blend_radius_k;
                synced_scene.instructions.push_back(end_ins);

                CompiledGroupMeta gm{};
                gm.parent = kRootGroup;
                gm.op = active_stroke.desc.op;
                gm.blend = active_stroke.desc.blend;
                gm.end_k = active_stroke.desc.blend_radius_k;
                gm.ancestor_end_k = 0.0f;
                synced_scene.group_meta.emplace(active_stroke.group_id, gm);
            }

            sdf::DirtyRegion dirty;
            sdf::DirtyRegion seed_dirty;
            const float stroke_k = std::max(0.0f, active_stroke.desc.blend_radius_k);
            auto& gm = synced_scene.group_meta[active_stroke.group_id];
            auto& gvec = synced_scene.group_edit_indices[active_stroke.group_id];

            for (size_t si = prev_cnt; si < new_cnt; ++si) {
                const auto& rec = active_stroke.segments[si];
                const uint32_t idx = static_cast<uint32_t>(synced_scene.world_edits.size());
                Edit we = desc_to_world_edit(rec.desc, Transform{}, active_stroke.group_id);
                synced_scene.world_edits.push_back(we);
                synced_scene.gpu_to_edit_id.push_back(rec.id);
                synced_scene.gpu_to_parent_group.push_back(active_stroke.group_id);
                synced_scene.edit_ancestor_end_k.push_back(stroke_k);
                synced_scene.edit_id_to_gpu.emplace(rec.id, idx);
                gvec.push_back(idx);

                sdf::BrickInstruction ins{};
                ins.kind = sdf::BrickInstructionKind::Edit;
                ins.edit_index = idx;
                synced_scene.instructions.insert(synced_scene.instructions.end() - 1, ins);

                if (const auto b = sdf::edit_influence_bounds0(we)) {
                    seed_dirty.add_box(*b);
                    tail_pick_entries.push_back(TailPickEntry{idx, *b});
                    if (const auto eb = expand_box_opt(b, stroke_k)) {
                        dirty.add_box(*eb);
                    }
                    if (!synced_scene.has_bounds) {
                        synced_scene.domain_bounds = *b;
                        synced_scene.has_bounds = true;
                    } else {
                        for (int a = 0; a < 3; ++a) {
                            synced_scene.domain_bounds.lower[a] = std::min(synced_scene.domain_bounds.lower[a], b->lower[a]);
                            synced_scene.domain_bounds.upper[a] = std::max(synced_scene.domain_bounds.upper[a], b->upper[a]);
                        }
                    }
                    if (!gm.has_bounds) {
                        gm.bounds = *b;
                        gm.has_bounds = true;
                        synced_scene.group_bounds[active_stroke.group_id] = *b;
                    } else {
                        auto& gb = synced_scene.group_bounds[active_stroke.group_id];
                        for (int a = 0; a < 3; ++a) {
                            gm.bounds.lower[a] = std::min(gm.bounds.lower[a], b->lower[a]);
                            gm.bounds.upper[a] = std::max(gm.bounds.upper[a], b->upper[a]);
                            gb.lower[a] = gm.bounds.lower[a];
                            gb.upper[a] = gm.bounds.upper[a];
                        }
                    }
                }
            }

            const auto next_lod = sdf_lod::build_lod_scene_tail(stroke_base_lod, synced_scene.world_edits, synced_scene.instructions);
            const float h_top = sdf_lod::lod_base_spacing_mm * static_cast<float>(1u << next_lod.k_top);
            const bool is_thin = (active_stroke.min_radius_mm < h_top) ||
                                 (active_stroke.desc.seed_target_level != 0xffffffffu);

            sdf_lod::LodTailUpdate tail_up{};
            tail_up.base_edit_offset = active_stroke.base_edit_offset + static_cast<uint32_t>(prev_cnt);
            tail_up.base_inst_offset = active_stroke.base_inst_offset;
            tail_up.base_group_offset = active_stroke.base_group_offset;
            tail_up.mark_subcell_hint = is_thin;
            tail_up.stroke_min_radius_mm = active_stroke.min_radius_mm;
            tail_up.seed_target_level = active_stroke.desc.seed_target_level;
            if (is_thin) {
                tail_up.seed_dirty = seed_dirty;
            }

            const auto inc = renderer->append_edits_tail(next_lod, tail_up, dirty, sync_wait, budget_ptr());
            latest_stats.scene_update_ms = elapsed_ms(t_start);
            latest_stats.cpu_update_ms = inc.cpu_ms;
            latest_stats.invalidate_gpu_ms = inc.invalidate_gpu_ms;
            latest_stats.bake_gpu_ms = inc.bake_gpu_ms;
            latest_stats.edit_to_ready_ms = inc.total_wall_ms;
            latest_stats.dirty_jobs = inc.dirty_jobs;
            latest_stats.dirty_boxes = inc.dirty_boxes;
            latest_stats.select_overflow = inc.select_overflow;
            latest_stats.fell_back_to_full = inc.fell_back_to_full;
            latest_stats.k_top = renderer->scene().k_top;
            latest_stats.coarse_bricks = static_cast<uint32_t>(
                renderer->scene().coarse_grid[0] * renderer->scene().coarse_grid[1] * renderer->scene().coarse_grid[2]);

            if (inc.fell_back_to_full) {
                active_stroke.can_use_tail_path = false;
                has_stroke_base_lod = false;
                need_merge_tail_to_base = false;
                tail_pick_active = false;
                tail_pick_entries.clear();
                pick_prog_stale = true;
            } else {
                need_merge_tail_to_base = true;
                tail_pick_active = true;
                tail_pick_base_edit_offset = active_stroke.base_edit_offset;
                tail_pick_op = active_stroke.desc.op;
                tail_pick_blend = active_stroke.desc.blend;
                tail_pick_k = stroke_k;
                if (!cached_pick_prog || cached_pick_base_edit_count != active_stroke.base_edit_offset) {
                    pick_prog_stale = true;
                }
            }
            active_stroke.gpu_synced_segment_count = new_cnt;
            latest_compiled = synced_scene;
            doc_dirty = false;
            return;
        }

        if (external_compiled_active && !active_stroke.active && need_merge_tail_to_base) {
            CompiledScene next;
            {
                std::lock_guard<std::mutex> lk(cpu_mutex_);
                next = synced_scene;
            }
            commit_compiled_scene(std::move(next), t_start);
            return;
        }

        CompiledScene next;
        {
            std::lock_guard<std::mutex> lk(cpu_mutex_);
            next = compile_doc(doc);
        }
        commit_compiled_scene(std::move(next), t_start);
    }

    void commit_compiled_scene(CompiledScene&& next, Clock::time_point t_start) {
        const bool sync_wait = !params.non_blocking_frames && params.wait_on_edit_sync;

        if (!has_gpu_scene) {
            sdf_lod::LodSceneConfig eff_cfg = scene_config;
            if (active_stroke.active && eff_cfg.domain_pad_mm < 32.0f) {
                eff_cfg.domain_pad_mm = 32.0f;
            }
            const auto lod_scene = sdf_lod::build_lod_scene_data(next.world_edits, next.instructions, eff_cfg);
            const auto sc_stats = renderer->set_scene(lod_scene, budget_ptr());
            has_gpu_scene = true;
            latest_stats.scene_update_ms = elapsed_ms(t_start);
            latest_stats.cpu_update_ms = sc_stats.build_cpu_ms;
            latest_stats.invalidate_gpu_ms = 0.0;
            latest_stats.bake_gpu_ms = sc_stats.coarse_bake_gpu_ms;
            latest_stats.edit_to_ready_ms = latest_stats.scene_update_ms;
            latest_stats.coarse_bricks = sc_stats.coarse_bricks;
            latest_stats.k_top = sc_stats.k_top;
            latest_stats.dirty_jobs = sc_stats.coarse_bricks;
            latest_stats.dirty_boxes = 0u;
            latest_stats.select_overflow = sc_stats.select_overflow;
            latest_stats.fell_back_to_full = true;
            {
                std::lock_guard<std::mutex> lk(cpu_mutex_);
                synced_scene = std::move(next);
                latest_compiled = synced_scene;
                tail_pick_active = false;
                tail_pick_entries.clear();
                pick_prog_stale = true;
                doc_dirty = false;
                need_merge_tail_to_base = false;
                has_stroke_base_lod = false;
            }
            return;
        }

        if (!active_stroke.active && need_merge_tail_to_base) {
            sdf::DirtyRegion dirty = compute_dirty_region(synced_scene, next);
            auto next_lod = sdf_lod::build_lod_scene_data(next.world_edits, next.instructions, scene_config);
            if (next_lod.k_top == renderer->scene().k_top) {
                // Keep expanded coarse domain if previous grid covers new scene (avoids unnecessary coarse re-set).
                bool fits = true;
                for (int a = 0; a < 3; ++a) {
                    if (next_lod.coarse_first[a] < renderer->scene().coarse_first[a] ||
                        next_lod.coarse_first[a] + static_cast<int32_t>(next_lod.coarse_grid[a]) >
                        renderer->scene().coarse_first[a] + static_cast<int32_t>(renderer->scene().coarse_grid[a])) {
                        fits = false;
                    }
                }
                if (fits && renderer->scene().edits.size() == next.world_edits.size()) {
                    next_lod.coarse_first = renderer->scene().coarse_first;
                    next_lod.coarse_grid = renderer->scene().coarse_grid;
                }
            }
            const auto inc = renderer->apply_scene_dirty(next_lod, dirty, sync_wait, budget_ptr());
            latest_stats.scene_update_ms = elapsed_ms(t_start);
            latest_stats.cpu_update_ms = inc.cpu_ms;
            latest_stats.invalidate_gpu_ms = inc.invalidate_gpu_ms;
            latest_stats.bake_gpu_ms = inc.bake_gpu_ms;
            latest_stats.edit_to_ready_ms = inc.total_wall_ms;
            latest_stats.dirty_jobs = inc.dirty_jobs;
            latest_stats.dirty_boxes = inc.dirty_boxes;
            latest_stats.select_overflow = inc.select_overflow;
            latest_stats.fell_back_to_full = inc.fell_back_to_full;
            latest_stats.k_top = renderer->scene().k_top;
            latest_stats.coarse_bricks = static_cast<uint32_t>(
                renderer->scene().coarse_grid[0] * renderer->scene().coarse_grid[1] * renderer->scene().coarse_grid[2]);
            {
                std::lock_guard<std::mutex> lk(cpu_mutex_);
                synced_scene = std::move(next);
                latest_compiled = synced_scene;
                tail_pick_active = false;
                tail_pick_entries.clear();
                pick_prog_stale = true;
                doc_dirty = false;
                need_merge_tail_to_base = false;
                has_stroke_base_lod = false;
            }
            return;
        }

        if (same_topology_and_ops(synced_scene, next)) {
            std::vector<std::pair<uint32_t, Edit>> patches;
            for (uint32_t i = 0; i < static_cast<uint32_t>(next.world_edits.size()); ++i) {
                if (std::memcmp(&synced_scene.world_edits[i], &next.world_edits[i], sizeof(Edit)) != 0) {
                    patches.emplace_back(i, next.world_edits[i]);
                }
            }
            if (!patches.empty()) {
                const auto inc = renderer->update_edits_incremental(patches, sync_wait, budget_ptr());
                latest_stats.scene_update_ms = elapsed_ms(t_start);
                latest_stats.cpu_update_ms = inc.cpu_ms;
                latest_stats.invalidate_gpu_ms = inc.invalidate_gpu_ms;
                latest_stats.bake_gpu_ms = inc.bake_gpu_ms;
                latest_stats.edit_to_ready_ms = inc.total_wall_ms;
                latest_stats.dirty_jobs = inc.dirty_jobs;
                latest_stats.dirty_boxes = inc.dirty_boxes;
                latest_stats.select_overflow = inc.select_overflow;
                latest_stats.fell_back_to_full = inc.fell_back_to_full;
                latest_stats.k_top = renderer->scene().k_top;
                latest_stats.coarse_bricks = static_cast<uint32_t>(
                    renderer->scene().coarse_grid[0] * renderer->scene().coarse_grid[1] * renderer->scene().coarse_grid[2]);
            } else {
                latest_stats.scene_update_ms = 0.0;
                latest_stats.cpu_update_ms = 0.0;
                latest_stats.invalidate_gpu_ms = 0.0;
                latest_stats.bake_gpu_ms = 0.0;
                latest_stats.edit_to_ready_ms = 0.0;
                latest_stats.dirty_jobs = 0u;
                latest_stats.dirty_boxes = 0u;
                latest_stats.select_overflow = 0u;
                latest_stats.fell_back_to_full = false;
            }
            {
                std::lock_guard<std::mutex> lk(cpu_mutex_);
                synced_scene = std::move(next);
                latest_compiled = synced_scene;
                tail_pick_active = false;
                tail_pick_entries.clear();
                if (!patches.empty()) {
                    pick_prog_stale = true;
                }
                doc_dirty = false;
            }
            return;
        }

        const sdf::DirtyRegion dirty = compute_dirty_region(synced_scene, next);
        const auto next_lod = sdf_lod::build_lod_scene_data(next.world_edits, next.instructions, scene_config);
        const auto inc = renderer->apply_scene_dirty(next_lod, dirty, sync_wait, budget_ptr());
        latest_stats.scene_update_ms = elapsed_ms(t_start);
        latest_stats.cpu_update_ms = inc.cpu_ms;
        latest_stats.invalidate_gpu_ms = inc.invalidate_gpu_ms;
        latest_stats.bake_gpu_ms = inc.bake_gpu_ms;
        latest_stats.edit_to_ready_ms = inc.total_wall_ms;
        latest_stats.dirty_jobs = inc.dirty_jobs;
        latest_stats.dirty_boxes = inc.dirty_boxes;
        latest_stats.select_overflow = inc.select_overflow;
        latest_stats.fell_back_to_full = inc.fell_back_to_full;
        latest_stats.k_top = renderer->scene().k_top;
        latest_stats.coarse_bricks = static_cast<uint32_t>(
            renderer->scene().coarse_grid[0] * renderer->scene().coarse_grid[1] * renderer->scene().coarse_grid[2]);
        {
            std::lock_guard<std::mutex> lk(cpu_mutex_);
            synced_scene = std::move(next);
            latest_compiled = synced_scene;
            tail_pick_active = false;
            tail_pick_entries.clear();
            pick_prog_stale = true;
            doc_dirty = false;
        }
    }

    void record_step_stats(const sdf_lod::LodStepStats& fstats) {
        latest_stats.evict_gpu_ms = fstats.evict_gpu_ms;
        latest_stats.render_gpu_ms = fstats.render_gpu_ms;
        latest_stats.stream_gpu_ms = fstats.stream_gpu_ms;
        latest_stats.error_gpu_ms = fstats.error_gpu_ms;
        latest_stats.present_gpu_ms = fstats.present_gpu_ms;
        if (params.non_blocking_frames) {
            latest_stats.invalidate_gpu_ms = fstats.last_invalidate_gpu_ms;
            latest_stats.bake_gpu_ms = fstats.last_bake_gpu_ms;
        }
        latest_stats.accepted_bakes = fstats.accepted_bakes;
        latest_stats.raw_requests = fstats.raw_requests;
        latest_stats.has_pending = fstats.has_pending;
        latest_stats.free_slots = fstats.free_slots;
        latest_stats.max_atlas_slots = fstats.max_atlas_slots;
        latest_stats.free_meta = fstats.free_meta;
        latest_stats.max_meta_pool = fstats.max_meta_pool;
        latest_stats.tombstones = fstats.tombstones;
        latest_stats.error_checked = fstats.error_checked;
        latest_stats.error_within_half = fstats.error_within_half;
        if (fstats.select_overflow != 0u) {
            latest_stats.select_overflow = fstats.select_overflow;
        }
        latest_stats.path_spp = fstats.path_spp;
        latest_stats.oidn_applied = fstats.oidn_applied;
    }
};

Engine::Engine(const CreateParams& params) : impl_(std::make_unique<Impl>(params)) {}
Engine::~Engine() = default;
Engine::Engine(Engine&&) noexcept = default;
Engine& Engine::operator=(Engine&&) noexcept = default;

Result<Engine::EditID> Engine::add_edit(const EditDesc& desc) {
    std::lock_guard<std::mutex> lk(impl_->cpu_mutex_);
    if (impl_->active_stroke.active) {
        return Result<EditID>::Err("Cannot add_edit while a stroke is active");
    }
    if (impl_->doc.edits.size() >= impl_->params.max_edits) {
        return Result<EditID>::Err("max_edits exceeded");
    }
    const GroupID parent_gid = impl_->doc.open_stack.back();
    if (const auto v = validate_edit_desc(desc, parent_gid != kRootGroup, impl_->params.max_object_size); !v) {
        return Result<EditID>::Err(v.error());
    }
    if (parent_gid != kRootGroup) {
        const Transform pw = Impl::compute_group_world_transform(impl_->doc, parent_gid);
        if (const auto wv = validate_transform(compose_transform(pw, desc.transform)); !wv) {
            return Result<EditID>::Err("Composed edit world transform degraded: " + wv.error());
        }
    }

    const EditID id = impl_->doc.next_edit_id++;
    EditRecord rec{id, parent_gid, desc};
    auto& children = impl_->doc.groups.at(parent_gid).children;
    const size_t insert_idx = children.size();
    AddEditCmd cmd{rec, insert_idx};
    Impl::apply_cmd_forward(impl_->doc, cmd);
    impl_->record_cmd(std::move(cmd));
    return Result<EditID>::Ok(id);
}

Result<void> Engine::modify_edit(EditID id, const EditDesc& desc) {
    std::lock_guard<std::mutex> lk(impl_->cpu_mutex_);
    if (impl_->active_stroke.active) {
        return Result<void>::Err("Cannot modify_edit while a stroke is active");
    }
    const auto it = impl_->doc.edits.find(id);
    if (it == impl_->doc.edits.end()) {
        return Result<void>::Err("EditID does not exist");
    }
    const GroupID parent_gid = it->second.parent_group_id;
    if (const auto v = validate_edit_desc(desc, parent_gid != kRootGroup, impl_->params.max_object_size); !v) {
        return Result<void>::Err(v.error());
    }
    if (parent_gid != kRootGroup) {
        const Transform pw = Impl::compute_group_world_transform(impl_->doc, parent_gid);
        if (const auto wv = validate_transform(compose_transform(pw, desc.transform)); !wv) {
            return Result<void>::Err("Composed edit world transform degraded: " + wv.error());
        }
    }
    ModifyEditCmd cmd{id, it->second.desc, desc};
    Impl::apply_cmd_forward(impl_->doc, cmd);
    impl_->record_cmd(std::move(cmd));
    return Result<void>::Ok();
}

Result<void> Engine::remove_edit(EditID id) {
    std::lock_guard<std::mutex> lk(impl_->cpu_mutex_);
    if (impl_->active_stroke.active) {
        return Result<void>::Err("Cannot remove_edit while a stroke is active");
    }
    const auto it = impl_->doc.edits.find(id);
    if (it == impl_->doc.edits.end()) {
        return Result<void>::Err("EditID does not exist");
    }
    const EditRecord saved = it->second;
    const auto& ch = impl_->doc.groups.at(saved.parent_group_id).children;
    size_t idx = ch.size();
    for (size_t i = 0; i < ch.size(); ++i) {
        if (!ch[i].is_group && ch[i].id == id) {
            idx = i;
            break;
        }
    }
    RemoveEditCmd cmd{saved, idx};
    Impl::apply_cmd_forward(impl_->doc, cmd);
    impl_->record_cmd(std::move(cmd));
    return Result<void>::Ok();
}

Result<void> Engine::begin_group(Transform t) {
    return begin_group(t, Operation::Union, BlendMode::None, 0.0f);
}

Result<void> Engine::begin_group(Transform t, Operation op, BlendMode blend, float blend_k) {
    std::lock_guard<std::mutex> lk(impl_->cpu_mutex_);
    if (impl_->active_stroke.active) {
        return Result<void>::Err("Cannot begin_group while a stroke is active");
    }
    if (impl_->doc.groups.size() >= impl_->params.max_groups + 1u) {
        return Result<void>::Err("max_groups exceeded");
    }
    if (impl_->doc.open_stack.size() > 8u) {
        return Result<void>::Err("Group nesting depth exceeds limit (8)");
    }
    if (const auto ok_tr = validate_transform(t); !ok_tr) {
        return ok_tr;
    }
    if (static_cast<uint32_t>(op) >= static_cast<uint32_t>(Operation::COUNT) ||
        static_cast<uint32_t>(blend) >= static_cast<uint32_t>(BlendMode::COUNT)) {
        return Result<void>::Err("Invalid group operation or blend mode");
    }
    if (!std::isfinite(blend_k) || blend_k < 0.0f || blend_k > 64.0f) {
        return Result<void>::Err("Group blend_k must be finite in [0, 64] mm");
    }
    const GroupID parent_id = impl_->doc.open_stack.back();
    if (parent_id == kRootGroup && (op == Operation::Intersect || op == Operation::Inset)) {
        return Result<void>::Err("Root-level group cannot use Intersect or Inset");
    }
    if (parent_id != kRootGroup) {
        const Transform pw = Impl::compute_group_world_transform(impl_->doc, parent_id);
        if (const auto wv = validate_transform(compose_transform(pw, t)); !wv) {
            return Result<void>::Err("Composed group world transform degraded: " + wv.error());
        }
    }

    const GroupID gid = impl_->doc.next_group_id++;
    const GroupID prev_last = impl_->doc.last_group_id;
    GroupNode g{};
    g.id = gid;
    g.parent_id = parent_id;
    g.local_transform = t;
    g.op = op;
    g.blend = blend;
    g.blend_k = blend_k;
    const size_t insert_idx = impl_->doc.groups.at(parent_id).children.size();
    BeginGroupCmd cmd{std::move(g), insert_idx, prev_last};
    Impl::apply_cmd_forward(impl_->doc, cmd);
    impl_->record_cmd(std::move(cmd));
    return Result<void>::Ok();
}

Result<void> Engine::end_group() {
    std::lock_guard<std::mutex> lk(impl_->cpu_mutex_);
    if (impl_->active_stroke.active) {
        return Result<void>::Err("Cannot end_group while a stroke is active");
    }
    if (impl_->doc.open_stack.size() <= 1u) {
        return Result<void>::Err("No open group to close");
    }
    EndGroupCmd cmd{impl_->doc.open_stack.back()};
    Impl::apply_cmd_forward(impl_->doc, cmd);
    impl_->record_cmd(std::move(cmd));
    return Result<void>::Ok();
}

Result<void> Engine::set_group_transform(uint32_t group_id, Transform t) {
    std::lock_guard<std::mutex> lk(impl_->cpu_mutex_);
    if (impl_->active_stroke.active) {
        return Result<void>::Err("Cannot set_group_transform while a stroke is active");
    }
    if (group_id == kRootGroup) {
        return Result<void>::Err("Cannot set transform on virtual root group 0");
    }
    const auto it = impl_->doc.groups.find(group_id);
    if (it == impl_->doc.groups.end()) {
        return Result<void>::Err("GroupID does not exist");
    }
    if (const auto ok_tr = validate_transform(t); !ok_tr) {
        return ok_tr;
    }
    const Transform parent_w = Impl::compute_group_world_transform(impl_->doc, it->second.parent_id);
    const Transform new_w = compose_transform(parent_w, t);
    if (const auto ok_sub = Impl::validate_group_subtree_transforms(impl_->doc, group_id, new_w); !ok_sub) {
        return ok_sub;
    }
    SetGroupTransformCmd cmd{group_id, it->second.local_transform, t};
    Impl::apply_cmd_forward(impl_->doc, cmd);
    impl_->record_cmd(std::move(cmd));
    return Result<void>::Ok();
}

Result<StrokeID> Engine::begin_stroke(const StrokeDesc& desc) {
    std::unique_lock<std::mutex> lk(impl_->cpu_mutex_);
    if (impl_->active_stroke.active) {
        return Result<StrokeID>::Err("Stroke is already active");
    }
    if (impl_->doc.groups.size() >= impl_->params.max_groups + 1u) {
        return Result<StrokeID>::Err("max_groups exceeded");
    }
    if (impl_->doc.open_stack.size() > 8u) {
        return Result<StrokeID>::Err("Group nesting depth exceeds limit (8)");
    }
    if (static_cast<uint32_t>(desc.op) >= static_cast<uint32_t>(Operation::COUNT) ||
        static_cast<uint32_t>(desc.blend) >= static_cast<uint32_t>(BlendMode::COUNT)) {
        return Result<StrokeID>::Err("Invalid stroke operation or blend mode");
    }
    if (!std::isfinite(desc.blend_radius_k) || desc.blend_radius_k < 0.0f || desc.blend_radius_k > 64.0f) {
        return Result<StrokeID>::Err("Stroke blend_radius_k must be finite in [0, 64] mm");
    }
    if (!std::isfinite(desc.step_ratio) || desc.step_ratio <= 0.0f ||
        !std::isfinite(desc.min_step_mm) || desc.min_step_mm <= 0.0f ||
        !std::isfinite(desc.max_step_mm) || desc.max_step_mm < desc.min_step_mm) {
        return Result<StrokeID>::Err("Invalid stroke step parameters");
    }
    {
        const GroupID parent_id = impl_->doc.open_stack.back();
        if (parent_id == kRootGroup && (desc.op == Operation::Intersect || desc.op == Operation::Inset)) {
            return Result<StrokeID>::Err("Root-level stroke cannot use Intersect or Inset");
        }
    }

    // Гарантируем, что накопленный предыдущий хвост слит в BaseBVH перед началом нового мазка.
    if (impl_->doc_dirty || impl_->need_merge_tail_to_base) {
        lk.unlock();
        impl_->sync_scene_to_gpu();
        lk.lock();
    }
    if (impl_->active_stroke.active) {
        return Result<StrokeID>::Err("Stroke is already active");
    }
    const GroupID parent_id = impl_->doc.open_stack.back();

    const GroupID gid = impl_->doc.next_group_id++;
    const GroupID prev_last = impl_->doc.last_group_id;
    GroupNode g{};
    g.id = gid;
    g.parent_id = parent_id;
    g.op = desc.op;
    g.blend = desc.blend;
    g.blend_k = desc.blend_radius_k;
    auto& parent_children = impl_->doc.groups.at(parent_id).children;
    const size_t insert_idx = parent_children.size();
    impl_->doc.groups.emplace(gid, g);
    parent_children.push_back(ChildRef{true, gid});
    impl_->doc.last_group_id = std::max(impl_->doc.last_group_id, gid);

    auto& st = impl_->active_stroke;
    st = Impl::ActiveStrokeState{};
    st.active = true;
    st.id = impl_->next_stroke_id++;
    st.desc = desc;
    st.group_id = gid;
    st.prev_last_group_id = prev_last;
    st.child_index = insert_idx;

    const bool can_tail = impl_->has_gpu_scene &&
                          (parent_id == kRootGroup) &&
                          (impl_->renderer->scene().tail_bvh_node_count == 0u);
    if (can_tail) {
        impl_->stroke_base_lod = impl_->renderer->scene();
        impl_->has_stroke_base_lod = true;
        st.can_use_tail_path = true;
        st.base_edit_offset = static_cast<uint32_t>(impl_->stroke_base_lod.edits.size());
        st.base_inst_offset = static_cast<uint32_t>(impl_->stroke_base_lod.instructions.size());
        st.base_group_offset = static_cast<uint32_t>(impl_->stroke_base_lod.gpu_groups.size());

        impl_->tail_pick_entries.clear();
        impl_->tail_pick_base_edit_offset = st.base_edit_offset;
        impl_->tail_pick_op = desc.op;
        impl_->tail_pick_blend = desc.blend;
        impl_->tail_pick_k = std::max(0.0f, desc.blend_radius_k);
        impl_->tail_pick_active = true;
        // Freeze/build the base BrickProgram BVH once before tail stroke segments arrive.
        impl_->ensure_base_pick_program();
    } else {
        st.can_use_tail_path = false;
        impl_->has_stroke_base_lod = false;
        impl_->tail_pick_active = false;
        impl_->tail_pick_entries.clear();
    }
    return Result<StrokeID>::Ok(st.id);
}

Result<void> Engine::add_stroke_samples(std::span<const StrokeSample> samples) {
    std::lock_guard<std::mutex> lk(impl_->cpu_mutex_);
    if (!impl_->active_stroke.active) {
        return Result<void>::Err("No active stroke");
    }
    auto& st = impl_->active_stroke;
    auto emit_segment = [&](const StrokeSample& a, const StrokeSample& b) -> Result<void> {
        if (impl_->doc.edits.size() >= impl_->params.max_edits) {
            return Result<void>::Err("max_edits exceeded during stroke");
        }
        const EditDesc desc = Impl::make_round_cone_desc(a, b, st.desc.material);
        const GroupID parent_gid = st.group_id;
        if (const auto v = validate_edit_desc(desc, true, impl_->params.max_object_size); !v) {
            return v;
        }
        const Transform pw = Impl::compute_group_world_transform(impl_->doc, parent_gid);
        if (const auto wv = validate_transform(compose_transform(pw, desc.transform)); !wv) {
            return Result<void>::Err("Composed stroke segment transform degraded: " + wv.error());
        }
        const EditID eid = impl_->doc.next_edit_id++;
        EditRecord rec{eid, parent_gid, desc};
        impl_->doc.edits.emplace(eid, rec);
        impl_->doc.groups.at(parent_gid).children.push_back(ChildRef{false, eid});
        st.segments.push_back(std::move(rec));
        impl_->doc_dirty = true;
        return Result<void>::Ok();
    };

    for (const auto& s : samples) {
        if (!std::isfinite(float(s.position.x)) || !std::isfinite(float(s.position.y)) ||
            !std::isfinite(float(s.position.z)) || !std::isfinite(s.radius_mm) || s.radius_mm <= 0.0f) {
            return Result<void>::Err("Invalid stroke sample position or radius");
        }
        st.raw_samples.push_back(s);
        st.min_radius_mm = std::min(st.min_radius_mm, s.radius_mm);

        if (!st.has_anchor) {
            st.last_anchor = s;
            st.has_anchor = true;
            continue;
        }

        const float dx = float(s.position.x) - float(st.last_anchor.position.x);
        const float dy = float(s.position.y) - float(st.last_anchor.position.y);
        const float dz = float(s.position.z) - float(st.last_anchor.position.z);
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        const float r_min = std::min(st.last_anchor.radius_mm, s.radius_mm);
        const float step_thresh = std::clamp(st.desc.step_ratio * r_min, st.desc.min_step_mm, st.desc.max_step_mm);
        const bool radius_jumped = std::abs(s.radius_mm - st.last_anchor.radius_mm) >= 0.25f * r_min;

        if (dist >= step_thresh || radius_jumped) {
            if (const auto ok = emit_segment(st.last_anchor, s); !ok) {
                return ok;
            }
            st.last_anchor = s;
        }
    }
    return Result<void>::Ok();
}

Result<uint32_t> Engine::end_stroke() {
    std::unique_lock<std::mutex> lk(impl_->cpu_mutex_);
    if (!impl_->active_stroke.active) {
        return Result<uint32_t>::Err("No active stroke to end");
    }
    auto& st = impl_->active_stroke;

    auto emit_tail_seg = [&](const StrokeSample& a, const StrokeSample& b) -> Result<void> {
        if (impl_->doc.edits.size() >= impl_->params.max_edits) {
            return Result<void>::Err("max_edits exceeded during end_stroke");
        }
        const EditDesc desc = Impl::make_round_cone_desc(a, b, st.desc.material);
        if (const auto v = validate_edit_desc(desc, true, impl_->params.max_object_size); !v) {
            return v;
        }
        const Transform pw = Impl::compute_group_world_transform(impl_->doc, st.group_id);
        if (const auto wv = validate_transform(compose_transform(pw, desc.transform)); !wv) {
            return Result<void>::Err("Composed tail stroke segment transform degraded: " + wv.error());
        }
        const EditID eid = impl_->doc.next_edit_id++;
        EditRecord rec{eid, st.group_id, desc};
        impl_->doc.edits.emplace(eid, rec);
        impl_->doc.groups.at(st.group_id).children.push_back(ChildRef{false, eid});
        st.segments.push_back(std::move(rec));
        impl_->doc_dirty = true;
        return Result<void>::Ok();
    };

    if (st.raw_samples.empty()) {
        auto& parent_ch = impl_->doc.groups.at(impl_->doc.groups.at(st.group_id).parent_id).children;
        std::erase_if(parent_ch, [&](const ChildRef& r) { return r.is_group && r.id == st.group_id; });
        impl_->doc.groups.erase(st.group_id);
        impl_->doc.last_group_id = st.prev_last_group_id;
        st.active = false;
        impl_->has_stroke_base_lod = false;
        return Result<uint32_t>::Ok(0u);
    }

    if (st.segments.empty()) {
        if (const auto ok = emit_tail_seg(st.raw_samples.front(), st.raw_samples.back()); !ok) {
            return Result<uint32_t>::Err(ok.error());
        }
    } else if (st.has_anchor) {
        const auto& last = st.raw_samples.back();
        const float dx = float(last.position.x) - float(st.last_anchor.position.x);
        const float dy = float(last.position.y) - float(st.last_anchor.position.y);
        const float dz = float(last.position.z) - float(st.last_anchor.position.z);
        if (std::sqrt(dx * dx + dy * dy + dz * dz) > 1e-3f ||
            std::abs(last.radius_mm - st.last_anchor.radius_mm) > 1e-3f) {
            if (const auto ok = emit_tail_seg(st.last_anchor, last); !ok) {
                return Result<uint32_t>::Err(ok.error());
            }
        }
    }

    // Если остались несинхронизированные сегменты, сразу прогоняем быстрый tail sync + seed до слияния.
    if (impl_->doc_dirty && (!impl_->has_gpu_scene || (st.can_use_tail_path && impl_->has_stroke_base_lod))) {
        lk.unlock();
        impl_->sync_scene_to_gpu();
        lk.lock();
    }

    if (!impl_->active_stroke.active) {
        return Result<uint32_t>::Err("Stroke closed concurrently during end_stroke");
    }

    AddStrokeCmd cmd{};
    cmd.group = impl_->doc.groups.at(st.group_id);
    cmd.segments = st.segments;
    cmd.child_index = st.child_index;
    cmd.prev_last_group_id = st.prev_last_group_id;
    impl_->undo_stack.push_back(HistoryCmd(std::move(cmd)));
    impl_->redo_stack.clear();
    ++impl_->committed_strokes;

    const uint32_t seg_count = static_cast<uint32_t>(st.segments.size());
    st.active = false;
    return Result<uint32_t>::Ok(seg_count);
}

Result<void> Engine::cancel_stroke() {
    std::unique_lock<std::mutex> lk(impl_->cpu_mutex_);
    if (!impl_->active_stroke.active) {
        return Result<void>::Ok();
    }
    auto& st = impl_->active_stroke;
    const bool had_gpu_sync = (st.gpu_synced_segment_count > 0u);
    for (const auto& rec : st.segments) {
        impl_->doc.edits.erase(rec.id);
    }
    if (const auto git = impl_->doc.groups.find(st.group_id); git != impl_->doc.groups.end()) {
        if (const auto pit = impl_->doc.groups.find(git->second.parent_id); pit != impl_->doc.groups.end()) {
            std::erase_if(pit->second.children,
                          [&](const ChildRef& r) { return r.is_group && r.id == st.group_id; });
        }
        impl_->doc.groups.erase(git);
    }
    impl_->doc.last_group_id = st.prev_last_group_id;
    st = Impl::ActiveStrokeState{};
    impl_->has_stroke_base_lod = false;
    impl_->tail_pick_active = false;
    impl_->tail_pick_entries.clear();
    impl_->doc_dirty = had_gpu_sync;
    if (had_gpu_sync) {
        lk.unlock();
        impl_->sync_scene_to_gpu();
    }
    return Result<void>::Ok();
}

bool Engine::has_active_stroke() const noexcept { return impl_->active_stroke.active; }
size_t Engine::active_stroke_raw_sample_count() const noexcept { return impl_->active_stroke.raw_samples.size(); }
size_t Engine::active_stroke_segment_count() const noexcept { return impl_->active_stroke.segments.size(); }
size_t Engine::stroke_count() const noexcept { return impl_->committed_strokes; }

uint32_t Engine::current_group_id() const noexcept {
    return impl_->doc.open_stack.empty() ? kRootGroup : impl_->doc.open_stack.back();
}

uint32_t Engine::last_group_id() const noexcept {
    return impl_->doc.last_group_id;
}

Result<void> Engine::undo() {
    std::lock_guard<std::mutex> lk(impl_->cpu_mutex_);
    if (impl_->active_stroke.active) {
        return Result<void>::Err("Cannot undo while a stroke is active");
    }
    if (impl_->undo_stack.empty()) {
        return Result<void>::Err("Nothing to undo");
    }
    HistoryCmd cmd = std::move(impl_->undo_stack.back());
    impl_->undo_stack.pop_back();
    Impl::apply_cmd_inverse(impl_->doc, cmd);
    impl_->redo_stack.push_back(std::move(cmd));
    impl_->doc_dirty = true;
    return Result<void>::Ok();
}

Result<void> Engine::redo() {
    std::lock_guard<std::mutex> lk(impl_->cpu_mutex_);
    if (impl_->active_stroke.active) {
        return Result<void>::Err("Cannot redo while a stroke is active");
    }
    if (impl_->redo_stack.empty()) {
        return Result<void>::Err("Nothing to redo");
    }
    HistoryCmd cmd = std::move(impl_->redo_stack.back());
    impl_->redo_stack.pop_back();
    Impl::apply_cmd_forward(impl_->doc, cmd);
    impl_->undo_stack.push_back(std::move(cmd));
    impl_->doc_dirty = true;
    return Result<void>::Ok();
}

bool Engine::can_undo() const noexcept { return !impl_->undo_stack.empty(); }
bool Engine::can_redo() const noexcept { return !impl_->redo_stack.empty(); }

namespace {
float eval_selected_cpu_impl(std::span<const Edit> edits,
                           std::span<const sdf::BrickInstruction> sel,
                           float eval_band,
                           const std::array<float, 3>& pt,
                           std::span<const uint32_t> excluded_gpu_edits = {}) {
    const sdf::Vec3 p(pt[0], pt[1], pt[2]);
    const float seed = std::max(1.0e20f, eval_band);
    std::array<float, 9> fields{};
    std::array<bool, 9> valid{};
    unsigned depth = 0u;
    fields[depth] = seed;
    auto apply = [&](Operation op, BlendMode blend, float operand, float k) {
        fields[depth] = sdf::apply_operation(op, blend, fields[depth], operand, k);
        valid[depth] = true;
    };
    for (const auto& ins : sel) {
        switch (ins.kind) {
        case sdf::BrickInstructionKind::Begin:
            if (depth < 8u) {
                ++depth;
                fields[depth] = seed;
                valid[depth] = false;
            }
            break;
        case sdf::BrickInstructionKind::Edit: {
            if (!excluded_gpu_edits.empty() &&
                std::binary_search(excluded_gpu_edits.begin(), excluded_gpu_edits.end(), ins.edit_index)) {
                break;
            }
            const auto& e = edits[ins.edit_index];
            const float operand = sdf::eval_primitive_world_edit(e.type, p, e.transform, e.params, e._pad[2]);
            apply(e.op, e.blend, operand, e.blend_radius_k);
            break;
        }
        case sdf::BrickInstructionKind::End: {
            if (depth > 0u) {
                const float operand = fields[depth];
                const bool child_valid = valid[depth];
                --depth;
                if (child_valid) {
                    apply(ins.op, ins.blend, operand, ins.k);
                }
            }
            break;
        }
        case sdf::BrickInstructionKind::ResetToPositiveBand:
            if (depth > 0u) {
                fields[depth] = seed;
                valid[depth] = false;
            }
            break;
        }
    }
    return std::clamp(fields[0], -eval_band, eval_band);
}

struct TraceSurfaceOutput {
    std::array<float, 3> hp{};
    float3 normal{};
    std::vector<sdf::BrickInstruction> n_sel_instructions;
    float n_sel_eval_band = 8.0f;
};

sdf::SelectedBrickProgram select_with_tail(const sdf::BrickProgram& base_prog,
                                     const TailPickSpan& tail,
                                     const sdf::Bounds3& raw_box) {
    sdf::Bounds3 q_box = raw_box;
    const float tail_k = (tail.active && !tail.entries.empty()) ? std::max(0.0f, tail.blend_k) : 0.0f;
    if (tail_k > 0.0f) {
        for (int a = 0; a < 3; ++a) {
            q_box.lower[a] -= tail_k;
            q_box.upper[a] += tail_k;
        }
    }
    auto sel = base_prog.select_local(q_box);
    if (!tail.active || tail.entries.empty()) {
        return sel;
    }
    std::vector<uint32_t> hit_tail;
    for (const auto& entry : tail.entries) {
        if (entry.bounds0.upper[0] >= q_box.lower[0] && entry.bounds0.lower[0] <= q_box.upper[0] &&
            entry.bounds0.upper[1] >= q_box.lower[1] && entry.bounds0.lower[1] <= q_box.upper[1] &&
            entry.bounds0.upper[2] >= q_box.lower[2] && entry.bounds0.lower[2] <= q_box.upper[2]) {
            hit_tail.push_back(entry.edit_index);
        }
    }
    if (!hit_tail.empty()) {
        sel.instructions.push_back(sdf::BrickInstruction{sdf::BrickInstructionKind::Begin, 0u});
        for (const uint32_t ei : hit_tail) {
            sel.instructions.push_back(sdf::BrickInstruction{sdf::BrickInstructionKind::Edit, ei});
        }
        sel.instructions.push_back(sdf::BrickInstruction{
            sdf::BrickInstructionKind::End, 0u, tail.op, tail.blend, tail.blend_k});
        sel.evaluation_band = std::max(sel.evaluation_band, 1.5f + tail_k) + tail_k;
    }
    return sel;
}

Result<TraceSurfaceOutput> trace_surface_ray(uint32_t x,
                                             uint32_t y,
                                             uint32_t w,
                                             uint32_t h,
                                             const CameraView& cam,
                                             const CompiledScene& sc,
                                             const sdf::BrickProgram& prog,
                                             const TailPickSpan& tail,
                                             std::span<const uint32_t> excluded_gpu_edits = {}) {
    if (x >= w || y >= h) {
        return Result<TraceSurfaceOutput>::Err("Pick pixel coordinates out of bounds");
    }
    if (sc.world_edits.empty()) {
        return Result<TraceSurfaceOutput>::Err("Scene has no active edits");
    }

    const float nx = 2.0f * (static_cast<float>(x) + 0.5f) / static_cast<float>(w) - 1.0f;
    const float ny = 1.0f - 2.0f * (static_cast<float>(y) + 0.5f) / static_cast<float>(h);

    std::array<float, 3> ray_o = cam.eye;
    std::array<float, 3> ray_d = cam.forward;
    if (cam.ortho) {
        for (int a = 0; a < 3; ++a) {
            ray_o[a] += cam.right[a] * (nx * cam.proj_scale_x) + cam.up[a] * (ny * cam.proj_scale_y);
        }
    } else {
        for (int a = 0; a < 3; ++a) {
            ray_d[a] += cam.right[a] * (nx * cam.proj_scale_x) + cam.up[a] * (ny * cam.proj_scale_y);
        }
    }

    const float d_len = std::sqrt(ray_d[0] * ray_d[0] + ray_d[1] * ray_d[1] + ray_d[2] * ray_d[2]);
    if (!(d_len > 1e-8f)) {
        return Result<TraceSurfaceOutput>::Err("Degenerate camera ray");
    }
    const std::array<float, 3> dir{ray_d[0] / d_len, ray_d[1] / d_len, ray_d[2] / d_len};

    sdf::Bounds3 box = sc.domain_bounds;
    const float pad = 2.0f;
    for (int a = 0; a < 3; ++a) {
        box.lower[a] -= pad;
        box.upper[a] += pad;
    }

    float t_enter = 0.0f;
    float t_exit = 0.0f;
    if (!ray_box_intersect(ray_o, dir, box, cam.near_t * d_len, cam.far_t * d_len, &t_enter, &t_exit)) {
        return Result<TraceSurfaceOutput>::Err("Ray missed scene bounds");
    }

    bool hit = false;
    float t_hit = t_enter;
    int total_steps = 0;

    constexpr float slab_len = 12.0f;
    for (float ta = t_enter; ta < t_exit && !hit && total_steps < 4096; ta += slab_len) {
        const float tb = std::min(t_exit, ta + slab_len);
        sdf::Bounds3 seg_box{};
        for (int a = 0; a < 3; ++a) {
            const float pa = ray_o[a] + ta * dir[a];
            const float pb = ray_o[a] + tb * dir[a];
            seg_box.lower[a] = std::min(pa, pb) - 0.5f;
            seg_box.upper[a] = std::max(pa, pb) + 0.5f;
        }
        auto sel = select_with_tail(prog, tail, seg_box);
        if (sel.instructions.empty()) continue;

        float t = ta;
        float t_prev = ta;
        float f_prev = eval_selected_cpu_impl(
            sc.world_edits, sel.instructions, sel.evaluation_band,
            {ray_o[0] + t * dir[0], ray_o[1] + t * dir[1], ray_o[2] + t * dir[2]},
            excluded_gpu_edits);
        if (f_prev <= 0.0f && (cam.allow_void_solid || ta > t_enter + 1e-4f)) {
            hit = true;
            t_hit = t;
            break;
        }
        while (t <= tb && total_steps < 4096) {
            ++total_steps;
            const std::array<float, 3> p{ray_o[0] + t * dir[0], ray_o[1] + t * dir[1], ray_o[2] + t * dir[2]};
            const float f = eval_selected_cpu_impl(sc.world_edits, sel.instructions, sel.evaluation_band, p, excluded_gpu_edits);
            if (f <= 1e-3f && f_prev > 0.0f) {
                float lo = t_prev;
                float hi = t;
                if (f <= 0.0f) {
                    for (int bi = 0; bi < 18; ++bi) {
                        const float mid = 0.5f * (lo + hi);
                        const float fm = eval_selected_cpu_impl(
                            sc.world_edits, sel.instructions, sel.evaluation_band,
                            {ray_o[0] + mid * dir[0], ray_o[1] + mid * dir[1], ray_o[2] + mid * dir[2]},
                            excluded_gpu_edits);
                        if (fm > 0.0f) lo = mid; else hi = mid;
                    }
                    t_hit = 0.5f * (lo + hi);
                } else {
                    t_hit = t;
                }
                hit = true;
                break;
            }
            if (f <= 1e-3f && cam.allow_void_solid) {
                hit = true;
                t_hit = t;
                break;
            }
            t_prev = t;
            f_prev = f;
            const float advance = (f > 0.0f) ? std::max(f * 0.92f, 2e-3f) : std::max(-f * 0.5f, 1e-2f);
            t += advance;
        }
    }

    if (!hit) {
        return Result<TraceSurfaceOutput>::Err("No surface hit at pixel");
    }

    TraceSurfaceOutput out{};
    out.hp = {ray_o[0] + t_hit * dir[0], ray_o[1] + t_hit * dir[1], ray_o[2] + t_hit * dir[2]};

    const float eps_n = 1e-3f;
    sdf::Bounds3 n_box{{out.hp[0] - eps_n * 2.0f, out.hp[1] - eps_n * 2.0f, out.hp[2] - eps_n * 2.0f},
                       {out.hp[0] + eps_n * 2.0f, out.hp[1] + eps_n * 2.0f, out.hp[2] + eps_n * 2.0f}};
    auto n_sel = select_with_tail(prog, tail, n_box);
    const float dx = eval_selected_cpu_impl(sc.world_edits, n_sel.instructions, n_sel.evaluation_band, {out.hp[0] + eps_n, out.hp[1], out.hp[2]}, excluded_gpu_edits) -
                     eval_selected_cpu_impl(sc.world_edits, n_sel.instructions, n_sel.evaluation_band, {out.hp[0] - eps_n, out.hp[1], out.hp[2]}, excluded_gpu_edits);
    const float dy = eval_selected_cpu_impl(sc.world_edits, n_sel.instructions, n_sel.evaluation_band, {out.hp[0], out.hp[1] + eps_n, out.hp[2]}, excluded_gpu_edits) -
                     eval_selected_cpu_impl(sc.world_edits, n_sel.instructions, n_sel.evaluation_band, {out.hp[0], out.hp[1] - eps_n, out.hp[2]}, excluded_gpu_edits);
    const float dz = eval_selected_cpu_impl(sc.world_edits, n_sel.instructions, n_sel.evaluation_band, {out.hp[0], out.hp[1], out.hp[2] + eps_n}, excluded_gpu_edits) -
                     eval_selected_cpu_impl(sc.world_edits, n_sel.instructions, n_sel.evaluation_band, {out.hp[0], out.hp[1], out.hp[2] - eps_n}, excluded_gpu_edits);
    const float n_len = std::sqrt(dx * dx + dy * dy + dz * dz);
    out.normal = (n_len > 1e-9f)
        ? float3(dx / n_len, dy / n_len, dz / n_len)
        : float3(-dir[0], -dir[1], -dir[2]);
    out.n_sel_instructions = std::move(n_sel.instructions);
    out.n_sel_eval_band = n_sel.evaluation_band;
    return Result<TraceSurfaceOutput>::Ok(std::move(out));
}
} // namespace

Result<Engine::PickResult> Engine::pick(uint32_t x, uint32_t y) {
    flush();
    sdf::ScopedContourTable contour_scope(impl_->synced_contours);
    impl_->ensure_base_pick_program();
    const auto tail = impl_->current_tail_span();
    const auto tr = trace_surface_ray(
        x, y, impl_->renderer->width(), impl_->renderer->height(),
        impl_->cam, impl_->synced_scene, *impl_->cached_pick_prog, tail);
    if (!tr.ok()) {
        return Result<PickResult>::Err(tr.error());
    }
    const auto& out = tr.value();
    const auto& sc = impl_->synced_scene;
    const auto& hp = out.hp;
    const sdf::Vec3 hp_vec(hp[0], hp[1], hp[2]);
    const float f_base = eval_selected_cpu_impl(sc.world_edits, out.n_sel_instructions, out.n_sel_eval_band, hp);

    std::vector<uint8_t> seq_carving_ctx(out.n_sel_instructions.size(), 0u);
    {
        std::vector<size_t> begin_stack;
        std::vector<uint8_t> group_is_carve(out.n_sel_instructions.size(), 0u);
        for (size_t i = 0; i < out.n_sel_instructions.size(); ++i) {
            const auto kind = out.n_sel_instructions[i].kind;
            if (kind == sdf::BrickInstructionKind::Begin) {
                begin_stack.push_back(i);
            } else if (kind == sdf::BrickInstructionKind::End && !begin_stack.empty()) {
                const size_t bi = begin_stack.back();
                begin_stack.pop_back();
                const Operation gop = out.n_sel_instructions[i].op;
                if (gop == Operation::Difference || gop == Operation::Inset) {
                    group_is_carve[bi] = 1u;
                }
            }
        }
        uint32_t carve_depth = 0u;
        begin_stack.clear();
        for (size_t i = 0; i < out.n_sel_instructions.size(); ++i) {
            const auto kind = out.n_sel_instructions[i].kind;
            if (kind == sdf::BrickInstructionKind::Begin) {
                begin_stack.push_back(i);
                carve_depth += group_is_carve[i];
            } else if (kind == sdf::BrickInstructionKind::End && !begin_stack.empty()) {
                const size_t bi = begin_stack.back();
                begin_stack.pop_back();
                carve_depth -= group_is_carve[bi];
            } else if (kind == sdf::BrickInstructionKind::Edit && carve_depth > 0u) {
                seq_carving_ctx[i] = 1u;
            }
        }
    }

    EditID best_id = sc.gpu_to_edit_id.front();
    EditID best_replace_id = 0u;
    bool found_carver = false;
    bool found_causal = false;
    bool found_replace_inside = false;
    float best_abs_prim = std::numeric_limits<float>::infinity();
    float best_replace_abs = std::numeric_limits<float>::infinity();
    float best_delta = -1.0f;

    // Operation::Replace is culled from geometric BrickProgram selection, so scan scene instructions directly.
    for (const auto& ins : sc.instructions) {
        if (ins.kind != sdf::BrickInstructionKind::Edit) continue;
        const uint32_t ei = ins.edit_index;
        if (ei >= sc.world_edits.size() || ei >= sc.gpu_to_edit_id.size()) continue;
        const Edit& orig = sc.world_edits[ei];
        if (orig.op != Operation::Replace) continue;
        const float pv = sdf::eval_primitive_world_edit(orig.type, hp_vec, orig.transform, orig.params, orig._pad[2]);
        const float tol = std::max(orig.blend_radius_k, 0.05f);
        if (pv <= 0.0f) {
            found_replace_inside = true;
            best_replace_id = sc.gpu_to_edit_id[ei];
            best_replace_abs = std::abs(pv);
        } else if (!found_replace_inside && pv <= tol && pv <= best_replace_abs + 1e-4f) {
            best_replace_abs = pv;
            best_replace_id = sc.gpu_to_edit_id[ei];
        }
    }

    std::vector<Edit> mod_edits = sc.world_edits;
    for (size_t i = 0; i < out.n_sel_instructions.size(); ++i) {
        const auto& ins = out.n_sel_instructions[i];
        if (ins.kind != sdf::BrickInstructionKind::Edit) continue;
        const uint32_t ei = ins.edit_index;
        const Edit& orig = sc.world_edits[ei];

        if (orig.op == Operation::Replace) continue;

        Edit suppressed = orig;
        suppressed.transform.position[0] += 1.0e5f;
        mod_edits[ei] = suppressed;
        const float f_without = eval_selected_cpu_impl(mod_edits, out.n_sel_instructions, out.n_sel_eval_band, hp);
        mod_edits[ei] = orig;

        const float causal_delta = std::abs(f_without - f_base);
        const float abs_prim =
            std::abs(sdf::eval_primitive_world_edit(orig.type, hp_vec, orig.transform, orig.params, orig._pad[2]));
        const bool is_carver = (seq_carving_ctx[i] != 0u ||
                                orig.op == Operation::Difference || orig.op == Operation::Inset) &&
                               (f_without < -1e-4f);
        if (causal_delta > 1e-4f) {
            if (is_carver) {
                if (!found_carver || abs_prim < best_abs_prim - 1e-5f ||
                    (std::abs(abs_prim - best_abs_prim) <= 1e-5f && causal_delta >= best_delta)) {
                    found_carver = true;
                    found_causal = true;
                    best_abs_prim = abs_prim;
                    best_delta = causal_delta;
                    best_id = sc.gpu_to_edit_id[ei];
                }
            } else if (!found_carver &&
                       (!found_causal || abs_prim < best_abs_prim - 1e-5f ||
                        (std::abs(abs_prim - best_abs_prim) <= 1e-5f && causal_delta > best_delta))) {
                found_causal = true;
                best_abs_prim = abs_prim;
                best_delta = causal_delta;
                best_id = sc.gpu_to_edit_id[ei];
            }
        } else if (!found_causal && abs_prim < best_abs_prim) {
            best_abs_prim = abs_prim;
            best_id = sc.gpu_to_edit_id[ei];
        }
    }

    return Result<PickResult>::Ok(PickResult{
        float3(hp[0], hp[1], hp[2]),
        out.normal,
        best_id,
        best_replace_id,
    });
}

Result<SurfaceHit> Engine::pick_surface_fast(uint32_t x, uint32_t y) {
    if (!impl_->has_gpu_scene) {
        return Result<SurfaceHit>::Err("No synced scene available for fast surface pick");
    }
    sdf::ScopedContourTable contour_scope(impl_->synced_contours);
    impl_->ensure_base_pick_program();
    const auto tail = impl_->current_tail_span();
    const auto tr = trace_surface_ray(
        x, y, impl_->renderer->width(), impl_->renderer->height(),
        impl_->cam, impl_->synced_scene, *impl_->cached_pick_prog, tail);
    if (!tr.ok()) {
        return Result<SurfaceHit>::Err(tr.error());
    }
    const auto& out = tr.value();
    return Result<SurfaceHit>::Ok(SurfaceHit{
        float3(out.hp[0], out.hp[1], out.hp[2]),
        out.normal,
    });
}

Result<SurfaceHit> Engine::pick_surface_excluding(uint32_t x, uint32_t y, std::span<const EditID> excluded_edits) {
    if (excluded_edits.empty()) {
        return pick_surface_fast(x, y);
    }
    if (!impl_->has_gpu_scene) {
        return Result<SurfaceHit>::Err("No synced scene available for surface snap pick");
    }
    sdf::ScopedContourTable contour_scope(impl_->synced_contours);
    impl_->ensure_base_pick_program();
    std::vector<uint32_t> gpu_excl;
    gpu_excl.reserve(excluded_edits.size());
    for (const EditID eid : excluded_edits) {
        if (const auto it = impl_->synced_scene.edit_id_to_gpu.find(eid);
            it != impl_->synced_scene.edit_id_to_gpu.end()) {
            gpu_excl.push_back(it->second);
        }
    }
    std::sort(gpu_excl.begin(), gpu_excl.end());
    gpu_excl.erase(std::unique(gpu_excl.begin(), gpu_excl.end()), gpu_excl.end());

    const auto tail = impl_->current_tail_span();
    const auto tr = trace_surface_ray(
        x, y, impl_->renderer->width(), impl_->renderer->height(),
        impl_->cam, impl_->synced_scene, *impl_->cached_pick_prog, tail, gpu_excl);
    if (!tr.ok()) {
        return Result<SurfaceHit>::Err(tr.error());
    }
    const auto& out = tr.value();
    return Result<SurfaceHit>::Ok(SurfaceHit{
        float3(out.hp[0], out.hp[1], out.hp[2]),
        out.normal,
    });
}

uint64_t Engine::pick_program_rebuild_count() const noexcept {
    return impl_->pick_prog_rebuilds;
}

void Engine::set_camera(const CameraView& cam) { impl_->cam = cam; }
const CameraView& Engine::camera() const noexcept { return impl_->cam; }

void Engine::set_matcap(std::span<const uint8_t> matcap_rgba) {
    impl_->pending_matcap.assign(matcap_rgba.begin(), matcap_rgba.end());
    impl_->has_matcap = !impl_->pending_matcap.empty();
    impl_->renderer->set_matcap(impl_->pending_matcap);
}

void Engine::set_paint_stamps(std::span<const PaintStamp> stamps) {
    static_assert(sizeof(PaintStamp) == sizeof(sdf_lod::PaintStampGPU));
    if (!impl_->renderer) return;
    const auto gpu_span = std::span<const sdf_lod::PaintStampGPU>(
        reinterpret_cast<const sdf_lod::PaintStampGPU*>(stamps.data()), stamps.size());
    impl_->renderer->set_paint_stamps(gpu_span);
}

uint32_t Engine::paint_stamp_count() const noexcept {
    return impl_->renderer ? impl_->renderer->paint_stamp_count() : 0u;
}

void Engine::set_materials(std::span<const MaterialShaderDesc> materials) {
    if (!impl_->renderer) return;
    std::vector<sdf_lod::MaterialGPU> gpu;
    gpu.reserve(materials.size());
    for (const auto& m : materials) {
        sdf_lod::MaterialGPU gm{};
        gm.shader_type = static_cast<uint32_t>(m.shader_type);
        gm.proc_mode = static_cast<uint32_t>(m.proc_mode);
        gm.flags = m.flags;
        gm.ior = m.ior;
        gm.roughness = m.roughness;
        gm.metallic = m.metallic;
        gm.emission = m.emission;
        gm.coat_weight = m.coat_weight;
        gm.coat_roughness = m.coat_roughness;
        gm.sss_radius = m.sss_radius;
        gm.proc_scale = m.proc_scale;
        gm.proc_strength = m.proc_strength;
        gm.proc_detail = m.proc_detail;
        gm.bump_strength = m.bump_strength;
        gm.edge_wear = m.edge_wear;
        gm.cavity_strength = m.cavity_strength;
        gm.sec_r = m.secondary_rgb[0];
        gm.sec_g = m.secondary_rgb[1];
        gm.sec_b = m.secondary_rgb[2];
        gm.sec_rough_delta = m.sec_rough_delta;
        gm.tint_r = m.tint_rgb[0];
        gm.tint_g = m.tint_rgb[1];
        gm.tint_b = m.tint_rgb[2];
        gm.spec_tint = m.spec_tint;
        gm.proc_offset_x = m.proc_offset[0];
        gm.proc_offset_y = m.proc_offset[1];
        gm.proc_offset_z = m.proc_offset[2];
        gm.proc_warp = m.proc_warp;
        gm.albedo_r = m.albedo_rgb[0];
        gm.albedo_g = m.albedo_rgb[1];
        gm.albedo_b = m.albedo_rgb[2];
        gm.albedo_override = m.albedo_override;
        gpu.push_back(gm);
    }
    impl_->renderer->set_materials(gpu);
}

uint32_t Engine::material_count() const noexcept {
    return impl_->renderer ? impl_->renderer->material_count() : 0u;
}

void Engine::set_contours(std::span<const ContourSegGPU> contours) {
    impl_->synced_contours.assign(contours.begin(), contours.end());
    if (impl_->renderer) {
        impl_->renderer->set_contours(contours);
    }
    impl_->pick_prog_stale = true;
}

uint32_t Engine::contour_count() const noexcept {
    return static_cast<uint32_t>(impl_->synced_contours.size());
}

void Engine::set_swapchain(void* dxgi_swapchain) noexcept {
    impl_->swapchain = dxgi_swapchain;
}

void Engine::set_diagnostic_capture(bool enabled) noexcept {
    impl_->params.diagnostic_capture = enabled;
}

void Engine::set_debug_view(DebugView mode) { impl_->debug_view = mode; }
DebugView Engine::debug_view() const noexcept { return impl_->debug_view; }

void Engine::set_render_env(const RenderEnvDesc& env) {
    impl_->render_env = env;
    if (impl_->renderer) {
        impl_->renderer->set_render_env(env);
        impl_->latest_stats.path_spp = impl_->renderer->path_sample_count();
        if (impl_->latest_stats.path_spp == 0u || env.use_oidn == 0u) {
            impl_->latest_stats.oidn_applied = false;
        }
    }
}

const RenderEnvDesc& Engine::render_env() const noexcept {
    return impl_->renderer ? impl_->renderer->render_env() : impl_->render_env;
}

void Engine::reset_path_accumulation() {
    if (impl_->renderer) {
        impl_->renderer->reset_path_accumulation();
    }
    impl_->latest_stats.path_spp = 0u;
    impl_->latest_stats.oidn_applied = false;
}

uint32_t Engine::path_sample_count() const noexcept {
    return impl_->renderer ? impl_->renderer->path_sample_count() : 0u;
}

bool Engine::load_ibl_hdr(const std::filesystem::path& path, std::string* out_error) {
    uint32_t w = 0u, h = 0u;
    std::vector<float> rgba;
    if (!load_radiance_hdr(path, w, h, rgba, out_error)) {
        return false;
    }
    set_ibl_rgba32f(w, h, rgba);
    return true;
}

void Engine::set_ibl_rgba32f(uint32_t width, uint32_t height, std::span<const float> rgba32f) {
    if (impl_->renderer) {
        impl_->renderer->set_ibl_texture(width, height, rgba32f);
    }
}

bool Engine::run_oidn_denoise(std::string* out_error) {
    if (!impl_->renderer) {
        if (out_error) *out_error = "Renderer is not initialized";
        return false;
    }
    if (!impl_->oidn.ensure_loaded(out_error)) {
        return false;
    }
    if (impl_->params.non_blocking_frames) {
        impl_->renderer->wait_idle();
    }
    const uint32_t spp_tag = impl_->renderer->path_sample_count();
    uint32_t w = 0u, h = 0u;
    std::vector<float> col, alb, nrm;
    if (!impl_->renderer->readback_path_aux_buffers(w, h, col, alb, nrm)) {
        if (out_error) *out_error = "No progressive path render buffers available";
        return false;
    }
    std::vector<float> denoised;
    if (!impl_->oidn.denoise_rgb32f(w, h, col, alb, nrm, denoised, out_error)) {
        return false;
    }
    if (!impl_->renderer->upload_oidn_denoised(w, h, denoised, spp_tag)) {
        impl_->latest_stats.path_spp = impl_->renderer->path_sample_count();
        impl_->latest_stats.oidn_applied = false;
        if (out_error) *out_error = "OIDN upload skipped due to resize or accumulation reset";
        return false;
    }
    impl_->latest_stats.path_spp = impl_->renderer->path_sample_count();
    impl_->latest_stats.oidn_applied = (impl_->render_env.use_oidn != 0u);
    return true;
}

bool Engine::oidn_available() noexcept {
    return impl_->oidn.ensure_loaded(nullptr);
}

std::string Engine::oidn_status() noexcept {
    impl_->oidn.ensure_loaded(nullptr);
    return impl_->oidn.status_text();
}

void Engine::flush() {
    impl_->sync_scene_to_gpu();
}

void Engine::wait_idle() {
    impl_->renderer->wait_idle();
}

void Engine::render(uint32_t width, uint32_t height) {
    if (width == 0u || height == 0u) {
        throw std::invalid_argument("Engine::render requires non-zero dimensions");
    }
    impl_->renderer->resize(width, height);
    impl_->sync_scene_to_gpu();
    if (impl_->has_gpu_scene && impl_->renderer->consume_pending_full_rebuild()) {
        const auto rebuilt = sdf_lod::build_lod_scene_data(
            impl_->synced_scene.world_edits, impl_->synced_scene.instructions, impl_->scene_config);
        impl_->renderer->set_scene(rebuilt, impl_->budget_ptr());
        impl_->latest_stats.fell_back_to_full = true;
    }
    const bool want_diag = impl_->params.diagnostic_capture || impl_->cam.run_error_pass;
    const auto lod_cam = to_lod_cam(impl_->cam, impl_->debug_view);
    const auto st = impl_->params.non_blocking_frames
        ? impl_->renderer->render_step_async(lod_cam, want_diag, false, nullptr, impl_->budget_ptr())
        : impl_->renderer->render_step(lod_cam, want_diag, false, nullptr, impl_->budget_ptr());
    impl_->record_step_stats(st);
}

uint32_t Engine::converge(uint32_t width, uint32_t height, uint32_t max_steps) {
    if (width == 0u || height == 0u) {
        throw std::invalid_argument("Engine::converge requires non-zero dimensions");
    }
    impl_->renderer->resize(width, height);
    impl_->sync_scene_to_gpu();
    if (impl_->params.non_blocking_frames) {
        impl_->renderer->wait_idle();
    }
    const auto lod_cam = to_lod_cam(impl_->cam, impl_->debug_view);
    sdf_lod::LodStepStats st{};
    const uint32_t steps = impl_->renderer->converge(lod_cam, max_steps, &st, impl_->budget_ptr());
    impl_->record_step_stats(st);
    return steps;
}

void Engine::run_error_sweep_16() {
    impl_->sync_scene_to_gpu();
    const auto lod_cam = to_lod_cam(impl_->cam, impl_->debug_view);
    const auto st = impl_->renderer->run_error_sweep_16(lod_cam, impl_->budget_ptr());
    impl_->record_step_stats(st);
}

void Engine::present() {
    if (!impl_->swapchain) {
        return;
    }
    if (impl_->params.non_blocking_frames) {
        impl_->renderer->present_async(static_cast<IDXGISwapChain3*>(impl_->swapchain));
        return;
    }
    double pms = 0.0;
    impl_->renderer->present(static_cast<IDXGISwapChain3*>(impl_->swapchain), &pms, impl_->budget_ptr());
    impl_->latest_stats.present_gpu_ms = pms;
}

void* Engine::d3d12_output_texture() const noexcept {
    return impl_->renderer ? impl_->renderer->output_texture() : nullptr;
}

uint64_t Engine::output_generation() const noexcept {
    return impl_->renderer ? impl_->renderer->output_generation() : 0ull;
}

uint32_t Engine::output_width() const noexcept {
    return impl_->renderer ? impl_->renderer->width() : 0u;
}

uint32_t Engine::output_height() const noexcept {
    return impl_->renderer ? impl_->renderer->height() : 0u;
}

void Engine::transition_output_for_ui_read(void* d3d12_graphics_cmd_list) {
    if (!impl_->renderer || !d3d12_graphics_cmd_list) return;
    impl_->renderer->transition_output_for_ui_read(static_cast<ID3D12GraphicsCommandList*>(d3d12_graphics_cmd_list));
}

void* Engine::d3d12_diag_buffer() const noexcept {
    return impl_->renderer ? impl_->renderer->diag_buffer() : nullptr;
}

void Engine::transition_diag_for_ui_read(void* d3d12_graphics_cmd_list) {
    if (!impl_->renderer || !d3d12_graphics_cmd_list) return;
    impl_->renderer->transition_diag_for_ui_read(static_cast<ID3D12GraphicsCommandList*>(d3d12_graphics_cmd_list));
}

CameraView Engine::last_rendered_camera() const noexcept {
    return impl_->renderer ? from_lod_cam(impl_->renderer->last_rendered_camera()) : impl_->cam;
}

uint32_t Engine::last_rendered_width() const noexcept {
    return impl_->renderer ? impl_->renderer->last_rendered_width() : 0u;
}

uint32_t Engine::last_rendered_height() const noexcept {
    return impl_->renderer ? impl_->renderer->last_rendered_height() : 0u;
}

FrameStats Engine::stats() const noexcept {
    if (impl_->renderer && impl_->params.non_blocking_frames) {
        uint32_t in_flight = 0u;
        const auto st = impl_->renderer->latest_stats(true, &in_flight);
        impl_->latest_stats.evict_gpu_ms = st.evict_gpu_ms;
        impl_->latest_stats.render_gpu_ms = st.render_gpu_ms;
        impl_->latest_stats.stream_gpu_ms = st.stream_gpu_ms;
        impl_->latest_stats.error_gpu_ms = st.error_gpu_ms;
        impl_->latest_stats.present_gpu_ms = st.present_gpu_ms;
        impl_->latest_stats.invalidate_gpu_ms = st.last_invalidate_gpu_ms;
        impl_->latest_stats.bake_gpu_ms = st.last_bake_gpu_ms;
        impl_->latest_stats.accepted_bakes = st.accepted_bakes;
        impl_->latest_stats.raw_requests = st.raw_requests;
        impl_->latest_stats.has_pending = st.has_pending;
        impl_->latest_stats.free_slots = st.free_slots;
        impl_->latest_stats.max_atlas_slots = st.max_atlas_slots;
        impl_->latest_stats.free_meta = st.free_meta;
        impl_->latest_stats.max_meta_pool = st.max_meta_pool;
        impl_->latest_stats.tombstones = st.tombstones;
        impl_->latest_stats.error_checked = st.error_checked;
        impl_->latest_stats.error_within_half = st.error_within_half;
        if (st.select_overflow != 0u) {
            impl_->latest_stats.select_overflow = st.select_overflow;
        }
        impl_->latest_stats.in_flight_renders = in_flight;
        impl_->latest_stats.path_spp = st.path_spp;
        impl_->latest_stats.oidn_applied = st.oidn_applied;
    }
    return impl_->latest_stats;
}

void Engine::readback_frame(std::vector<uint8_t>* out_rgba) {
    if (!out_rgba) return;
    if (impl_->params.non_blocking_frames) {
        impl_->renderer->wait_idle();
    }
    impl_->renderer->readback_frame(out_rgba, nullptr);
}

std::vector<std::array<uint32_t, 4>> Engine::test_only_hash_k4_bricks(uint32_t min_level) {
    flush();
    if (impl_->params.non_blocking_frames) {
        impl_->renderer->wait_idle();
    }
    const auto d = impl_->renderer->test_only_hash_k4_bricks(min_level, impl_->budget_ptr());
    std::vector<std::array<uint32_t, 4>> out;
    out.reserve(d.size());
    for (const auto& x : d) {
        out.push_back({x.key_lo, x.key_hi, x.meta_digest, x.voxel_digest});
    }
    return out;
}

Result<EngineProgramSnapshot> Engine::snapshot_program() const {
    std::lock_guard<std::mutex> lk(impl_->cpu_mutex_);
    if (impl_->active_stroke.active) {
        return Result<EngineProgramSnapshot>::Err("Cannot snapshot program while a stroke is active");
    }
    EngineProgramSnapshot snap{};
    if (impl_->external_compiled_active) {
        snap.world_edits = impl_->synced_scene.world_edits;
        snap.instructions = impl_->synced_scene.instructions;
        snap.contours = impl_->synced_contours;
    } else if (impl_->doc_dirty || !impl_->has_gpu_scene) {
        auto cpu_sc = compile_doc(impl_->doc);
        snap.world_edits = std::move(cpu_sc.world_edits);
        snap.instructions = std::move(cpu_sc.instructions);
        snap.contours = impl_->synced_contours;
    } else {
        snap.world_edits = impl_->synced_scene.world_edits;
        snap.instructions = impl_->synced_scene.instructions;
        snap.contours = impl_->synced_contours;
    }
    if (snap.world_edits.empty() || snap.instructions.empty()) {
        return Result<EngineProgramSnapshot>::Err("Cannot snapshot empty Engine scene");
    }
    return Result<EngineProgramSnapshot>::Ok(std::move(snap));
}

Result<ExportObjStats> Engine::export_obj(const std::string& path, const ExportObjOptions& options) {
    if (impl_->active_stroke.active) {
        return Result<ExportObjStats>::Err("Cannot export OBJ while a stroke is active");
    }
    flush();
    if (!impl_->has_gpu_scene || impl_->synced_scene.world_edits.empty() || impl_->synced_scene.instructions.empty()) {
        return Result<ExportObjStats>::Err("Cannot export OBJ from empty Engine scene");
    }
    return export_program_to_obj(
        impl_->synced_scene.world_edits,
        impl_->synced_scene.instructions,
        path,
        options,
        impl_->synced_contours);
}

Result<void> Engine::apply_compiled_scene(const CompiledSceneInput& compiled) {
    if (impl_->active_stroke.active) {
        return Result<void>::Err("Cannot apply_compiled_scene while a stroke is active");
    }
    if (compiled.world_edits.size() != compiled.gpu_to_edit_id.size()) {
        return Result<void>::Err("world_edits and gpu_to_edit_id lengths must match");
    }
    const auto t_start = Clock::now();

    CompiledScene next{};
    next.world_edits.assign(compiled.world_edits.begin(), compiled.world_edits.end());
    next.gpu_to_edit_id.assign(compiled.gpu_to_edit_id.begin(), compiled.gpu_to_edit_id.end());
    next.instructions.assign(compiled.instructions.begin(), compiled.instructions.end());
    next.contours.assign(compiled.contours.begin(), compiled.contours.end());
    next.gpu_to_parent_group.assign(next.world_edits.size(), kRootGroup);
    next.edit_ancestor_end_k.assign(next.world_edits.size(), 0.0f);

    std::vector<GroupID> group_stack;
    std::vector<float> group_k_stack;
    GroupID next_synth_gid = 1u;
    float accum_k = 0.0f;

    for (const auto& ins : next.instructions) {
        if (ins.kind == sdf::BrickInstructionKind::Begin) {
            if (group_stack.size() >= 8u) {
                return Result<void>::Err("Compiled scene exceeds max_group_depth = 8");
            }
            const GroupID parent = group_stack.empty() ? kRootGroup : group_stack.back();
            const GroupID gid = next_synth_gid++;
            CompiledGroupMeta gm{};
            gm.parent = parent;
            gm.ancestor_end_k = accum_k;
            next.group_meta.emplace(gid, gm);
            group_stack.push_back(gid);
            group_k_stack.push_back(0.0f);
        } else if (ins.kind == sdf::BrickInstructionKind::Edit) {
            if (ins.edit_index >= next.world_edits.size()) {
                return Result<void>::Err("Compiled instruction edit_index out of range");
            }
            const uint32_t ei = ins.edit_index;
            const Edit& we = next.world_edits[ei];
            const bool in_group = !group_stack.empty();
            if (const auto v = validate_edit_fields(we.type, we.op, we.blend, we.blend_radius_k,
                                                    we.transform, we.params, in_group,
                                                    impl_->params.max_object_size, true);
                !v) {
                return v;
            }
            const GroupID gid = in_group ? group_stack.back() : kRootGroup;
            next.gpu_to_parent_group[ei] = gid;
            next.edit_ancestor_end_k[ei] = accum_k;
            next.edit_id_to_gpu.emplace(next.gpu_to_edit_id[ei], ei);
            for (const GroupID anc : group_stack) {
                next.group_edit_indices[anc].push_back(ei);
            }
            if (const auto b = sdf::edit_influence_bounds0(we)) {
                if (!next.has_bounds) {
                    next.domain_bounds = *b;
                    next.has_bounds = true;
                } else {
                    for (int a = 0; a < 3; ++a) {
                        next.domain_bounds.lower[a] = std::min(next.domain_bounds.lower[a], b->lower[a]);
                        next.domain_bounds.upper[a] = std::max(next.domain_bounds.upper[a], b->upper[a]);
                    }
                }
                for (const GroupID anc : group_stack) {
                    auto [bit, inserted] = next.group_bounds.emplace(anc, *b);
                    if (!inserted) {
                        for (int a = 0; a < 3; ++a) {
                            bit->second.lower[a] = std::min(bit->second.lower[a], b->lower[a]);
                            bit->second.upper[a] = std::max(bit->second.upper[a], b->upper[a]);
                        }
                    }
                }
            }
        } else if (ins.kind == sdf::BrickInstructionKind::End) {
            if (group_stack.empty()) {
                return Result<void>::Err("Unmatched End instruction in compiled scene");
            }
            if (!std::isfinite(ins.k) || ins.k < 0.0f || ins.k > 64.0f) {
                return Result<void>::Err("Group End blend k must be finite in [0, 64] mm");
            }
            const GroupID gid = group_stack.back();
            group_stack.pop_back();
            group_k_stack.pop_back();
            auto& gm = next.group_meta.at(gid);
            gm.op = ins.op;
            gm.blend = ins.blend;
            gm.end_k = ins.k;
            if (const auto bit = next.group_bounds.find(gid); bit != next.group_bounds.end()) {
                gm.bounds = bit->second;
                gm.has_bounds = true;
            }
        } else {
            return Result<void>::Err("Unsupported BrickInstructionKind in apply_compiled_scene");
        }
    }
    if (!group_stack.empty()) {
        return Result<void>::Err("Unclosed Begin group in compiled scene");
    }
    if (!next.has_bounds) {
        next.domain_bounds = sdf::Bounds3{{-16.0f, -16.0f, -16.0f}, {16.0f, 16.0f, 16.0f}};
    }

    // Backfill parent end_k ancestor allowance accurately now that End tags are known.
    for (auto& [gid, gm] : next.group_meta) {
        float sum = 0.0f;
        GroupID cur = gm.parent;
        while (cur != kRootGroup) {
            const auto it = next.group_meta.find(cur);
            if (it == next.group_meta.end()) break;
            sum += std::max(0.0f, it->second.end_k);
            cur = it->second.parent;
        }
        gm.ancestor_end_k = sum;
    }
    for (size_t ei = 0; ei < next.world_edits.size(); ++ei) {
        float sum = 0.0f;
        GroupID cur = next.gpu_to_parent_group[ei];
        while (cur != kRootGroup) {
            const auto it = next.group_meta.find(cur);
            if (it == next.group_meta.end()) break;
            sum += std::max(0.0f, it->second.end_k);
            cur = it->second.parent;
        }
        next.edit_ancestor_end_k[ei] = sum;
    }

    set_contours(compiled.contours);

    {
        std::lock_guard<std::mutex> lk(impl_->cpu_mutex_);
        impl_->doc = DocState{};
        impl_->doc.next_group_id = next_synth_gid;
        EditID max_eid = 0u;
        for (const EditID eid : next.gpu_to_edit_id) {
            max_eid = std::max(max_eid, eid);
        }
        impl_->doc.next_edit_id = max_eid + 1u;
        impl_->undo_stack.clear();
        impl_->redo_stack.clear();
        impl_->external_compiled_active = true;
        impl_->need_merge_tail_to_base = false;
        impl_->has_stroke_base_lod = false;
        impl_->tail_pick_active = false;
        impl_->tail_pick_entries.clear();

        if (next.world_edits.empty()) {
            impl_->has_gpu_scene = false;
            impl_->synced_scene = std::move(next);
            impl_->latest_compiled = impl_->synced_scene;
            impl_->cached_pick_base_edit_count = 0;
            impl_->pick_prog_stale = true;
            impl_->doc_dirty = false;
            set_paint_stamps(compiled.paint_stamps);
            set_materials(compiled.materials);
            return Result<void>::Ok();
        }
    }

    impl_->commit_compiled_scene(std::move(next), t_start);
    set_paint_stamps(compiled.paint_stamps);
    set_materials(compiled.materials);
    return Result<void>::Ok();
}

size_t Engine::edit_count() const noexcept {
    return impl_->external_compiled_active ? impl_->synced_scene.world_edits.size() : impl_->doc.edits.size();
}
size_t Engine::group_count() const noexcept {
    if (impl_->external_compiled_active) {
        return impl_->synced_scene.group_meta.size();
    }
    return impl_->doc.groups.size() > 0u ? impl_->doc.groups.size() - 1u : 0u;
}
bool Engine::has_pending_edits() const noexcept { return impl_->doc_dirty; }

} // namespace sdf_engine
