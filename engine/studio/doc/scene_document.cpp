#include "scene_document.h"
#include "studio_history.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace sdf_studio::doc {

namespace {

template <typename VecOps>
auto find_op_recursive_impl(VecOps& ops, uint32_t op_id) noexcept
    -> std::conditional_t<std::is_const_v<VecOps>, const CsgOpNode*, CsgOpNode*> {
    for (auto& op : ops) {
        if (op.id == op_id) return &op;
        if (auto* sub = find_op_recursive_impl(op.children, op_id)) {
            return sub;
        }
    }
    return nullptr;
}

bool delete_op_recursive_impl(std::vector<CsgOpNode>& ops, uint32_t op_id) {
    for (auto it = ops.begin(); it != ops.end(); ++it) {
        if (it->id == op_id) {
            ops.erase(it);
            return true;
        }
        if (delete_op_recursive_impl(it->children, op_id)) {
            return true;
        }
    }
    return false;
}

bool move_op_recursive_impl(std::vector<CsgOpNode>& ops, uint32_t op_id, int delta) {
    for (size_t i = 0; i < ops.size(); ++i) {
        if (ops[i].id == op_id) {
            const int target = static_cast<int>(i) + delta;
            if (target < 0 || target >= static_cast<int>(ops.size()) || target == static_cast<int>(i)) {
                return false;
            }
            std::swap(ops[i], ops[static_cast<size_t>(target)]);
            return true;
        }
        if (move_op_recursive_impl(ops[i].children, op_id, delta)) {
            return true;
        }
    }
    return false;
}

bool duplicate_op_recursive_impl(SceneDocument& doc, std::vector<CsgOpNode>& ops, uint32_t op_id, uint32_t* out_new_op_id) {
    for (size_t i = 0; i < ops.size(); ++i) {
        if (ops[i].id == op_id) {
            CsgOpNode copy = ops[i];
            reallocate_op_ids(doc, copy);
            if (!copy.name.empty()) copy.name += "_copy";
            const uint32_t new_id = copy.id;
            ops.insert(ops.begin() + static_cast<ptrdiff_t>(i + 1u), std::move(copy));
            if (out_new_op_id) *out_new_op_id = new_id;
            return true;
        }
        if (duplicate_op_recursive_impl(doc, ops[i].children, op_id, out_new_op_id)) {
            return true;
        }
    }
    return false;
}

std::array<float, 9> rot_x_cols(float rad) {
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    return {
        1.0f, 0.0f, 0.0f,
        0.0f, c,    s,
        0.0f, -s,   c,
    };
}

} // namespace

CsgOpNode make_basic_op(SceneDocument& doc, const std::string& prim_type, const std::string& mode) {
    CsgOpNode op{};
    op.id = doc.allocate_id();
    op.type = prim_type;
    op.mode = mode;
    if (prim_type == "torus") {
        op.type = "polygon";
        op.op = "torus";
        op.transform.s = {12.0f, 12.0f, 2.5f};
    } else if (prim_type == "sphere") {
        op.transform.s = {8.0f, 8.0f, 8.0f};
    } else if (prim_type == "cylinder") {
        op.transform.s = {7.0f, 7.0f, 10.0f};
    } else if (prim_type == "capsule") {
        op.transform.s = {5.0f, 12.0f, 5.0f};
    } else if (prim_type == "hex_prism") {
        op.transform.s = {8.0f, 8.0f, 6.0f};
        op.has_n_sides = true;
        op.n_sides = 6;
    } else if (prim_type == "link") {
        op.transform.s = {6.0f, 10.0f, 2.5f};
    } else if (prim_type == "coin") {
        op.transform.s = {9.0f, 9.0f, 2.5f};
    } else if (prim_type == "stretched_cylinder") {
        op.transform.s = {12.0f, 6.0f, 6.0f};
    } else if (prim_type == "bicapsule") {
        op.transform.s = {5.5f, 5.5f, 12.0f};
        op.has_cone_pct = true;
        op.cone_pct = 0.45f;
    } else if (prim_type == "round_cone") {
        op.transform.s = {6.0f, 6.0f, 12.0f};
        op.has_cone_pct = true;
        op.cone_pct = 0.55f;
    } else if (prim_type == "cone") {
        op.transform.s = {7.0f, 7.0f, 10.0f};
    } else if (prim_type == "rhombus" || prim_type == "jt") {
        op.transform.s = {7.0f, 11.0f, 4.0f};
        op.round_pct = 0.14f;
        op.has_round_pct = true;
        op.rhombus_y_mid = (prim_type == "jt") ? 3.5f : 0.0f;
    } else if (prim_type == "triangle") {
        op.type = "triangle";
        op.subtype = "tri_iso";
        op.transform.s = {8.0f, 8.0f, 6.0f};
    } else if (prim_type == "polygon") {
        op.type = "polygon";
        op.transform.s = {8.0f, 8.0f, 6.0f};
        op.has_n_sides = true;
        op.n_sides = 5;
    } else if (prim_type == "bpoly") {
        op.type = "bpoly";
        op.transform.s = {8.0f, 8.0f, 6.0f};
        op.closed = true;
        op.has_closed = true;
        op.extra_fields.push_back({"v_n", "3", false});
        op.extra_fields.push_back({"v", "-8 -8 0 0 10 0 8 -8 0", false});
        op.extra_fields.push_back({"v_r", "1.2 1.2 1.2", false});
    } else if (prim_type == "chr") {
        op.type = "chr";
        op.transform.s = {10.0f, 10.0f, 4.0f};
        op.extra_fields.push_back({"chr", "A", false});
        op.extra_fields.push_back({"font", "Segoe UI", false});
    } else if (prim_type == "svg") {
        op.type = "svg";
        op.transform.s = {12.0f, 12.0f, 4.0f};
        op.extra_fields.push_back({"svg", "M -10 -12 L 10 -12 L 12 4 L 0 13 L -12 4 Z M -4 -3 L 0 -7 L 4 -3 L 0 3 Z", false});
    } else if (prim_type == "circle") {
        op.type = "circle";
        op.transform.s = {9.0f, 9.0f, 4.0f};
        op.extra_fields.push_back({"angle", "360", false});
    } else if (prim_type == "tube") {
        op.transform.s = {20.0f, 20.0f, 20.0f};
        op.curve_is_3d = true;
        op.curve_mode = CurveInterpMode::BezierCubic;
        op.curve_points = {
            {{-10.0f, 0.0f, 0.0f}, 2.2f, false, {}, {}, true},
            {{-3.0f, 6.0f, 5.0f}, 2.2f, false, {}, {}, true},
            {{5.0f, -5.0f, 8.0f}, 2.2f, false, {}, {}, true},
            {{12.0f, 2.0f, 2.0f}, 2.2f, false, {}, {}, true},
        };
    } else if (prim_type == "gear") {
        op.type = "gear";
        op.transform.s = {10.0f, 10.0f, 5.0f};
        op.gear = GearParams{};
    } else if (prim_type == "pipe") {
        op.transform.s = {20.0f, 20.0f, 20.0f};
        op.curve_is_3d = false;
        op.curve_mode = CurveInterpMode::PipePath;
        op.pipe_fillet_mm = 7.0f;
        op.curve_points = {
            {{-12.0f, 0.0f, 0.0f}, 2.4f, false, {}, {}, true},
            {{0.0f, 0.0f, 0.0f}, 2.4f, false, {}, {}, true},
            {{0.0f, 12.0f, 0.0f}, 2.4f, false, {}, {}, true},
            {{12.0f, 12.0f, 0.0f}, 2.4f, false, {}, {}, true},
        };
    } else if (prim_type == "group") {
        op.type = "group";
        op.transform.s = {1.0f, 1.0f, 1.0f};
    } else {
        op.type = "cube";
        op.transform.s = {8.0f, 8.0f, 8.0f};
        op.round_pct = 0.12f;
        op.has_round_pct = true;
    }
    return op;
}

ObjectNode* find_object(SceneDocument& doc, uint32_t object_id) noexcept {
    for (auto& o : doc.objects) {
        if (o.id == object_id) return &o;
    }
    return nullptr;
}

const ObjectNode* find_object(const SceneDocument& doc, uint32_t object_id) noexcept {
    for (const auto& o : doc.objects) {
        if (o.id == object_id) return &o;
    }
    return nullptr;
}

GroupDef* find_group_by_cid(SceneDocument& doc, uint32_t cid) noexcept {
    for (auto& g : doc.groups) {
        if (g.cid == cid) return &g;
    }
    return nullptr;
}

const GroupDef* find_group_by_cid(const SceneDocument& doc, uint32_t cid) noexcept {
    for (const auto& g : doc.groups) {
        if (g.cid == cid) return &g;
    }
    return nullptr;
}

CsgOpNode* find_op_recursive(std::vector<CsgOpNode>& ops, uint32_t op_id) noexcept {
    return find_op_recursive_impl(ops, op_id);
}

const CsgOpNode* find_op_recursive(const std::vector<CsgOpNode>& ops, uint32_t op_id) noexcept {
    return find_op_recursive_impl(ops, op_id);
}

uint32_t count_cid_users(const SceneDocument& doc, uint32_t cid) noexcept {
    uint32_t count = 0;
    for (const auto& o : doc.objects) {
        if (o.is_folder()) continue;
        if (o.cid == cid) ++count;
    }
    return count;
}

const char* default_object_prefix_for_primitive(const std::string& prim_type) noexcept {
    if (prim_type == "cube" || prim_type == "box") return "BoxObj";
    if (prim_type == "sphere") return "SphereObj";
    if (prim_type == "cyl") return "CylObj";
    if (prim_type == "cone") return "ConeObj";
    if (prim_type == "torus") return "TorusObj";
    if (prim_type == "capsule") return "CapsObj";
    if (prim_type == "ellipsoid") return "EllipObj";
    if (prim_type == "octa") return "OctaObj";
    if (prim_type == "hex") return "HexObj";
    if (prim_type == "poly") return "PolyObj";
    if (prim_type == "tri") return "TriObj";
    if (prim_type == "npoly") return "NPolyObj";
    if (prim_type == "rndbox") return "RndBoxObj";
    if (prim_type == "tube") return "TubeObj";
    if (prim_type == "pipe_path") return "PipeObj";
    if (prim_type == "link" || prim_type == "chain") return "LinkObj";
    if (prim_type == "gear") return "GearObj";
    if (prim_type == "bolt") return "BoltObj";
    if (prim_type == "nut") return "NutObj";
    if (prim_type == "washer") return "WasherObj";
    if (prim_type == "bearing") return "BearingObj";
    if (prim_type == "spring") return "SpringObj";
    if (prim_type == "ibeam") return "BeamObj";
    if (prim_type == "cable") return "CableObj";
    return "PartObj";
}

std::string make_unique_numbered_object_name(const SceneDocument& doc, const std::string& base_prefix) {
    std::string root = base_prefix.empty() ? "PartObj" : base_prefix;
    const size_t us = root.rfind('_');
    if (us != std::string::npos && us + 1u < root.size()) {
        bool all_digits = true;
        for (size_t i = us + 1u; i < root.size(); ++i) {
            if (root[i] < '0' || root[i] > '9') {
                all_digits = false;
                break;
            }
        }
        if (all_digits) root.resize(us);
    }
    auto name_exists = [&](const std::string& cand) {
        for (const auto& o : doc.objects) {
            if (o.name == cand) return true;
        }
        return false;
    };
    for (uint32_t idx = 1u; idx < 100000u; ++idx) {
        std::string cand = root + (idx < 10u ? "_0" : "_") + std::to_string(idx);
        if (!name_exists(cand)) return cand;
    }
    return root + "_99999";
}

bool duplicate_object_instance(SceneDocument& doc, uint32_t object_id, uint32_t* out_new_obj_id) {
    const ObjectNode* src = find_object(doc, object_id);
    if (!src) return false;
    if (src->is_folder()) {
        return duplicate_object_subtree(doc, object_id, false, out_new_obj_id);
    }
    ObjectNode copy = *src;
    copy.id = doc.allocate_id();
    const std::string inst_base = src->name.empty() ? "Instance" : (src->name + "_inst");
    bool dup_exists = false;
    for (const auto& o : doc.objects) {
        if (o.name == inst_base) {
            dup_exists = true;
            break;
        }
    }
    copy.name = dup_exists ? make_unique_numbered_object_name(doc, inst_base) : inst_base;
    copy.transform.t[0] += 12.0f;
    copy.has_t = true;
    const uint32_t new_id = copy.id;
    doc.objects.push_back(std::move(copy));
    if (out_new_obj_id) *out_new_obj_id = new_id;
    return true;
}

bool make_object_unique(SceneDocument& doc, uint32_t object_id, uint32_t* out_new_cid) {
    ObjectNode* obj = find_object(doc, object_id);
    if (!obj || obj->is_folder()) return false;
    const GroupDef* src_grp = find_group_by_cid(doc, obj->cid);
    if (!src_grp) return false;
    if (count_cid_users(doc, obj->cid) <= 1u) {
        if (out_new_cid) *out_new_cid = obj->cid;
        return false;
    }

    GroupDef cloned = *src_grp;
    cloned.id = doc.allocate_id();
    cloned.cid = allocate_unique_cid(doc);
    if (!cloned.name.empty()) cloned.name += "_unique";
    for (auto& op : cloned.ops) {
        reallocate_op_ids(doc, op);
    }

    obj->cid = cloned.cid;
    if (out_new_cid) *out_new_cid = cloned.cid;
    doc.groups.push_back(std::move(cloned));
    return true;
}

uint32_t add_object_with_primitive(SceneDocument& doc,
                                   const std::string& obj_name,
                                   const std::string& prim_type,
                                   uint32_t* out_op_id) {
    std::string eff_name = obj_name.empty()
        ? make_unique_numbered_object_name(doc, default_object_prefix_for_primitive(prim_type))
        : obj_name;
    for (const auto& existing : doc.objects) {
        if (existing.name == eff_name) {
            eff_name = make_unique_numbered_object_name(doc, eff_name);
            break;
        }
    }

    const uint32_t new_cid = allocate_unique_cid(doc);
    GroupDef grp{};
    grp.id = doc.allocate_id();
    grp.cid = new_cid;
    grp.name = eff_name;

    CsgOpNode op = make_basic_op(doc, prim_type, "");
    op.name = prim_type;
    const uint32_t op_id = op.id;
    grp.ops.push_back(std::move(op));
    doc.groups.push_back(std::move(grp));

    ObjectNode obj{};
    obj.id = doc.allocate_id();
    obj.cid = new_cid;
    obj.name = eff_name;
    obj.res = 56;
    doc.objects.push_back(std::move(obj));

    if (out_op_id) *out_op_id = op_id;
    return doc.objects.back().id;
}

uint32_t add_op_to_group(SceneDocument& doc,
                         GroupDef& grp,
                         const std::string& prim_type,
                         const std::string& mode) {
    CsgOpNode op = make_basic_op(doc, prim_type, mode);
    op.name = prim_type;
    if (mode == "sub") {
        op.transform.t = {0.0f, 0.0f, 8.0f};
    } else if (!grp.ops.empty()) {
        op.transform.t = {0.0f, 0.0f, 10.0f};
    }
    const uint32_t id = op.id;
    grp.ops.push_back(std::move(op));
    return id;
}

bool delete_object(SceneDocument& doc, uint32_t object_id) {
    const ObjectNode* target = find_object(doc, object_id);
    if (!target) return false;

    const std::vector<uint32_t> subtree = collect_object_subtree_ids(doc, object_id);
    std::unordered_set<uint32_t> drop_ids(subtree.begin(), subtree.end());
    drop_ids.insert(object_id);

    std::unordered_set<uint32_t> old_cids;
    for (const auto& o : doc.objects) {
        if (drop_ids.contains(o.id) && !o.is_folder()) {
            old_cids.insert(o.cid);
        }
    }
    doc.objects.erase(
        std::remove_if(doc.objects.begin(), doc.objects.end(),
                       [&](const ObjectNode& o) { return drop_ids.contains(o.id); }),
        doc.objects.end());
    for (uint32_t old_cid : old_cids) {
        if (count_cid_users(doc, old_cid) == 0u) {
            doc.groups.erase(
                std::remove_if(doc.groups.begin(), doc.groups.end(),
                               [old_cid](const GroupDef& g) { return g.cid == old_cid; }),
                doc.groups.end());
        }
    }
    return true;
}

bool move_object(SceneDocument& doc, uint32_t object_id, int delta) {
    const ObjectNode* self = find_object(doc, object_id);
    if (!self || delta == 0) return false;
    const uint32_t pid = self->parent_id;
    std::vector<size_t> sibs;
    size_t self_sib_idx = 0u;
    bool found = false;
    for (size_t i = 0; i < doc.objects.size(); ++i) {
        if (doc.objects[i].parent_id == pid) {
            if (doc.objects[i].id == object_id) {
                self_sib_idx = sibs.size();
                found = true;
            }
            sibs.push_back(i);
        }
    }
    if (!found) return false;
    const int tgt_sib_idx = static_cast<int>(self_sib_idx) + delta;
    if (tgt_sib_idx < 0 || tgt_sib_idx >= static_cast<int>(sibs.size()) || tgt_sib_idx == static_cast<int>(self_sib_idx)) {
        return false;
    }
    std::swap(doc.objects[sibs[self_sib_idx]], doc.objects[sibs[static_cast<size_t>(tgt_sib_idx)]]);
    return true;
}

bool delete_op_in_group(GroupDef& grp, uint32_t op_id) {
    return delete_op_recursive_impl(grp.ops, op_id);
}

bool move_op_in_group(GroupDef& grp, uint32_t op_id, int delta) {
    return move_op_recursive_impl(grp.ops, op_id, delta);
}

bool duplicate_op_in_group(SceneDocument& doc, GroupDef& grp, uint32_t op_id, uint32_t* out_new_op_id) {
    return duplicate_op_recursive_impl(doc, grp.ops, op_id, out_new_op_id);
}

void reallocate_op_ids(SceneDocument& doc, CsgOpNode& op) {
    op.id = doc.allocate_id();
    for (auto& ch : op.children) {
        reallocate_op_ids(doc, ch);
    }
}

uint32_t allocate_unique_cid(const SceneDocument& doc) {
    uint32_t max_cid = 0;
    for (const auto& g : doc.groups) {
        max_cid = std::max(max_cid, g.cid);
    }
    for (const auto& o : doc.objects) {
        max_cid = std::max(max_cid, o.cid);
    }
    return max_cid + 1u;
}

namespace {
bool insert_op_after_recursive_impl(std::vector<CsgOpNode>& ops, uint32_t after_op_id, CsgOpNode& op) {
    if (after_op_id == 0u) return false;
    for (size_t i = 0; i < ops.size(); ++i) {
        if (ops[i].id == after_op_id) {
            ops.insert(ops.begin() + static_cast<ptrdiff_t>(i + 1u), std::move(op));
            return true;
        }
        if (insert_op_after_recursive_impl(ops[i].children, after_op_id, op)) {
            return true;
        }
    }
    return false;
}
} // namespace

bool insert_op_after_in_group(GroupDef& grp, uint32_t after_op_id, CsgOpNode op) {
    if (insert_op_after_recursive_impl(grp.ops, after_op_id, op)) {
        return true;
    }
    grp.ops.push_back(std::move(op));
    return true;
}

SceneDocument make_blank_studio_document() {
    SceneDocument doc{};
    doc.meta_version = "730";
    doc.z_up_coords = true;
    doc.materials.resize(1);
    add_object_with_primitive(doc, "BaseBlock", "cube");
    return doc;
}

SceneDocument make_default_studio_document() {
    SceneDocument doc{};
    doc.meta_version = "730";
    doc.z_up_coords = true;
    doc.materials.resize(1);

    // Group 0 (cid=0): Chassis Core + Smooth Cowling + Mirrored Chamfer Intakes
    {
        GroupDef g{};
        g.id = doc.allocate_id();
        g.cid = 0;
        g.name = "Chassis";

        CsgOpNode body{};
        body.id = doc.allocate_id();
        body.type = "cube";
        body.name = "ChassisCore";
        body.transform.t = {0.0f, 0.0f, 0.0f};
        body.transform.s = {20.0f, 25.0f, 13.0f};
        body.round_pct = 0.30f;
        body.has_round_pct = true;
        g.ops.push_back(std::move(body));

        CsgOpNode cowl{};
        cowl.id = doc.allocate_id();
        cowl.type = "cube";
        cowl.name = "UpperCowling";
        cowl.blend = 5.5f;
        cowl.has_blend = true;
        cowl.transform.t = {0.0f, 3.0f, 13.0f};
        cowl.transform.r = rot_x_cols(-0.14f);
        cowl.transform.s = {13.5f, 15.0f, 7.5f};
        cowl.round_pct = 0.45f;
        cowl.has_round_pct = true;
        g.ops.push_back(std::move(cowl));

        CsgOpNode intake{};
        intake.id = doc.allocate_id();
        intake.type = "cube";
        intake.mode = "sub";
        intake.name = "SideIntakeCut";
        intake.blend = 1.6f;
        intake.has_blend = true;
        intake.blend_chamfer = true;
        intake.m_flag = 1;
        intake.has_m_flag = true;
        intake.transform.t = {19.5f, -7.0f, 1.0f};
        intake.transform.s = {4.5f, 12.0f, 5.5f};
        g.ops.push_back(std::move(intake));

        CsgOpNode collar{};
        collar.id = doc.allocate_id();
        collar.type = "polygon";
        collar.op = "torus";
        collar.name = "BaseCollar";
        collar.transform.t = {0.0f, 0.0f, -10.5f};
        collar.transform.s = {22.0f, 22.0f, 2.8f};
        g.ops.push_back(std::move(collar));

        doc.groups.push_back(std::move(g));

        ObjectNode obj{};
        obj.id = doc.allocate_id();
        obj.cid = 0;
        obj.name = "Chassis";
        obj.res = 56;
        obj.transform.t = {0.0f, 0.0f, 14.0f};
        obj.has_t = true;
        doc.objects.push_back(std::move(obj));
    }

    // Group 1 (cid=1): Optic Pod (separate object)
    {
        GroupDef g{};
        g.id = doc.allocate_id();
        g.cid = 1;
        g.name = "OpticPod";

        CsgOpNode barrel{};
        barrel.id = doc.allocate_id();
        barrel.type = "cylinder";
        barrel.name = "OpticBarrel";
        barrel.transform.r = rot_x_cols(1.5707963f);
        barrel.transform.s = {8.0f, 8.0f, 8.5f};
        barrel.round_pct = 0.22f;
        barrel.has_round_pct = true;
        g.ops.push_back(std::move(barrel));

        CsgOpNode lens{};
        lens.id = doc.allocate_id();
        lens.type = "cylinder";
        lens.mode = "sub";
        lens.name = "LensRecess";
        lens.transform.t = {0.0f, -6.5f, 0.0f};
        lens.transform.r = rot_x_cols(1.5707963f);
        lens.transform.s = {5.2f, 5.2f, 4.0f};
        g.ops.push_back(std::move(lens));

        doc.groups.push_back(std::move(g));

        ObjectNode obj{};
        obj.id = doc.allocate_id();
        obj.cid = 1;
        obj.name = "OpticPod";
        obj.res = 56;
        obj.transform.t = {0.0f, -15.0f, 25.5f};
        obj.has_t = true;
        doc.objects.push_back(std::move(obj));
    }

    // Group 2 (cid=2): Shared Side Wheel/Hub Instanced twice (shows cid x2 + Make Unique)
    {
        GroupDef g{};
        g.id = doc.allocate_id();
        g.cid = 2;
        g.name = "SideHub";

        CsgOpNode tire{};
        tire.id = doc.allocate_id();
        tire.type = "polygon";
        tire.op = "torus";
        tire.name = "HubRing";
        tire.transform.r = {0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, -1.0f, 0.0f, 0.0f};
        tire.transform.s = {8.5f, 8.5f, 2.8f};
        g.ops.push_back(std::move(tire));

        CsgOpNode core{};
        core.id = doc.allocate_id();
        core.type = "cylinder";
        core.name = "HubCore";
        core.transform.r = {0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, -1.0f, 0.0f, 0.0f};
        core.transform.s = {5.5f, 5.5f, 3.4f};
        core.round_pct = 0.25f;
        core.has_round_pct = true;
        g.ops.push_back(std::move(core));

        doc.groups.push_back(std::move(g));

        for (int side : {-1, 1}) {
            ObjectNode obj{};
            obj.id = doc.allocate_id();
            obj.cid = 2;
            obj.name = (side < 0) ? "LeftSideHub" : "RightSideHub";
            obj.res = 56;
            obj.transform.t = {21.5f * float(side), 11.0f, 10.0f};
            obj.has_t = true;
            doc.objects.push_back(std::move(obj));
        }
    }

    return doc;
}

uint32_t add_stroke_op_to_object(SceneDocument& doc,
                                 uint32_t preferred_obj_id,
                                 const std::string& mode,
                                 float blend_k,
                                 bool chamfer,
                                 const std::vector<StrokeSampleNode>& world_yup_samples,
                                 uint32_t* out_obj_id,
                                 bool has_rgb,
                                 std::array<uint8_t, 3> rgb) {
    if (world_yup_samples.empty()) return 0u;
    const auto hierarchy = resolve_object_hierarchy(doc);
    ObjectNode* obj = (preferred_obj_id != 0u) ? find_object(doc, preferred_obj_id) : nullptr;
    if (obj && obj->is_folder()) {
        // Pick first unlocked visible leaf inside folder if folder is targeted
        ObjectNode* leaf_match = nullptr;
        for (auto& cand : doc.objects) {
            if (cand.is_folder()) continue;
            if (!is_object_ancestor(doc, obj->id, cand.id)) continue;
            const auto* ro = find_resolved_object(hierarchy, cand.id);
            if (ro && !ro->eff_locked && find_group_by_cid(doc, cand.cid)) {
                leaf_match = &cand;
                break;
            }
        }
        obj = leaf_match;
    }
    const ResolvedObjectInfo* ro = obj ? find_resolved_object(hierarchy, obj->id) : nullptr;
    const bool eff_locked = ro ? ro->eff_locked : (obj ? obj->locked : false);
    GroupDef* grp = (obj && !obj->is_folder() && !eff_locked) ? find_group_by_cid(doc, obj->cid) : nullptr;
    if (!grp) {
        const uint32_t new_cid = allocate_unique_cid(doc);
        GroupDef ng{};
        ng.id = doc.allocate_id();
        ng.cid = new_cid;
        ng.name = "Sculpt";
        doc.groups.push_back(std::move(ng));
        ObjectNode no{};
        no.id = doc.allocate_id();
        no.cid = new_cid;
        no.name = "Sculpt";
        no.res = 56;
        doc.objects.push_back(std::move(no));
        obj = &doc.objects.back();
        grp = &doc.groups.back();
    }

    CsgOpNode op{};
    op.id = doc.allocate_id();
    op.type = "stroke";
    op.mode = mode;
    op.name = (mode == "sub") ? "SculptCut" : "SculptStroke";
    if (has_rgb) {
        op.has_rgb = true;
        op.rgb = rgb;
    }
    if (blend_k > 1e-4f) {
        op.blend = blend_k;
        op.has_blend = true;
        op.blend_chamfer = chamfer;
    }
    op.stroke_samples.reserve(world_yup_samples.size());
    for (const auto& ws : world_yup_samples) {
        std::array<float, 3> lpos{};
        std::array<double, 3> sc{1.0, 1.0, 1.0};
        if (!world_to_object_local_point(doc, obj->id, ws.p, lpos, &sc)) {
            lpos = ws.p;
        }
        const double mean_s = std::max(1e-4, (sc[0] + sc[1] + sc[2]) / 3.0);
        StrokeSampleNode ls{};
        ls.p = lpos;
        ls.r = std::max(0.05f, static_cast<float>(double(ws.r) / mean_s));
        op.stroke_samples.push_back(ls);
    }

    const uint32_t op_id = op.id;
    grp->ops.push_back(std::move(op));
    if (out_obj_id) *out_obj_id = obj->id;
    return op_id;
}

uint32_t add_paint_op_to_object(SceneDocument& doc,
                                uint32_t preferred_obj_id,
                                std::array<uint8_t, 3> rgb,
                                float opacity,
                                float softness,
                                float rough,
                                float metal,
                                bool affect_pbr,
                                const std::vector<StrokeSampleNode>& world_yup_samples,
                                uint32_t* out_obj_id) {
    if (world_yup_samples.empty()) return 0u;
    const auto hierarchy = resolve_object_hierarchy(doc);
    ObjectNode* obj = (preferred_obj_id != 0u) ? find_object(doc, preferred_obj_id) : nullptr;
    if (obj && obj->is_folder()) {
        ObjectNode* leaf_match = nullptr;
        for (auto& cand : doc.objects) {
            if (cand.is_folder()) continue;
            if (!is_object_ancestor(doc, obj->id, cand.id)) continue;
            const auto* ro = find_resolved_object(hierarchy, cand.id);
            if (ro && !ro->eff_locked && find_group_by_cid(doc, cand.cid)) {
                leaf_match = &cand;
                break;
            }
        }
        obj = leaf_match;
    }
    const ResolvedObjectInfo* ro = obj ? find_resolved_object(hierarchy, obj->id) : nullptr;
    const bool eff_locked = ro ? ro->eff_locked : (obj ? obj->locked : false);
    GroupDef* grp = (obj && !obj->is_folder() && !eff_locked) ? find_group_by_cid(doc, obj->cid) : nullptr;
    if (!grp) return 0u;

    CsgOpNode op{};
    op.id = doc.allocate_id();
    op.type = "paint";
    op.mode = "paint";
    op.name = "PaintStroke";
    op.has_rgb = true;
    op.rgb = rgb;
    op.paint_opacity = std::clamp(opacity, 0.01f, 1.0f);
    op.paint_softness = std::clamp(softness, 0.02f, 1.0f);
    op.paint_rough = std::clamp(rough, 0.0f, 1.0f);
    op.paint_metal = std::clamp(metal, 0.0f, 1.0f);
    op.has_paint_pbr = affect_pbr;

    op.stroke_samples.reserve(world_yup_samples.size());
    for (const auto& ws : world_yup_samples) {
        std::array<float, 3> lpos{};
        std::array<double, 3> sc{1.0, 1.0, 1.0};
        if (!world_to_object_local_point(doc, obj->id, ws.p, lpos, &sc)) {
            lpos = ws.p;
        }
        const double mean_s = std::max(1e-4, (sc[0] + sc[1] + sc[2]) / 3.0);
        StrokeSampleNode ls{};
        ls.p = lpos;
        ls.r = std::max(0.05f, static_cast<float>(double(ws.r) / mean_s));
        op.stroke_samples.push_back(ls);
    }

    const uint32_t op_id = op.id;
    grp->ops.push_back(std::move(op));
    if (out_obj_id) *out_obj_id = obj->id;
    return op_id;
}

namespace {

using Vec3d = std::array<double, 3>;

Vec3d v3_add(const Vec3d& a, const Vec3d& b) noexcept { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
Vec3d v3_sub(const Vec3d& a, const Vec3d& b) noexcept { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
Vec3d v3_mul(const Vec3d& a, double s) noexcept { return {a[0] * s, a[1] * s, a[2] * s}; }
double v3_dot(const Vec3d& a, const Vec3d& b) noexcept { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
Vec3d v3_cross(const Vec3d& a, const Vec3d& b) noexcept {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
double v3_len(const Vec3d& a) noexcept { return std::sqrt(v3_dot(a, a)); }
Vec3d v3_norm(const Vec3d& a, const Vec3d& fb = {1.0, 0.0, 0.0}) noexcept {
    const double l = v3_len(a);
    return (l > 1e-10) ? Vec3d{a[0] / l, a[1] / l, a[2] / l} : fb;
}

Vec3d rodrigues_rot(const Vec3d& v, const Vec3d& axis_unit, double angle_rad) noexcept {
    const double c = std::cos(angle_rad);
    const double s = std::sin(angle_rad);
    const double d = v3_dot(axis_unit, v);
    const Vec3d cr = v3_cross(axis_unit, v);
    return v3_add(v3_mul(v, c), v3_add(v3_mul(cr, s), v3_mul(axis_unit, d * (1.0 - c))));
}

std::array<double, 9> mat3d_from_r(const std::array<float, 9>& r) noexcept {
    return {r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8]};
}

Vec3d mat3d_mul_vec(const std::array<double, 9>& m, const Vec3d& v) noexcept {
    return {
        m[0] * v[0] + m[3] * v[1] + m[6] * v[2],
        m[1] * v[0] + m[4] * v[1] + m[7] * v[2],
        m[2] * v[0] + m[5] * v[1] + m[8] * v[2],
    };
}

std::array<double, 9> mat3d_mul(const std::array<double, 9>& a, const std::array<double, 9>& b) noexcept {
    std::array<double, 9> out{};
    for (int col = 0; col < 3; ++col) {
        const Vec3d rv = mat3d_mul_vec(a, {b[col * 3 + 0], b[col * 3 + 1], b[col * 3 + 2]});
        out[col * 3 + 0] = rv[0];
        out[col * 3 + 1] = rv[1];
        out[col * 3 + 2] = rv[2];
    }
    return out;
}

bool mat3d_inverse(const std::array<double, 9>& m, std::array<double, 9>& out) noexcept {
    const double c00 = m[4] * m[8] - m[7] * m[5];
    const double c10 = m[7] * m[2] - m[1] * m[8];
    const double c20 = m[1] * m[5] - m[4] * m[2];
    const double c01 = m[6] * m[5] - m[3] * m[8];
    const double c11 = m[0] * m[8] - m[6] * m[2];
    const double c21 = m[3] * m[2] - m[0] * m[5];
    const double c02 = m[3] * m[7] - m[6] * m[4];
    const double c12 = m[6] * m[1] - m[0] * m[7];
    const double c22 = m[0] * m[4] - m[3] * m[1];
    const double det = m[0] * c00 + m[3] * c10 + m[6] * c20;
    if (!std::isfinite(det) || std::abs(det) < 1e-12) return false;
    const double inv = 1.0 / det;
    out = {c00 * inv, c10 * inv, c20 * inv, c01 * inv, c11 * inv, c21 * inv, c02 * inv, c12 * inv, c22 * inv};
    return true;
}

std::array<double, 9> axis_angle_mat3d(int axis, double rad) noexcept {
    const double c = std::cos(rad);
    const double s = std::sin(rad);
    if (axis == 0) return {1, 0, 0, 0, c, s, 0, -s, c};
    if (axis == 1) return {c, 0, -s, 0, 1, 0, s, 0, c};
    return {c, s, 0, -s, c, 0, 0, 0, 1};
}

double smoothstep01(double t) noexcept {
    t = std::clamp(t, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

} // namespace

float eval_tube_radius_at_u(const CsgOpNode& op, double u, float base_var_r) noexcept {
    float base_r = base_var_r;
    if (!op.curve_points.empty()) {
        if (op.tube_size_mode == TubeSizeMode::Uniform) {
            base_r = std::max(0.05f, op.curve_points.front().radius_mm);
        } else if (op.tube_size_mode == TubeSizeMode::LinearTaper) {
            const float r0 = std::max(0.05f, op.curve_points.front().radius_mm);
            const float r1 = std::max(0.05f, op.curve_points.back().radius_mm);
            base_r = static_cast<float>(r0 * (1.0 - u) + r1 * u);
        }
    }
    const auto& pr = op.tube_profile;
    double mul = 1.0;
    if (pr.taper_len_start_u > 1e-4f && u < pr.taper_len_start_u) {
        const double f = smoothstep01(u / static_cast<double>(pr.taper_len_start_u));
        mul *= static_cast<double>(std::clamp(pr.taper_start, 0.0f, 2.0f)) * (1.0 - f) + f;
    }
    if (pr.taper_len_end_u > 1e-4f && u > (1.0 - pr.taper_len_end_u)) {
        const double f = smoothstep01((1.0 - u) / static_cast<double>(pr.taper_len_end_u));
        mul *= static_cast<double>(std::clamp(pr.taper_end, 0.0f, 2.0f)) * (1.0 - f) + f;
    }
    double bulge = 0.0;
    if (std::abs(pr.bulge_amp_mm) > 1e-4f) {
        const double bw = std::max(0.02, static_cast<double>(pr.bulge_width_u));
        const double du = std::min(1.0, std::abs(u - static_cast<double>(pr.bulge_pos_u)) / bw);
        const double cw = std::cos(1.5707963267948966 * du);
        bulge = static_cast<double>(pr.bulge_amp_mm) * cw * cw;
    }
    return std::max(0.05f, static_cast<float>(static_cast<double>(base_r) * mul + bulge));
}

namespace {

bool find_curve_source(const SceneDocument& doc,
                       const ArraySpec& spec,
                       uint32_t owner_object_id,
                       uint32_t owner_op_id,
                       const ObjectNode*& out_obj,
                       const CsgOpNode*& out_op,
                       std::string* out_diag) {
    out_obj = nullptr;
    out_op = nullptr;

    auto op_has_curve = [](const CsgOpNode& op) {
        return op.curve_points.size() >= 2u || op.stroke_samples.size() >= 2u;
    };
    std::function<const CsgOpNode*(const std::vector<CsgOpNode>&)> find_first_curve =
        [&](const std::vector<CsgOpNode>& ops) -> const CsgOpNode* {
        for (const auto& op : ops) {
            if (op_has_curve(op)) return &op;
            if (const auto* ch = find_first_curve(op.children)) return ch;
        }
        return nullptr;
    };

    const uint32_t target_obj_id = (spec.path_object_id != 0u) ? spec.path_object_id : owner_object_id;
    const ObjectNode* obj = find_object(doc, target_obj_id);
    if (!obj) {
        if (out_diag) *out_diag = "Path Array target object not found";
        return false;
    }

    // Cycle check for Object->Object path arrays
    if (owner_op_id == 0u) {
        std::unordered_set<uint32_t> visited;
        const ObjectNode* cur = obj;
        visited.insert(owner_object_id);
        for (size_t step = 0; step < doc.objects.size() + 2u && cur; ++step) {
            if (!visited.insert(cur->id).second) {
                if (out_diag) *out_diag = "Path Array cyclic dependency detected";
                return false;
            }
            if (!cur->has_array || !cur->array.is_active() || cur->array.mode != ArrayMode::Path) break;
            if (cur->array.path_object_id == 0u) break;
            cur = find_object(doc, cur->array.path_object_id);
        }
    }

    const GroupDef* grp = find_group_by_cid(doc, obj->cid);
    if (!grp) return false;
    const CsgOpNode* op = (spec.path_op_id != 0u) ? find_op_recursive(grp->ops, spec.path_op_id) : find_first_curve(grp->ops);
    if (!op || !op_has_curve(*op)) {
        if (out_diag) *out_diag = "Path Array target curve op not found";
        return false;
    }
    if (owner_op_id != 0u && obj->id == owner_object_id && op->id == owner_op_id) {
        if (out_diag) *out_diag = "Path Array cannot target itself";
        return false;
    }
    out_obj = obj;
    out_op = op;
    return true;
}

std::vector<TransformTrs> generate_array_transforms_impl(const SceneDocument& doc,
                                                         uint32_t owner_object_id,
                                                         uint32_t owner_op_id,
                                                         const TransformTrs& base_tr,
                                                         const TransformTrs* owner_obj_tr,
                                                         const ArraySpec& spec,
                                                         std::string* out_diag) {
    std::vector<TransformTrs> res;
    if (!spec.is_active()) {
        res.push_back(base_tr);
        return res;
    }

    const double base_step_scale = std::clamp(static_cast<double>(spec.per_step_scale), 0.25, 4.0);
    auto make_scaled = [&](const TransformTrs& tr, uint32_t idx) -> TransformTrs {
        TransformTrs out = tr;
        if (std::abs(base_step_scale - 1.0) > 1e-5 && idx > 0u) {
            const float mul = static_cast<float>(std::pow(base_step_scale, static_cast<double>(idx)));
            out.s[0] = std::max(0.05f, out.s[0] * mul);
            out.s[1] = std::max(0.05f, out.s[1] * mul);
            out.s[2] = std::max(0.05f, out.s[2] * mul);
        }
        return out;
    };

    const ObjectNode* owner_node = find_object(doc, owner_object_id);
    const bool obj_has_parent = (owner_op_id == 0u && owner_node && owner_node->parent_id != 0u);
    TransformTrs parent_w{};
    std::array<double, 9> inv_R_parent{};
    bool inv_parent_ok = false;
    Vec3d S_parent{1.0, 1.0, 1.0};
    if (obj_has_parent) {
        parent_w = effective_object_world_transform(doc, owner_node->parent_id);
        inv_parent_ok = mat3d_inverse(mat3d_from_r(parent_w.r), inv_R_parent);
        S_parent = {
            std::abs(parent_w.s[0]) > 1e-4f ? double(parent_w.s[0]) : 1.0,
            std::abs(parent_w.s[1]) > 1e-4f ? double(parent_w.s[1]) : 1.0,
            std::abs(parent_w.s[2]) > 1e-4f ? double(parent_w.s[2]) : 1.0,
        };
    }
    auto world_off_to_parent_local = [&](const Vec3d& w_off) -> Vec3d {
        if (!obj_has_parent || !inv_parent_ok) return w_off;
        const Vec3d d = mat3d_mul_vec(inv_R_parent, w_off);
        return {d[0] / S_parent[0], d[1] / S_parent[1], d[2] / S_parent[2]};
    };

    if (spec.mode == ArrayMode::Grid3D) {
        const auto R_base = mat3d_from_r(base_tr.r);
        if (spec.vector_step) {
            if (spec.count[0] > kMaxArrayInstancesPerNode && out_diag) {
                *out_diag = "Array vector step count clamped to 128";
            }
            const uint32_t n = std::clamp(spec.count[0], 1u, kMaxArrayInstancesPerNode);
            const double c_off = spec.centered ? 0.5 * double(n - 1u) : 0.0;
            res.reserve(n);
            for (uint32_t k = 0u; k < n; ++k) {
                const double m = double(k) - c_off;
                const Vec3d off_raw{m * double(spec.spacing_mm[0]), m * double(spec.spacing_mm[1]), m * double(spec.spacing_mm[2])};
                const Vec3d off_doc = spec.local_space ? mat3d_mul_vec(R_base, off_raw) : world_off_to_parent_local(off_raw);
                TransformTrs inst = make_scaled(base_tr, k);
                inst.t[0] = static_cast<float>(double(base_tr.t[0]) + off_doc[0]);
                inst.t[1] = static_cast<float>(double(base_tr.t[1]) + off_doc[1]);
                inst.t[2] = static_cast<float>(double(base_tr.t[2]) + off_doc[2]);
                res.push_back(inst);
            }
            return res;
        }
        const uint32_t nx = std::clamp(spec.count[0], 1u, kMaxArrayInstancesPerNode);
        const uint32_t ny = std::clamp(spec.count[1], 1u, kMaxArrayInstancesPerNode);
        const uint32_t nz = std::clamp(spec.count[2], 1u, kMaxArrayInstancesPerNode);
        const uint64_t raw_total = uint64_t(nx) * uint64_t(ny) * uint64_t(nz);
        if (raw_total > kMaxArrayInstancesPerNode && out_diag) {
            *out_diag = "Array Grid3D instance count clamped to 128";
        }
        const uint32_t limit = static_cast<uint32_t>(std::min<uint64_t>(raw_total, kMaxArrayInstancesPerNode));
        const double cx = spec.centered ? 0.5 * double(nx - 1u) : 0.0;
        const double cy = spec.centered ? 0.5 * double(ny - 1u) : 0.0;
        const double cz = spec.centered ? 0.5 * double(nz - 1u) : 0.0;

        res.reserve(limit);
        uint32_t emitted = 0u;
        for (uint32_t iz = 0u; iz < nz && emitted < limit; ++iz) {
            for (uint32_t iy = 0u; iy < ny && emitted < limit; ++iy) {
                for (uint32_t ix = 0u; ix < nx && emitted < limit; ++ix) {
                    const Vec3d off_raw{
                        (double(ix) - cx) * double(spec.spacing_mm[0]),
                        (double(iy) - cy) * double(spec.spacing_mm[1]),
                        (double(iz) - cz) * double(spec.spacing_mm[2]),
                    };
                    const Vec3d off_doc = spec.local_space ? mat3d_mul_vec(R_base, off_raw) : world_off_to_parent_local(off_raw);
                    TransformTrs inst = make_scaled(base_tr, emitted);
                    inst.t[0] = static_cast<float>(double(base_tr.t[0]) + off_doc[0]);
                    inst.t[1] = static_cast<float>(double(base_tr.t[1]) + off_doc[1]);
                    inst.t[2] = static_cast<float>(double(base_tr.t[2]) + off_doc[2]);
                    res.push_back(inst);
                    ++emitted;
                }
            }
        }
        return res;
    }

    if (spec.mode == ArrayMode::Radial) {
        if (spec.radial_count > kMaxArrayInstancesPerNode && out_diag) {
            *out_diag = "Radial Array count clamped to 128";
        }
        const uint32_t n = std::clamp(spec.radial_count, 1u, kMaxArrayInstancesPerNode);
        const uint8_t ax = static_cast<uint8_t>(spec.radial_axis % 3u);
        const uint8_t u_ax = static_cast<uint8_t>((ax + 1u) % 3u);
        const uint8_t v_ax = static_cast<uint8_t>((ax + 2u) % 3u);
        const double span = static_cast<double>(spec.radial_arc_deg);
        const bool full_circle = std::abs(std::abs(span) - 360.0) < 1e-2;
        const double d_deg = (n <= 1u) ? 0.0 : (full_circle ? (span / double(n)) : (span / double(n - 1u)));
        const double deg2rad = 3.14159265358979323846 / 180.0;
        const auto R_base = mat3d_from_r(base_tr.r);

        res.reserve(n);
        for (uint32_t k = 0u; k < n; ++k) {
            const double th = (double(spec.radial_start_deg) + double(k) * d_deg) * deg2rad;
            Vec3d local_off{0.0, 0.0, 0.0};
            local_off[u_ax] = double(spec.radial_radius_mm) * std::cos(th);
            local_off[v_ax] = double(spec.radial_radius_mm) * std::sin(th);
            local_off[ax] = double(k) * double(spec.radial_axial_step_mm);
            const Vec3d off_doc = spec.local_space ? mat3d_mul_vec(R_base, local_off) : world_off_to_parent_local(local_off);

            TransformTrs inst = make_scaled(base_tr, k);
            inst.t[0] = static_cast<float>(double(base_tr.t[0]) + off_doc[0]);
            inst.t[1] = static_cast<float>(double(base_tr.t[1]) + off_doc[1]);
            inst.t[2] = static_cast<float>(double(base_tr.t[2]) + off_doc[2]);

            if (spec.radial_align_tangent) {
                const auto R_rot = axis_angle_mat3d(ax, th);
                const auto R_new = spec.local_space ? mat3d_mul(R_base, R_rot) : mat3d_mul(R_rot, R_base);
                for (int ri = 0; ri < 9; ++ri) inst.r[ri] = static_cast<float>(R_new[ri]);
            }
            res.push_back(inst);
        }
        return res;
    }

    // ArrayMode::Path
    const ObjectNode* path_obj = nullptr;
    const CsgOpNode* path_op = nullptr;
    if (!find_curve_source(doc, spec, owner_object_id, owner_op_id, path_obj, path_op, out_diag)) {
        res.push_back(base_tr);
        return res;
    }

    std::vector<std::array<float, 3>> raw_pts;
    std::vector<float> raw_rad;
    bool curve_closed = spec.path_closed;
    if (!evaluate_curve_polyline_for_op(*path_op, raw_pts, raw_rad, curve_closed, 12u) || raw_pts.size() < 2u) {
        if (out_diag) *out_diag = "Path Array target curve has fewer than 2 points";
        res.push_back(base_tr);
        return res;
    }
    if (spec.path_closed) curve_closed = true;

    // Map curve local points -> document space (hierarchy-aware)
    const TransformTrs path_obj_w = effective_object_world_transform(doc, path_obj->id);
    const auto R_pobj = mat3d_from_r(path_obj_w.r);
    const Vec3d S_pobj{
        double(path_obj_w.s[0]),
        double(path_obj_w.s[1]),
        double(path_obj_w.s[2]),
    };
    const Vec3d T_pobj{double(path_obj_w.t[0]), double(path_obj_w.t[1]), double(path_obj_w.t[2])};
    const auto R_pop = mat3d_from_r(path_op->transform.r);
    const Vec3d T_pop{double(path_op->transform.t[0]), double(path_op->transform.t[1]), double(path_op->transform.t[2])};

    std::vector<Vec3d> pts;
    pts.reserve(raw_pts.size() + 1u);
    for (const auto& p : raw_pts) {
        Vec3d p_op = v3_add(T_pop, mat3d_mul_vec(R_pop, {double(p[0]), double(p[1]), double(p[2])}));
        Vec3d p_doc = v3_add(T_pobj, mat3d_mul_vec(R_pobj, {S_pobj[0] * p_op[0], S_pobj[1] * p_op[1], S_pobj[2] * p_op[2]}));
        if (pts.empty() || v3_len(v3_sub(p_doc, pts.back())) > 1e-4) {
            pts.push_back(p_doc);
        }
    }
    if (curve_closed && pts.size() >= 2u && v3_len(v3_sub(pts.front(), pts.back())) > 1e-4) {
        pts.push_back(pts.front());
    }
    if (pts.size() < 2u) {
        if (out_diag) *out_diag = "Path Array curve collapsed to degenerate point";
        res.push_back(base_tr);
        return res;
    }

    const size_t M = pts.size() - 1u;
    std::vector<double> arc(M + 1u, 0.0);
    for (size_t j = 0; j < M; ++j) {
        arc[j + 1u] = arc[j] + v3_len(v3_sub(pts[j + 1u], pts[j]));
    }
    const double L = arc.back();
    if (L < 1e-3) {
        if (out_diag) *out_diag = "Path Array curve total length < 1e-3 mm";
        res.push_back(base_tr);
        return res;
    }

    // Parallel Transport (Bishop) frame along polyline vertices
    std::vector<Vec3d> T(pts.size()), N(pts.size()), B(pts.size());
    for (size_t j = 0; j < M; ++j) {
        T[j] = v3_norm(v3_sub(pts[j + 1u], pts[j]), {1.0, 0.0, 0.0});
    }
    T[M] = curve_closed ? T[0] : T[M - 1u];

    const Vec3d u_ref = (std::abs(T[0][2]) < 0.99) ? Vec3d{0.0, 0.0, 1.0} : Vec3d{1.0, 0.0, 0.0};
    B[0] = v3_norm(v3_cross(T[0], u_ref), {0.0, 1.0, 0.0});
    N[0] = v3_norm(v3_cross(B[0], T[0]), {0.0, 0.0, 1.0});

    for (size_t j = 0; j < M; ++j) {
        const Vec3d a = v3_cross(T[j], T[j + 1u]);
        const double s = v3_len(a);
        const double c = std::clamp(v3_dot(T[j], T[j + 1u]), -1.0, 1.0);
        Vec3d n_next = N[j];
        if (s > 1e-6) {
            n_next = rodrigues_rot(N[j], v3_mul(a, 1.0 / s), std::atan2(s, c));
        } else if (c < -0.9999) {
            n_next = rodrigues_rot(N[j], N[j], 3.14159265358979323846);
        }
        n_next = v3_sub(n_next, v3_mul(T[j + 1u], v3_dot(n_next, T[j + 1u])));
        N[j + 1u] = v3_norm(n_next, N[j]);
        B[j + 1u] = v3_norm(v3_cross(T[j + 1u], N[j + 1u]), B[j]);
    }

    if (curve_closed && v3_dot(T[M], T[0]) > 0.99) {
        const double theta_err = std::atan2(v3_dot(N[M], B[0]), v3_dot(N[M], N[0]));
        for (size_t j = 1; j <= M; ++j) {
            const double corr = -theta_err * (arc[j] / L);
            N[j] = v3_norm(rodrigues_rot(N[j], T[j], corr), N[j]);
            B[j] = v3_norm(v3_cross(T[j], N[j]), B[j]);
        }
    }

    const double u0 = std::clamp(double(spec.path_start_u), 0.0, 1.0);
    const double u1 = std::clamp(double(spec.path_end_u), 0.0, 1.0);
    const double s0 = std::min(u0, u1) * L;
    const double s1 = std::max(u0, u1) * L;
    const double s_span = std::max(0.0, s1 - s0);

    uint32_t count = std::clamp(spec.path_count, 1u, kMaxArrayInstancesPerNode);
    if (spec.path_spacing_mm > 1e-3f && s_span > 1e-4) {
        const uint32_t by_step = 1u + static_cast<uint32_t>(std::floor(s_span / double(spec.path_spacing_mm)));
        if (by_step > kMaxArrayInstancesPerNode && out_diag) {
            *out_diag = "Path Array step count clamped to 128";
        }
        count = std::clamp(by_step, 1u, kMaxArrayInstancesPerNode);
    }

    const bool loop_full = curve_closed && std::abs(u1 - u0) > 0.999 && spec.path_spacing_mm <= 1e-3f;
    const double deg2rad = 3.14159265358979323846 / 180.0;

    // Optional inverse of owner object transform if owner is a CsgOpNode inside an ObjectNode
    bool map_to_owner_obj = (owner_obj_tr != nullptr);
    std::array<double, 9> inv_R_owner{};
    Vec3d T_owner{}, S_owner{1.0, 1.0, 1.0};
    if (owner_obj_tr) {
        if (!mat3d_inverse(mat3d_from_r(owner_obj_tr->r), inv_R_owner)) {
            map_to_owner_obj = false;
        }
        T_owner = {double(owner_obj_tr->t[0]), double(owner_obj_tr->t[1]), double(owner_obj_tr->t[2])};
        S_owner = {
            std::abs(owner_obj_tr->s[0]) > 1e-4f ? double(owner_obj_tr->s[0]) : 1.0,
            std::abs(owner_obj_tr->s[1]) > 1e-4f ? double(owner_obj_tr->s[1]) : 1.0,
            std::abs(owner_obj_tr->s[2]) > 1e-4f ? double(owner_obj_tr->s[2]) : 1.0,
        };
    }

    const auto R_base = mat3d_from_r(base_tr.r);
    res.reserve(count);
    for (uint32_t k = 0u; k < count; ++k) {
        double frac = 0.0;
        if (spec.path_spacing_mm > 1e-3f) {
            const double sk = s0 + double(k) * double(spec.path_spacing_mm);
            frac = (s_span > 1e-6) ? std::clamp((sk - s0) / s_span, 0.0, 1.0) : 0.0;
        } else if (count > 1u) {
            frac = loop_full ? (double(k) / double(count)) : (double(k) / double(count - 1u));
        }
        const double sk = std::clamp(s0 + frac * s_span, 0.0, L);

        // Locate segment
        auto it = std::upper_bound(arc.begin(), arc.end(), sk);
        size_t seg = (it == arc.begin()) ? 0u : static_cast<size_t>((it - arc.begin()) - 1);
        if (seg >= M) seg = M - 1u;
        const double seg_len = std::max(1e-9, arc[seg + 1u] - arc[seg]);
        const double lt = std::clamp((sk - arc[seg]) / seg_len, 0.0, 1.0);

        const Vec3d pos_doc = v3_add(v3_mul(pts[seg], 1.0 - lt), v3_mul(pts[seg + 1u], lt));
        const Vec3d tan_k = v3_norm(v3_add(v3_mul(T[seg], 1.0 - lt), v3_mul(T[seg + 1u], lt)), T[seg]);
        Vec3d n_k = v3_norm(v3_add(v3_mul(N[seg], 1.0 - lt), v3_mul(N[seg + 1u], lt)), N[seg]);
        n_k = v3_norm(v3_sub(n_k, v3_mul(tan_k, v3_dot(n_k, tan_k))), N[seg]);
        if (std::abs(spec.path_twist_deg) > 1e-4f) {
            n_k = v3_norm(rodrigues_rot(n_k, tan_k, double(spec.path_twist_deg) * frac * deg2rad), n_k);
        }
        const Vec3d b_k = v3_norm(v3_cross(tan_k, n_k), B[seg]);

        TransformTrs inst = make_scaled(base_tr, k);
        if (map_to_owner_obj) {
            const Vec3d d_loc = mat3d_mul_vec(inv_R_owner, v3_sub(pos_doc, T_owner));
            inst.t = {
                static_cast<float>(d_loc[0] / S_owner[0]),
                static_cast<float>(d_loc[1] / S_owner[1]),
                static_cast<float>(d_loc[2] / S_owner[2]),
            };
        } else {
            inst.t = {static_cast<float>(pos_doc[0]), static_cast<float>(pos_doc[1]), static_cast<float>(pos_doc[2])};
        }

        if (spec.path_align_tangent) {
            // Basis columns (N, B, T) -> orthogonal det = +1
            const std::array<double, 9> R_frame{
                n_k[0], n_k[1], n_k[2],
                b_k[0], b_k[1], b_k[2],
                tan_k[0], tan_k[1], tan_k[2],
            };
            const auto R_doc_inst = mat3d_mul(R_frame, R_base);
            const auto R_final = map_to_owner_obj ? mat3d_mul(inv_R_owner, R_doc_inst) : R_doc_inst;
            for (int ri = 0; ri < 9; ++ri) inst.r[ri] = static_cast<float>(R_final[ri]);
        }
        if (obj_has_parent) {
            inst = world_to_parent_local_transform(parent_w, inst);
        }
        res.push_back(inst);
    }
    return res;
}

} // namespace

bool is_curve_op_type(std::string_view type) noexcept {
    return type == "tube" || type == "pipe" || type == "bezier";
}

bool populate_curve_points_from_extra_fields(CsgOpNode& op) {
    if (!op.curve_points.empty()) return true;
    auto find_ef = [&](const char* key) -> const ExtraField* {
        for (const auto& ef : op.extra_fields) {
            if (ef.key == key) return &ef;
        }
        return nullptr;
    };
    auto parse_floats = [](const std::string& str) {
        std::vector<float> vals;
        const char* p = str.c_str();
        while (*p) {
            while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
            if (!*p) break;
            char* endp = nullptr;
            const double dv = std::strtod(p, &endp);
            if (endp == p) break;
            if (std::isfinite(dv)) vals.push_back(static_cast<float>(dv));
            p = endp;
        }
        return vals;
    };
    auto ef_int = [&](const char* key, int def_val) -> int {
        const auto* ef = find_ef(key);
        if (!ef || ef->value.empty()) return def_val;
        char* endp = nullptr;
        const long v = std::strtol(ef->value.c_str(), &endp, 10);
        return (endp != ef->value.c_str()) ? static_cast<int>(v) : def_val;
    };
    auto ef_float = [&](const char* key, float def_val) -> float {
        const auto* ef = find_ef(key);
        if (!ef || ef->value.empty()) return def_val;
        char* endp = nullptr;
        const double v = std::strtod(ef->value.c_str(), &endp);
        return (endp != ef->value.c_str() && std::isfinite(v)) ? static_cast<float>(v) : def_val;
    };

    const auto* v_ef = find_ef("v");
    if (!v_ef) return false;
    const std::vector<float> coords = parse_floats(v_ef->value);
    if (coords.size() < 6u) return false;

    const size_t n_pts = std::min<size_t>(coords.size() / 3u, kMaxCurvePoints);
    const bool is_3d = (ef_int("v_3d", 0) != 0);
    const bool is_poly = (ef_int("poly", 0) != 0);
    const float line_w = ef_float("line_w", -1.0f);
    std::vector<float> vs_vals;
    if (const auto* vs_ef = find_ef("v_s")) {
        vs_vals = parse_floats(vs_ef->value);
    }

    auto rad_for = [&](size_t i) -> float {
        if (line_w > 0.02f) return line_w;
        if (vs_vals.size() >= (i + 1u) * 3u && vs_vals[i * 3u] > 0.02f) return vs_vals[i * 3u];
        return std::max(0.1f, op.transform.s[2]);
    };

    op.curve_is_3d = is_3d;
    if (op.op == "torus") {
        op.closed = true;
        op.has_closed = true;
    }
    if (op.has_cone_pct && op.cone_pct > 1e-4f) {
        op.tube_size_mode = TubeSizeMode::LinearTaper;
        op.tube_profile.taper_start = 1.0f;
        op.tube_profile.taper_end = std::clamp(1.0f - op.cone_pct, 0.12f, 1.0f);
        op.tube_profile.taper_len_start_u = 0.0f;
        op.tube_profile.taper_len_end_u = 1.0f;
    }

    auto pt3 = [&](size_t i) -> std::array<float, 3> {
        return {coords[i * 3u + 0u], coords[i * 3u + 1u], is_3d ? coords[i * 3u + 2u] : 0.0f};
    };

    op.curve_points.clear();
    if (!is_poly && n_pts == 3u && !op.closed) {
        op.curve_mode = CurveInterpMode::BezierCubic;
        const auto p0 = pt3(0);
        const auto p1 = pt3(1);
        const auto p2 = pt3(2);
        CurvePointNode c0{p0, rad_for(0), true, {}, {2.0f / 3.0f * (p1[0] - p0[0]), 2.0f / 3.0f * (p1[1] - p0[1]), 2.0f / 3.0f * (p1[2] - p0[2])}, true};
        CurvePointNode c1{p2, rad_for(2), true, {2.0f / 3.0f * (p1[0] - p2[0]), 2.0f / 3.0f * (p1[1] - p2[1]), 2.0f / 3.0f * (p1[2] - p2[2])}, {}, true};
        op.curve_points = {c0, c1};
    } else if (!is_poly && n_pts == 4u && !op.closed) {
        op.curve_mode = CurveInterpMode::BezierCubic;
        const auto p0 = pt3(0);
        const auto p1 = pt3(1);
        const auto p2 = pt3(2);
        const auto p3 = pt3(3);
        CurvePointNode c0{p0, rad_for(0), true, {}, {p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]}, true};
        CurvePointNode c1{p3, rad_for(3), true, {p2[0] - p3[0], p2[1] - p3[1], p2[2] - p3[2]}, {}, true};
        op.curve_points = {c0, c1};
    } else {
        op.curve_mode = is_poly ? CurveInterpMode::Polyline : (n_pts <= 2u ? CurveInterpMode::Polyline : CurveInterpMode::CatmullRom);
        op.curve_points.reserve(n_pts);
        for (size_t i = 0; i < n_pts; ++i) {
            op.curve_points.push_back(CurvePointNode{pt3(i), rad_for(i), false, {}, {}, true});
        }
    }
    return op.curve_points.size() >= 2u;
}

void apply_tube_section_preset(CsgOpNode& op, int section_preset_id) {
    float avg_r = 2.2f;
    if (!op.curve_points.empty()) {
        double sum = 0.0;
        for (const auto& cp : op.curve_points) sum += cp.radius_mm;
        avg_r = std::max(0.2f, static_cast<float>(sum / double(op.curve_points.size())));
    }
    op.tube_section_verts.clear();
    op.tube_section_holes.clear();
    op.tube_section_aspect = 1.0f;
    op.tube_section_wall_mm = 0.0f;

    switch (section_preset_id) {
    case 0: // Circle
        op.tube_section = TubeSectionKind::Circle;
        break;
    case 1: // Square (4-gon Rounded)
        op.tube_section = TubeSectionKind::NGon;
        op.tube_section_sides = 4u;
        op.tube_section_round = 0.16f;
        break;
    case 2: // Hollow Square Pipe
        op.tube_section = TubeSectionKind::NGon;
        op.tube_section_sides = 4u;
        op.tube_section_round = 0.14f;
        op.tube_section_wall_mm = std::max(0.35f, avg_r * 0.28f);
        op.tube_cap_start = 1u;
        op.tube_cap_end = 1u;
        break;
    case 3: // Hex (6-gon)
        op.tube_section = TubeSectionKind::NGon;
        op.tube_section_sides = 6u;
        op.tube_section_round = 0.12f;
        break;
    case 4: // Rail Tie / I-Beam
        op.tube_section = TubeSectionKind::Custom2D;
        op.tube_section_verts = {
            {-0.88f, -1.00f, 0.04f}, { 0.88f, -1.00f, 0.04f},
            { 0.88f, -0.68f, 0.04f}, { 0.22f, -0.68f, 0.14f},
            { 0.22f,  0.68f, 0.14f}, { 0.88f,  0.68f, 0.04f},
            { 0.88f,  1.00f, 0.04f}, {-0.88f,  1.00f, 0.04f},
            {-0.88f,  0.68f, 0.04f}, {-0.22f,  0.68f, 0.14f},
            {-0.22f, -0.68f, 0.14f}, {-0.88f, -0.68f, 0.04f}
        };
        break;
    case 5: // C-Channel
        op.tube_section = TubeSectionKind::Custom2D;
        op.tube_section_verts = {
            {-0.85f, -1.00f, 0.05f}, { 0.85f, -1.00f, 0.05f},
            { 0.85f, -0.62f, 0.04f}, {-0.38f, -0.62f, 0.12f},
            {-0.38f,  0.62f, 0.12f}, { 0.85f,  0.62f, 0.04f},
            { 0.85f,  1.00f, 0.05f}, {-0.85f,  1.00f, 0.05f}
        };
        break;
    case 6: { // Twin-Duct Hollow
        op.tube_section = TubeSectionKind::Custom2D;
        op.tube_section_verts = {
            {-1.00f, -0.62f, 0.18f}, { 1.00f, -0.62f, 0.18f},
            { 1.00f,  0.62f, 0.18f}, {-1.00f,  0.62f, 0.18f}
        };
        auto make_hole = [](float cx, float r) {
            std::vector<std::array<float, 3>> h;
            for (int k = 0; k < 8; ++k) {
                const float ang = 6.2831853f * (float(k) / 8.0f);
                h.push_back({cx + r * std::cos(ang), r * std::sin(ang), 0.0f});
            }
            return h;
        };
        op.tube_section_holes.push_back(make_hole(-0.46f, 0.30f));
        op.tube_section_holes.push_back(make_hole( 0.46f, 0.30f));
        op.tube_cap_start = 1u;
        op.tube_cap_end = 1u;
        break;
    }
    case 7: // Rhombus
    default:
        op.tube_section = TubeSectionKind::Rhombus;
        break;
    }
}

void apply_tube_segment_preset(CsgOpNode& op, int segment_preset_id) {
    float avg_r = 2.2f;
    if (!op.curve_points.empty()) {
        double sum = 0.0;
        for (const auto& cp : op.curve_points) sum += cp.radius_mm;
        avg_r = std::max(0.2f, static_cast<float>(sum / double(op.curve_points.size())));
    }
    op.tube_corrugation.smooth_joints = true;
    op.tube_segment_profile.clear();

    switch (segment_preset_id) {
    case 0: // None
        op.tube_corrugation.enabled = false;
        break;
    case 1: // Smooth Bellows
        op.tube_corrugation.enabled = true;
        op.tube_corrugation.style = TubeRibStyle::SmoothWave;
        op.tube_corrugation.period_mm = std::max(1.0f, avg_r * 1.40f);
        op.tube_corrugation.amp_mm = std::max(0.15f, avg_r * 0.28f);
        op.tube_corrugation.crest_duty = 0.50f;
        break;
    case 2: // Accordion Bellows
        op.tube_corrugation.enabled = true;
        op.tube_corrugation.style = TubeRibStyle::BellowsTrap;
        op.tube_corrugation.period_mm = std::max(1.0f, avg_r * 1.35f);
        op.tube_corrugation.amp_mm = std::max(0.15f, avg_r * 0.30f);
        op.tube_corrugation.crest_duty = 0.46f;
        break;
    case 3: // Cooling Fins
        op.tube_corrugation.enabled = true;
        op.tube_corrugation.style = TubeRibStyle::SharpFin;
        op.tube_corrugation.period_mm = std::max(0.9f, avg_r * 0.95f);
        op.tube_corrugation.amp_mm = std::max(0.20f, avg_r * 0.40f);
        op.tube_corrugation.crest_duty = 0.32f;
        break;
    case 4: // Ball Armor
        op.tube_corrugation.enabled = true;
        op.tube_corrugation.style = TubeRibStyle::CustomProfile;
        op.tube_corrugation.period_mm = std::max(1.4f, avg_r * 1.60f);
        op.tube_corrugation.amp_mm = std::max(0.16f, avg_r * 0.26f);
        op.tube_segment_profile = {
            {0.00f, -0.75f, 0.0f}, {0.14f, 0.15f, 0.08f},
            {0.32f,  0.85f, 0.12f}, {0.50f, 1.00f, 0.16f},
            {0.68f,  0.85f, 0.12f}, {0.86f, 0.15f, 0.08f},
            {1.00f, -0.75f, 0.0f}
        };
        break;
    case 5: // Stepped Bayonet
        op.tube_corrugation.enabled = true;
        op.tube_corrugation.style = TubeRibStyle::CustomProfile;
        op.tube_corrugation.period_mm = std::max(1.5f, avg_r * 1.80f);
        op.tube_corrugation.amp_mm = std::max(0.16f, avg_r * 0.25f);
        op.tube_segment_profile = {
            {0.00f, -0.60f, 0.0f}, {0.18f, -0.60f, 0.04f},
            {0.22f,  0.85f, 0.05f}, {0.52f,  0.85f, 0.05f},
            {0.56f,  0.20f, 0.04f}, {0.78f,  0.20f, 0.04f},
            {0.82f, -0.60f, 0.04f}, {1.00f, -0.60f, 0.0f}
        };
        break;
    case 6: // O-Ring Grooves
        op.tube_corrugation.enabled = true;
        op.tube_corrugation.style = TubeRibStyle::CustomProfile;
        op.tube_corrugation.period_mm = std::max(1.5f, avg_r * 1.70f);
        op.tube_corrugation.amp_mm = std::max(0.15f, avg_r * 0.22f);
        op.tube_segment_profile = {
            {0.00f,  0.65f, 0.0f}, {0.32f,  0.65f, 0.05f},
            {0.38f, -0.45f, 0.08f}, {0.50f, -0.85f, 0.10f},
            {0.62f, -0.45f, 0.08f}, {0.68f,  0.65f, 0.05f},
            {1.00f,  0.65f, 0.0f}
        };
        break;
    case 7: // Dovetail Ribs
    default:
        op.tube_corrugation.enabled = true;
        op.tube_corrugation.style = TubeRibStyle::CustomProfile;
        op.tube_corrugation.period_mm = std::max(1.5f, avg_r * 1.80f);
        op.tube_corrugation.amp_mm = std::max(0.18f, avg_r * 0.28f);
        op.tube_segment_profile = {
            {0.00f, -0.75f, 0.0f}, {0.28f, -0.75f, 0.04f},
            {0.20f,  0.85f, 0.06f}, {0.80f,  0.85f, 0.06f},
            {0.72f, -0.75f, 0.04f}, {1.00f, -0.75f, 0.0f}
        };
        break;
    }
}

void apply_tube_preset(CsgOpNode& op, int preset_id) {
    float avg_r = 2.2f;
    if (!op.curve_points.empty()) {
        double sum = 0.0;
        for (const auto& cp : op.curve_points) sum += cp.radius_mm;
        avg_r = std::max(0.2f, static_cast<float>(sum / double(op.curve_points.size())));
    }
    op.tube_struct_mode = TubeStructMode::Solid;
    op.tube_section_aspect = 1.0f;
    op.tube_section_sides = 6u;
    op.tube_section_round = 0.15f;
    op.tube_section_wall_mm = 0.0f;
    op.tube_section_verts.clear();
    op.tube_section_holes.clear();
    op.tube_segment_profile.clear();
    op.tube_corrugation.phase_rad = 0.0f;
    op.pipe_auto_joints = false;
    op.pipe_joint_kind = PipeJointKind::None;
    op.tube_bundle_sub_twist_mm = -22.0f;
    op.tube_bundle_sub_gap_mm = 0.12f;

    if (preset_id >= 3) {
        op.curve_mode = CurveInterpMode::BezierCubic;
        op.tube_size_mode = TubeSizeMode::Uniform;
        op.tube_profile = {};
        op.tube_corrugation.enabled = false;
        op.tube_corrugation.smooth_joints = true;
        op.tube_cap_start = 1u;
        op.tube_cap_end = 1u;
        op.tube_fittings.clear();
        switch (preset_id) {
        case 3: // Hollow Square Pipe
            apply_tube_section_preset(op, 2);
            break;
        case 4: // Rail Tie / I-Beam
            apply_tube_section_preset(op, 4);
            break;
        case 5: // Hex Armored Conduit
            apply_tube_section_preset(op, 3);
            apply_tube_segment_preset(op, 4);
            op.tube_cap_start = 0u;
            op.tube_cap_end = 0u;
            op.tube_fittings.push_back({TubeFittingKind::Collar, 0.04f, std::max(1.5f, avg_r * 0.9f), std::max(0.3f, avg_r * 0.25f), 0.25f, -1});
            op.tube_fittings.push_back({TubeFittingKind::Collar, 0.96f, std::max(1.5f, avg_r * 0.9f), std::max(0.3f, avg_r * 0.25f), 0.25f, -1});
            break;
        case 6: // Coil Spring (Round)
            op.tube_struct_mode = TubeStructMode::CoilSpring;
            op.tube_section = TubeSectionKind::Circle;
            op.tube_coil_pitch_mm = std::max(1.6f, avg_r * 1.05f);
            op.tube_coil_wire_r_mm = std::max(0.35f, avg_r * 0.26f);
            op.tube_coil_flat_ends = false;
            break;
        case 7: // Die Spring (Square)
            op.tube_struct_mode = TubeStructMode::CoilSpring;
            op.tube_section = TubeSectionKind::NGon;
            op.tube_section_sides = 4u;
            op.tube_section_round = 0.16f;
            op.tube_coil_pitch_mm = std::max(1.8f, avg_r * 1.15f);
            op.tube_coil_wire_r_mm = std::max(0.35f, avg_r * 0.28f);
            op.tube_coil_flat_ends = true;
            break;
        case 8: // Wire Bundle 7x
            op.tube_struct_mode = TubeStructMode::WireBundle;
            op.tube_section = TubeSectionKind::Circle;
            op.tube_bundle_count = 7u;
            op.tube_bundle_layout = 1u;
            op.tube_bundle_twist_mm = std::max(12.0f, avg_r * 14.0f);
            op.tube_bundle_gap_mm = std::max(0.06f, avg_r * 0.06f);
            op.tube_fittings.push_back({TubeFittingKind::Collar, 0.05f, std::max(1.5f, avg_r * 0.85f), std::max(0.25f, avg_r * 0.22f), 0.2f, -1});
            op.tube_fittings.push_back({TubeFittingKind::Collar, 0.95f, std::max(1.5f, avg_r * 0.85f), std::max(0.25f, avg_r * 0.22f), 0.2f, -1});
            break;
        case 9: // Parallel Bus 12x
            op.tube_struct_mode = TubeStructMode::WireBundle;
            op.tube_section = TubeSectionKind::Circle;
            op.tube_bundle_count = 12u;
            op.tube_bundle_layout = 0u;
            op.tube_bundle_twist_mm = 0.0f;
            op.tube_bundle_gap_mm = std::max(0.05f, avg_r * 0.05f);
            break;
        case 10: // Steel Wire Rope 7x7 + ThimbleEye & FerruleSleeve
            op.tube_struct_mode = TubeStructMode::WireBundle;
            op.tube_section = TubeSectionKind::Circle;
            op.tube_bundle_count = 7u;
            op.tube_bundle_layout = 2u;
            op.tube_bundle_twist_mm = std::max(14.0f, avg_r * 16.0f);
            op.tube_bundle_sub_twist_mm = -0.38f * op.tube_bundle_twist_mm;
            op.tube_bundle_gap_mm = std::max(0.04f, avg_r * 0.05f);
            op.tube_bundle_sub_gap_mm = std::max(0.015f, avg_r * 0.02f);
            op.tube_cap_start = 1u;
            op.tube_cap_end = 1u;
            op.tube_fittings.push_back({TubeFittingKind::FerruleSleeve, 0.04f, std::max(2.2f, avg_r * 1.4f), std::max(0.35f, avg_r * 0.35f), 0.25f, -1});
            op.tube_fittings.push_back({TubeFittingKind::Turnbuckle, 0.50f, std::max(4.5f, avg_r * 2.8f), std::max(0.50f, avg_r * 0.55f), 0.25f, -1});
            op.tube_fittings.push_back({TubeFittingKind::ThimbleEye, 0.97f, std::max(2.4f, avg_r * 1.5f), std::max(0.45f, avg_r * 0.45f), 0.25f, -1});
            break;
        case 11: // Plumbing Pipe (Hollow + SocketBell + Elbow + UnionHexNut)
            op.curve_mode = CurveInterpMode::PipePath;
            op.tube_struct_mode = TubeStructMode::Solid;
            op.tube_section = TubeSectionKind::Circle;
            op.tube_section_wall_mm = std::max(0.28f, avg_r * 0.26f);
            op.pipe_fillet_mm = std::max(2.0f, avg_r * 2.2f);
            op.pipe_auto_joints = true;
            op.pipe_joint_kind = PipeJointKind::SocketBell;
            op.pipe_joint_scale = 1.30f;
            op.tube_cap_start = 1u;
            op.tube_cap_end = 1u;
            op.tube_fittings.push_back({TubeFittingKind::Flange, 0.03f, std::max(1.6f, avg_r * 0.8f), std::max(0.45f, avg_r * 0.45f), 0.25f, -1});
            op.tube_fittings.push_back({TubeFittingKind::HexNut, 0.97f, std::max(2.0f, avg_r * 1.0f), std::max(0.45f, avg_r * 0.42f), 0.25f, -1});
            break;
        case 12: // Flanged Manifold Pipe (Hollow + Bolted Flanges + Elbows)
        default:
            op.curve_mode = CurveInterpMode::PipePath;
            op.tube_struct_mode = TubeStructMode::Solid;
            op.tube_section = TubeSectionKind::Circle;
            op.tube_section_wall_mm = std::max(0.32f, avg_r * 0.28f);
            op.pipe_fillet_mm = std::max(2.2f, avg_r * 2.4f);
            op.pipe_auto_joints = true;
            op.pipe_joint_kind = PipeJointKind::FlangeBolted;
            op.pipe_joint_scale = 1.35f;
            op.tube_cap_start = 1u;
            op.tube_cap_end = 1u;
            break;
        }
        return;
    }

    if (preset_id == 0) {
        // Smooth Hydraulic
        op.curve_mode = CurveInterpMode::BezierCubic;
        op.tube_section = TubeSectionKind::Circle;
        op.tube_size_mode = TubeSizeMode::Variable;
        op.tube_profile = {};
        op.tube_corrugation.enabled = false;
        op.tube_corrugation.smooth_joints = true;
        op.tube_cap_start = 0u;
        op.tube_cap_end = 0u;
    } else if (preset_id == 1) {
        // Corrugated Bellows + End Collars
        op.tube_section = TubeSectionKind::Circle;
        op.tube_size_mode = TubeSizeMode::Uniform;
        op.tube_profile = {};
        op.tube_corrugation.enabled = true;
        op.tube_corrugation.style = TubeRibStyle::BellowsTrap;
        op.tube_corrugation.period_mm = std::max(1.0f, avg_r * 1.4f);
        op.tube_corrugation.amp_mm = std::max(0.15f, avg_r * 0.28f);
        op.tube_corrugation.crest_duty = 0.50f;
        op.tube_corrugation.smooth_joints = true;
        op.tube_cap_start = 1u;
        op.tube_cap_end = 1u;
        if (op.tube_fittings.empty()) {
            op.tube_fittings.push_back({TubeFittingKind::Collar, 0.04f, std::max(1.5f, avg_r * 0.9f), std::max(0.3f, avg_r * 0.28f), 0.25f, -1});
            op.tube_fittings.push_back({TubeFittingKind::Collar, 0.96f, std::max(1.5f, avg_r * 0.9f), std::max(0.3f, avg_r * 0.28f), 0.25f, -1});
        }
    } else if (preset_id == 2) {
        // Tapered Hose
        op.curve_mode = CurveInterpMode::BezierCubic;
        op.tube_section = TubeSectionKind::Circle;
        op.tube_corrugation.enabled = false;
        op.tube_size_mode = TubeSizeMode::LinearTaper;
        op.tube_profile.taper_start = 1.40f;
        op.tube_profile.taper_end = 0.60f;
        op.tube_profile.taper_len_start_u = 0.35f;
        op.tube_profile.taper_len_end_u = 0.45f;
        op.tube_profile.bulge_amp_mm = avg_r * 0.22f;
        op.tube_profile.bulge_pos_u = 0.50f;
        op.tube_profile.bulge_width_u = 0.28f;
    }
}

bool evaluate_curve_polyline_for_op(const CsgOpNode& op,
                                    std::vector<std::array<float, 3>>& out_pts,
                                    std::vector<float>& out_radii,
                                    bool& out_closed,
                                    uint32_t subdivisions_per_span) {
    out_pts.clear();
    out_radii.clear();
    out_closed = op.closed;

    if (op.curve_points.empty()) {
        if (op.stroke_samples.size() < 2u) return false;
        for (const auto& s : op.stroke_samples) {
            out_pts.push_back(s.p);
            out_radii.push_back(std::max(0.05f, s.r));
        }
        return true;
    }

    const size_t n_pts = std::min<size_t>(op.curve_points.size(), kMaxCurvePoints);
    if (n_pts < 2u) return false;

    const float plane_z = op.curve_points[0].pos[2];
    auto pt_at = [&](size_t idx) -> Vec3d {
        const auto& p = op.curve_points[idx].pos;
        return {double(p[0]), double(p[1]), op.curve_is_3d ? double(p[2]) : double(plane_z)};
    };
    auto r_at = [&](size_t idx) -> float {
        return std::max(0.05f, op.curve_points[idx].radius_mm);
    };

    const uint32_t sub = std::clamp(subdivisions_per_span, 2u, 32u);
    std::vector<Vec3d> raw_pts;
    std::vector<float> raw_r;

    if (op.curve_mode == CurveInterpMode::Polyline) {
        for (size_t i = 0; i < n_pts; ++i) {
            raw_pts.push_back(pt_at(i));
            raw_r.push_back(r_at(i));
        }
    } else if (op.curve_mode == CurveInterpMode::PipePath) {
        const float rf = std::max(0.0f, op.pipe_fillet_mm);
        for (size_t i = 0; i < n_pts; ++i) {
            const bool is_end = (!op.closed && (i == 0u || i + 1u == n_pts));
            if (is_end || !op.curve_points[i].smooth_corner || rf < 0.05f) {
                raw_pts.push_back(pt_at(i));
                raw_r.push_back(r_at(i));
                continue;
            }
            const size_t i_prev = (i == 0u) ? (n_pts - 1u) : (i - 1u);
            const size_t i_next = (i + 1u) % n_pts;
            const Vec3d P0 = pt_at(i_prev);
            const Vec3d P1 = pt_at(i);
            const Vec3d P2 = pt_at(i_next);
            const Vec3d d1 = v3_sub(P1, P0);
            const Vec3d d2 = v3_sub(P2, P1);
            const double len1 = v3_len(d1);
            const double len2 = v3_len(d2);
            if (len1 < 1e-4 || len2 < 1e-4) {
                raw_pts.push_back(P1);
                raw_r.push_back(r_at(i));
                continue;
            }
            const Vec3d u1 = v3_mul(d1, 1.0 / len1);
            const Vec3d u2 = v3_mul(d2, 1.0 / len2);
            const double cos_turn = std::clamp(v3_dot(u1, u2), -0.9999, 0.9999);
            if (cos_turn > 0.999) {
                raw_pts.push_back(P1);
                raw_r.push_back(r_at(i));
                continue;
            }
            const double turn_half = 0.5 * std::acos(cos_turn);
            const double t_req = double(rf) * std::tan(turn_half);
            const double t_trim = std::min(t_req, 0.45 * std::min(len1, len2));
            if (t_trim < 0.05) {
                raw_pts.push_back(P1);
                raw_r.push_back(r_at(i));
                continue;
            }
            const Vec3d A = v3_sub(P1, v3_mul(u1, t_trim));
            const Vec3d B = v3_add(P1, v3_mul(u2, t_trim));
            const float ri = r_at(i);
            for (uint32_t s = 0; s <= sub; ++s) {
                const double t = double(s) / double(sub);
                const double om = 1.0 - t;
                // Rational quadratic Bezier for exact circular fillet arc!
                const double w = cos_turn > -0.99 ? std::cos(turn_half) : 1.0;
                const double denom = om * om + 2.0 * om * t * w + t * t;
                const Vec3d num = v3_add(v3_mul(A, om * om), v3_add(v3_mul(P1, 2.0 * om * t * w), v3_mul(B, t * t)));
                raw_pts.push_back(v3_mul(num, 1.0 / std::max(1e-8, denom)));
                raw_r.push_back(ri);
            }
        }
    } else {
        // BezierCubic or CatmullRom
        const size_t spans = op.closed ? n_pts : (n_pts - 1u);
        for (size_t sp = 0; sp < spans; ++sp) {
            const size_t i0 = sp;
            const size_t i1 = (sp + 1u) % n_pts;
            const Vec3d P0 = pt_at(i0);
            const Vec3d P3 = pt_at(i1);
            Vec3d P1{}, P2{};
            if (op.curve_mode == CurveInterpMode::BezierCubic &&
                (op.curve_points[i0].has_handles || op.curve_points[i1].has_handles)) {
                const auto& c0 = op.curve_points[i0];
                const auto& c1 = op.curve_points[i1];
                const Vec3d h_out = c0.has_handles
                    ? Vec3d{c0.handle_out[0], c0.handle_out[1], op.curve_is_3d ? c0.handle_out[2] : 0.0}
                    : v3_mul(v3_sub(P3, P0), 0.3333333);
                const Vec3d h_in = c1.has_handles
                    ? Vec3d{c1.handle_in[0], c1.handle_in[1], op.curve_is_3d ? c1.handle_in[2] : 0.0}
                    : v3_mul(v3_sub(P0, P3), 0.3333333);
                P1 = v3_add(P0, h_out);
                P2 = v3_add(P3, h_in);
            } else {
                const size_t i_prev = (i0 == 0u) ? (op.closed ? (n_pts - 1u) : 0u) : (i0 - 1u);
                const size_t i_next = (i1 + 1u < n_pts) ? (i1 + 1u) : (op.closed ? 0u : i1);
                const Vec3d Pm = pt_at(i_prev);
                const Vec3d Pp = pt_at(i_next);
                P1 = op.curve_points[i0].smooth_corner ? v3_add(P0, v3_mul(v3_sub(P3, Pm), 1.0 / 6.0)) : P0;
                P2 = op.curve_points[i1].smooth_corner ? v3_sub(P3, v3_mul(v3_sub(Pp, P0), 1.0 / 6.0)) : P3;
            }
            const float r0 = r_at(i0);
            const float r1 = r_at(i1);
            const uint32_t s_end = (sp + 1u == spans && !op.closed) ? sub : (sub - 1u);
            for (uint32_t s = 0; s <= s_end; ++s) {
                const double t = double(s) / double(sub);
                const double om = 1.0 - t;
                const Vec3d p = v3_add(
                    v3_add(v3_mul(P0, om * om * om), v3_mul(P1, 3.0 * om * om * t)),
                    v3_add(v3_mul(P2, 3.0 * om * t * t), v3_mul(P3, t * t * t)));
                raw_pts.push_back(p);
                raw_r.push_back(static_cast<float>(r0 * om + r1 * t));
            }
        }
    }

    if (raw_pts.size() < 2u) return false;
    std::vector<double> cum(raw_pts.size(), 0.0);
    for (size_t i = 1; i < raw_pts.size(); ++i) {
        cum[i] = cum[i - 1u] + v3_len(v3_sub(raw_pts[i], raw_pts[i - 1u]));
    }
    const double total_len = std::max(1e-6, cum.back());
    out_pts.reserve(raw_pts.size());
    out_radii.reserve(raw_pts.size());
    for (size_t i = 0; i < raw_pts.size(); ++i) {
        const double u = cum[i] / total_len;
        out_pts.push_back({static_cast<float>(raw_pts[i][0]), static_cast<float>(raw_pts[i][1]), static_cast<float>(raw_pts[i][2])});
        out_radii.push_back(eval_tube_radius_at_u(op, u, raw_r[i]));
    }
    return out_pts.size() >= 2u;
}

namespace {

std::vector<std::array<float, 3>> make_default_loft_loop(uint32_t n_pts = 8u, float rx = 1.0f, float ry = 1.0f, float vr = 0.18f) {
    std::vector<std::array<float, 3>> verts;
    const uint32_t n = std::clamp(n_pts, 4u, kMaxLoftVerts);
    verts.reserve(n);
    constexpr double kTwoPi = 6.28318530717958647692;
    for (uint32_t i = 0u; i < n; ++i) {
        const double a = (kTwoPi * double(i)) / double(n);
        verts.push_back({static_cast<float>(double(rx) * std::cos(a)),
                         static_cast<float>(double(ry) * std::sin(a)),
                         vr});
    }
    return verts;
}

std::vector<std::array<float, 3>> resample_closed_loft_verts(const std::vector<std::array<float, 3>>& src, size_t target_n) {
    const size_t n = std::clamp(target_n, size_t(3u), size_t(kMaxLoftVerts));
    if (src.size() < 3u) return make_default_loft_loop(static_cast<uint32_t>(n), 1.0f, 1.0f, 0.0f);
    if (src.size() == n) return src;
    std::vector<double> cum(src.size() + 1u, 0.0);
    for (size_t i = 0u; i < src.size(); ++i) {
        const size_t j = (i + 1u) % src.size();
        const double dl = std::hypot(double(src[j][0]) - double(src[i][0]),
                                     double(src[j][1]) - double(src[i][1]));
        cum[i + 1u] = cum[i] + std::max(1e-6, dl);
    }
    const double total = std::max(1e-6, cum.back());
    std::vector<std::array<float, 3>> out;
    out.reserve(n);
    size_t si = 0u;
    for (size_t k = 0u; k < n; ++k) {
        const double t_dist = total * (double(k) / double(n));
        while (si + 1u < src.size() && cum[si + 1u] < t_dist) ++si;
        const size_t sj = (si + 1u) % src.size();
        const double seg = std::max(1e-6, cum[si + 1u] - cum[si]);
        const double f = std::clamp((t_dist - cum[si]) / seg, 0.0, 1.0);
        out.push_back({
            static_cast<float>(double(src[si][0]) + (double(src[sj][0]) - double(src[si][0])) * f),
            static_cast<float>(double(src[si][1]) + (double(src[sj][1]) - double(src[si][1])) * f),
            static_cast<float>(double(src[si][2]) + (double(src[sj][2]) - double(src[si][2])) * f),
        });
    }
    return out;
}

Vec3d zup_doc_to_yup(const SceneDocument& doc, const Vec3d& p) noexcept {
    return doc.z_up_coords ? Vec3d{p[0], p[2], -p[1]} : p;
}

} // namespace

void ensure_default_loft_stations(CsgOpNode& op) {
    if (op.tube_loft_stations.size() >= 2u) {
        normalize_loft_stations(op, nullptr);
        return;
    }
    if (op.tube_loft_stations.size() == 1u) {
        TubeLoftStation s0 = op.tube_loft_stations[0];
        if (s0.verts.size() < 3u) s0.verts = make_default_loft_loop(8u, 1.0f, 1.0f, 0.16f);
        s0.u = 0.0f;
        TubeLoftStation s1 = s0;
        s1.u = 1.0f;
        op.tube_loft_stations = {std::move(s0), std::move(s1)};
        return;
    }
    op.tube_loft_stations.clear();
    op.tube_loft_stations.push_back({0.0f, 0.85f, 0.85f, 0.0f, 0.0f, make_default_loft_loop(8u, 1.0f, 1.0f, 0.16f)});
    op.tube_loft_stations.push_back({0.5f, 1.30f, 0.90f, 0.0f, 0.0f, make_default_loft_loop(8u, 1.0f, 1.0f, 0.16f)});
    op.tube_loft_stations.push_back({1.0f, 0.75f, 0.75f, 0.0f, 0.0f, make_default_loft_loop(8u, 1.0f, 1.0f, 0.16f)});
}

void normalize_loft_stations(CsgOpNode& op, int32_t* track_station_idx) {
    if (op.tube_loft_stations.empty()) return;
    if (op.tube_loft_stations.size() > kMaxLoftStations) {
        op.tube_loft_stations.resize(kMaxLoftStations);
    }
    std::vector<std::pair<size_t, TubeLoftStation>> tagged;
    tagged.reserve(op.tube_loft_stations.size());
    for (size_t i = 0u; i < op.tube_loft_stations.size(); ++i) {
        TubeLoftStation st = std::move(op.tube_loft_stations[i]);
        st.u = std::clamp(std::isfinite(st.u) ? st.u : 0.0f, 0.0f, 1.0f);
        st.scale_x = std::clamp(std::isfinite(st.scale_x) ? st.scale_x : 1.0f, 0.05f, 20.0f);
        st.scale_y = std::clamp(std::isfinite(st.scale_y) ? st.scale_y : 1.0f, 0.05f, 20.0f);
        if (!std::isfinite(st.roll_rad)) st.roll_rad = 0.0f;
        st.round_v = std::clamp(std::isfinite(st.round_v) ? st.round_v : 0.0f, 0.0f, 1.0f);
        if (st.verts.size() < 3u) st.verts = make_default_loft_loop(8u, 1.0f, 1.0f, 0.16f);
        if (st.verts.size() > kMaxLoftVerts) st.verts = resample_closed_loft_verts(st.verts, kMaxLoftVerts);
        tagged.push_back({i, std::move(st)});
    }
    std::stable_sort(tagged.begin(), tagged.end(), [](const auto& a, const auto& b) {
        return a.second.u < b.second.u;
    });
    const int32_t old_track = track_station_idx ? *track_station_idx : -1;
    op.tube_loft_stations.clear();
    int32_t new_track = old_track;
    for (size_t i = 0u; i < tagged.size(); ++i) {
        if (old_track >= 0 && static_cast<size_t>(old_track) == tagged[i].first) {
            new_track = static_cast<int32_t>(i);
        }
        op.tube_loft_stations.push_back(std::move(tagged[i].second));
    }
    if (track_station_idx) *track_station_idx = new_track;
}

TubeLoftStation interpolate_loft_station_at_u(const CsgOpNode& op, float u) {
    const float uc = std::clamp(std::isfinite(u) ? u : 0.5f, 0.0f, 1.0f);
    if (op.tube_loft_stations.empty()) {
        return {uc, 1.0f, 1.0f, 0.0f, 0.0f, make_default_loft_loop(8u, 1.0f, 1.0f, 0.16f)};
    }
    std::vector<TubeLoftStation> sorted = op.tube_loft_stations;
    std::stable_sort(sorted.begin(), sorted.end(), [](const TubeLoftStation& a, const TubeLoftStation& b) {
        return a.u < b.u;
    });
    if (sorted.size() == 1u || uc <= sorted.front().u) {
        TubeLoftStation out = sorted.front();
        out.u = uc;
        return out;
    }
    if (uc >= sorted.back().u) {
        TubeLoftStation out = sorted.back();
        out.u = uc;
        return out;
    }
    size_t k = 0u;
    while (k + 1u < sorted.size() && sorted[k + 1u].u < uc) ++k;
    const auto& a = sorted[k];
    const auto& b = sorted[std::min(k + 1u, sorted.size() - 1u)];
    const float span = std::max(1e-5f, b.u - a.u);
    const float w = std::clamp((uc - a.u) / span, 0.0f, 1.0f);
    const size_t n_v = std::clamp(std::max(a.verts.size(), b.verts.size()), size_t(3u), size_t(kMaxLoftVerts));
    const auto va = resample_closed_loft_verts(a.verts, n_v);
    const auto vb = resample_closed_loft_verts(b.verts, n_v);
    TubeLoftStation out{};
    out.u = uc;
    out.scale_x = a.scale_x + (b.scale_x - a.scale_x) * w;
    out.scale_y = a.scale_y + (b.scale_y - a.scale_y) * w;
    out.roll_rad = a.roll_rad + (b.roll_rad - a.roll_rad) * w;
    out.round_v = a.round_v + (b.round_v - a.round_v) * w;
    out.verts.reserve(n_v);
    for (size_t i = 0u; i < n_v; ++i) {
        out.verts.push_back({
            va[i][0] + (vb[i][0] - va[i][0]) * w,
            va[i][1] + (vb[i][1] - va[i][1]) * w,
            va[i][2] + (vb[i][2] - va[i][2]) * w,
        });
    }
    return out;
}

int32_t insert_loft_station_sorted(CsgOpNode& op, float u) {
    ensure_default_loft_stations(op);
    if (op.tube_loft_stations.size() >= kMaxLoftStations) return -1;
    TubeLoftStation ns = interpolate_loft_station_at_u(op, u);
    op.tube_loft_stations.push_back(std::move(ns));
    int32_t track = static_cast<int32_t>(op.tube_loft_stations.size() - 1u);
    normalize_loft_stations(op, &track);
    return track;
}

bool sample_tube_spine_world(const SceneDocument& doc,
                             uint32_t object_id,
                             const CsgOpNode& op,
                             uint32_t subdivisions_per_span,
                             std::vector<EvaluatedTubeWorldFrame>& out_frames) noexcept {
    out_frames.clear();
    const ObjectNode* obj = find_object(doc, object_id);
    if (!obj || obj->is_folder()) return false;
    std::vector<std::array<float, 3>> lpts;
    std::vector<float> lrads;
    bool closed = false;
    if (!evaluate_curve_polyline_for_op(op, lpts, lrads, closed, subdivisions_per_span) || lpts.size() < 2u) {
        return false;
    }

    const TransformTrs obj_wtr = effective_object_world_transform(doc, object_id);
    const auto R_op = mat3d_from_r(op.transform.r);
    const auto R_obj = mat3d_from_r(obj_wtr.r);
    const float obj_s_mean = (std::abs(obj_wtr.s[0]) + std::abs(obj_wtr.s[1]) + std::abs(obj_wtr.s[2])) / 3.0f;

    auto map_pt = [&](const std::array<float, 3>& lp) -> Vec3d {
        const Vec3d prot = mat3d_mul_vec(R_op, {double(lp[0]), double(lp[1]), double(lp[2])});
        const Vec3d pobj{
            double(obj_wtr.s[0]) * (double(op.transform.t[0]) + prot[0]),
            double(obj_wtr.s[1]) * (double(op.transform.t[1]) + prot[1]),
            double(obj_wtr.s[2]) * (double(op.transform.t[2]) + prot[2]),
        };
        const Vec3d off = mat3d_mul_vec(R_obj, pobj);
        const Vec3d pd{double(obj_wtr.t[0]) + off[0], double(obj_wtr.t[1]) + off[1], double(obj_wtr.t[2]) + off[2]};
        return zup_doc_to_yup(doc, pd);
    };

    const size_t n = lpts.size();
    std::vector<Vec3d> wpts(n);
    std::vector<double> cum(n, 0.0);
    for (size_t i = 0u; i < n; ++i) {
        wpts[i] = map_pt(lpts[i]);
        if (i > 0u) cum[i] = cum[i - 1u] + v3_len(v3_sub(wpts[i], wpts[i - 1u]));
    }
    const double closed_tail = closed ? v3_len(v3_sub(wpts.front(), wpts.back())) : 0.0;
    const double total_len = std::max(1e-6, cum.back() + closed_tail);

    auto tan_at = [&](size_t i) -> Vec3d {
        if (closed) {
            const size_t ip = (i + n - 1u) % n;
            const size_t in = (i + 1u) % n;
            return v3_norm(v3_sub(wpts[in], wpts[ip]), {0.0, 0.0, 1.0});
        }
        if (i == 0u) return v3_norm(v3_sub(wpts[1], wpts[0]), {0.0, 0.0, 1.0});
        if (i + 1u == n) return v3_norm(v3_sub(wpts[n - 1u], wpts[n - 2u]), {0.0, 0.0, 1.0});
        return v3_norm(v3_sub(wpts[i + 1u], wpts[i - 1u]), {0.0, 0.0, 1.0});
    };

    out_frames.resize(n);
    const Vec3d T0 = tan_at(0u);
    const Vec3d ref0 = (std::abs(T0[1]) < 0.9) ? Vec3d{0.0, 1.0, 0.0} : Vec3d{1.0, 0.0, 0.0};
    Vec3d N_cur = v3_norm(v3_sub(ref0, v3_mul(T0, v3_dot(ref0, T0))), {1.0, 0.0, 0.0});
    const Vec3d N0_ref = N_cur;
    for (size_t i = 0u; i < n; ++i) {
        const Vec3d Ti = tan_at(i);
        N_cur = v3_norm(v3_sub(N_cur, v3_mul(Ti, v3_dot(N_cur, Ti))), N_cur);
        const Vec3d Bi = v3_norm(v3_cross(Ti, N_cur), {0.0, 1.0, 0.0});
        auto& f = out_frames[i];
        f.pos_world = {static_cast<float>(wpts[i][0]), static_cast<float>(wpts[i][1]), static_cast<float>(wpts[i][2])};
        f.tangent_world = {static_cast<float>(Ti[0]), static_cast<float>(Ti[1]), static_cast<float>(Ti[2])};
        f.normal_world = {static_cast<float>(N_cur[0]), static_cast<float>(N_cur[1]), static_cast<float>(N_cur[2])};
        f.binormal_world = {static_cast<float>(Bi[0]), static_cast<float>(Bi[1]), static_cast<float>(Bi[2])};
        f.radius_mm = std::max(0.05f, lrads[i] * obj_s_mean);
        f.u = static_cast<float>(cum[i] / total_len);
        f.valid = true;
    }
    if (closed && n >= 2u) {
        const Vec3d N_end_p = v3_norm(v3_sub(N_cur, v3_mul(T0, v3_dot(N_cur, T0))), N0_ref);
        const Vec3d B0_ref = v3_cross(T0, N0_ref);
        const double hol = std::atan2(v3_dot(N_end_p, B0_ref), v3_dot(N_end_p, N0_ref));
        for (size_t i = 0u; i < n; ++i) {
            const double ang = -hol * double(out_frames[i].u);
            const double c = std::cos(ang), s = std::sin(ang);
            const Vec3d Ni{out_frames[i].normal_world[0], out_frames[i].normal_world[1], out_frames[i].normal_world[2]};
            const Vec3d Bi{out_frames[i].binormal_world[0], out_frames[i].binormal_world[1], out_frames[i].binormal_world[2]};
            const Vec3d Nr = v3_add(v3_mul(Ni, c), v3_mul(Bi, s));
            const Vec3d Br = v3_sub(v3_mul(Bi, c), v3_mul(Ni, s));
            out_frames[i].normal_world = {static_cast<float>(Nr[0]), static_cast<float>(Nr[1]), static_cast<float>(Nr[2])};
            out_frames[i].binormal_world = {static_cast<float>(Br[0]), static_cast<float>(Br[1]), static_cast<float>(Br[2])};
        }
    }
    return true;
}

bool evaluate_tube_loft_station_world_frame(const SceneDocument& doc,
                                            uint32_t object_id,
                                            const CsgOpNode& op,
                                            float u,
                                            float roll_rad,
                                            EvaluatedTubeWorldFrame& out_frame) noexcept {
    std::vector<EvaluatedTubeWorldFrame> smp;
    if (!sample_tube_spine_world(doc, object_id, op, 12u, smp) || smp.size() < 2u) return false;
    const float uc = std::clamp(std::isfinite(u) ? u : 0.0f, 0.0f, 1.0f);
    size_t k = 0u;
    while (k + 1u < smp.size() && smp[k + 1u].u < uc) ++k;
    const auto& a = smp[k];
    const auto& b = smp[std::min(k + 1u, smp.size() - 1u)];
    const float du = b.u - a.u;
    const float t = (du > 1e-6f) ? std::clamp((uc - a.u) / du, 0.0f, 1.0f) : 0.0f;
    auto lerp3 = [&](const std::array<float, 3>& p0, const std::array<float, 3>& p1) -> Vec3d {
        return {
            double(p0[0]) + (double(p1[0]) - double(p0[0])) * double(t),
            double(p0[1]) + (double(p1[1]) - double(p0[1])) * double(t),
            double(p0[2]) + (double(p1[2]) - double(p0[2])) * double(t),
        };
    };
    const Vec3d pos = lerp3(a.pos_world, b.pos_world);
    const Vec3d T = v3_norm(lerp3(a.tangent_world, b.tangent_world), {0.0, 0.0, 1.0});
    Vec3d N = lerp3(a.normal_world, b.normal_world);
    N = v3_norm(v3_sub(N, v3_mul(T, v3_dot(N, T))), {1.0, 0.0, 0.0});
    Vec3d B = v3_norm(v3_cross(T, N), {0.0, 1.0, 0.0});
    if (std::abs(roll_rad) > 1e-6f) {
        const double cr = std::cos(double(roll_rad));
        const double sr = std::sin(double(roll_rad));
        const Vec3d Nr = v3_add(v3_mul(N, cr), v3_mul(B, sr));
        const Vec3d Br = v3_sub(v3_mul(B, cr), v3_mul(N, sr));
        N = v3_norm(Nr, N);
        B = v3_norm(Br, B);
    }
    out_frame.pos_world = {static_cast<float>(pos[0]), static_cast<float>(pos[1]), static_cast<float>(pos[2])};
    out_frame.tangent_world = {static_cast<float>(T[0]), static_cast<float>(T[1]), static_cast<float>(T[2])};
    out_frame.normal_world = {static_cast<float>(N[0]), static_cast<float>(N[1]), static_cast<float>(N[2])};
    out_frame.binormal_world = {static_cast<float>(B[0]), static_cast<float>(B[1]), static_cast<float>(B[2])};
    out_frame.radius_mm = a.radius_mm + (b.radius_mm - a.radius_mm) * t;
    out_frame.u = uc;
    out_frame.valid = true;
    return true;
}

std::vector<TransformTrs> generate_array_object_transforms(const SceneDocument& doc,
                                                           uint32_t object_id,
                                                           std::string* out_diag) {
    const ObjectNode* obj = find_object(doc, object_id);
    if (!obj || obj->is_folder()) return {};
    TransformTrs base = obj->transform;
    if (!obj->has_s) base.s = {1.0f, 1.0f, 1.0f};
    if (!obj->has_array) return {base};
    return generate_array_transforms_impl(doc, object_id, 0u, base, nullptr, obj->array, out_diag);
}

std::vector<TransformTrs> generate_array_op_transforms(const SceneDocument& doc,
                                                       uint32_t owner_object_id,
                                                       uint32_t owner_op_id,
                                                       const TransformTrs& base_op_tr,
                                                       const ArraySpec& spec,
                                                       std::string* out_diag) {
    const ObjectNode* obj = find_object(doc, owner_object_id);
    TransformTrs eff_obj{};
    const TransformTrs* obj_tr_ptr = nullptr;
    if (obj && !obj->is_folder()) {
        eff_obj = effective_object_world_transform(doc, owner_object_id);
        obj_tr_ptr = &eff_obj;
    }
    return generate_array_transforms_impl(doc, owner_object_id, owner_op_id, base_op_tr, obj_tr_ptr, spec, out_diag);
}

bool bake_object_array(SceneDocument& doc,
                       uint32_t object_id,
                       bool unique_groups,
                       std::vector<uint32_t>* out_new_obj_ids) {
    ObjectNode* obj = find_object(doc, object_id);
    if (!obj || obj->is_folder() || !obj->has_array || !obj->array.is_active()) return false;
    const auto xforms = generate_array_object_transforms(doc, object_id, nullptr);
    if (xforms.empty()) return false;

    const GroupDef* src_grp = find_group_by_cid(doc, obj->cid);
    if (!src_grp) return false;

    ObjectNode base_template = *obj;
    base_template.has_array = false;
    base_template.array = {};
    const std::string base_name = base_template.name.empty() ? "Object" : base_template.name;

    // Update index 0 in-place
    obj->transform = xforms[0];
    obj->has_t = obj->has_r = obj->has_s = true;
    obj->has_array = false;
    obj->array = {};
    if (out_new_obj_ids) out_new_obj_ids->push_back(obj->id);

    size_t insert_pos = 0u;
    for (size_t i = 0; i < doc.objects.size(); ++i) {
        if (doc.objects[i].id == object_id) {
            insert_pos = i + 1u;
            break;
        }
    }

    std::vector<ObjectNode> new_objs;
    new_objs.reserve(xforms.size() - 1u);
    for (size_t k = 1u; k < xforms.size(); ++k) {
        ObjectNode inst = base_template;
        inst.id = doc.allocate_id();
        inst.name = base_name + "_" + std::to_string(k);
        inst.transform = xforms[k];
        inst.has_t = inst.has_r = inst.has_s = true;
        if (unique_groups) {
            GroupDef gcopy = *src_grp;
            gcopy.id = doc.allocate_id();
            gcopy.cid = allocate_unique_cid(doc);
            if (!gcopy.name.empty()) gcopy.name += "_" + std::to_string(k);
            for (auto& op : gcopy.ops) {
                reallocate_op_ids(doc, op);
            }
            inst.cid = gcopy.cid;
            doc.groups.push_back(std::move(gcopy));
        }
        if (out_new_obj_ids) out_new_obj_ids->push_back(inst.id);
        new_objs.push_back(std::move(inst));
    }

    doc.objects.insert(doc.objects.begin() + static_cast<ptrdiff_t>(insert_pos),
                       std::make_move_iterator(new_objs.begin()),
                       std::make_move_iterator(new_objs.end()));
    return true;
}

bool bake_op_array(SceneDocument& doc,
                   GroupDef& grp,
                   uint32_t owner_object_id,
                   uint32_t op_id,
                   std::vector<uint32_t>* out_new_op_ids) {
    auto bake_in_vec = [&](const auto& self_fn, std::vector<CsgOpNode>& ops) -> bool {
        for (size_t i = 0; i < ops.size(); ++i) {
            if (ops[i].id == op_id) {
                CsgOpNode src = ops[i];
                if (!src.has_array || !src.array.is_active()) return false;
                const auto xforms = generate_array_op_transforms(doc, owner_object_id, op_id, src.transform, src.array, nullptr);
                if (xforms.empty()) return false;

                const ArraySpec spec = src.array;
                src.has_array = false;
                src.array = {};
                const std::string base_name = src.name.empty() ? src.type : src.name;
                const bool needs_group_wrap =
                    (xforms.size() > 1u) &&
                    (spec.blend_k_mm > 1e-4f || spec.blend_op != ArrayBlendOp::Union ||
                     src.mode == "sub" || src.mode == "intersect" || src.mode == "inset" ||
                     src.mode == "rep" || src.mode == "replace" || src.has_blend);

                std::vector<CsgOpNode> copies;
                copies.reserve(xforms.size());
                for (size_t k = 0; k < xforms.size(); ++k) {
                    CsgOpNode c = src;
                    if (k > 0u) {
                        reallocate_op_ids(doc, c);
                        c.name = base_name + "_" + std::to_string(k);
                    }
                    c.transform = xforms[k];
                    if (needs_group_wrap) {
                        const bool is_sub = (k > 0u) && (spec.blend_op == ArrayBlendOp::Subtract || spec.blend_op == ArrayBlendOp::SmoothSubtract);
                        c.mode = is_sub ? "sub" : "";
                        if (k > 0u && spec.blend_k_mm > 1e-4f) {
                            c.has_blend = true;
                            c.blend = spec.blend_k_mm;
                            c.blend_chamfer = (spec.blend_op == ArrayBlendOp::ChamferUnion);
                            c.blend_style = c.blend_chamfer ? 1u : 0u;
                        }
                    }
                    if (out_new_op_ids) out_new_op_ids->push_back(c.id);
                    copies.push_back(std::move(c));
                }

                if (needs_group_wrap) {
                    CsgOpNode gnode{};
                    gnode.id = doc.allocate_id();
                    gnode.type = "group";
                    gnode.name = base_name + "_array";
                    gnode.mode = src.mode;
                    gnode.has_blend = src.has_blend;
                    gnode.blend = src.blend;
                    gnode.blend_chamfer = src.blend_chamfer;
                    gnode.blend_style = src.blend_style;
                    gnode.children = std::move(copies);
                    if (out_new_op_ids) out_new_op_ids->push_back(gnode.id);
                    ops[i] = std::move(gnode);
                } else {
                    ops.erase(ops.begin() + static_cast<ptrdiff_t>(i));
                    ops.insert(ops.begin() + static_cast<ptrdiff_t>(i),
                               std::make_move_iterator(copies.begin()),
                               std::make_move_iterator(copies.end()));
                }
                return true;
            }
            if (self_fn(self_fn, ops[i].children)) return true;
        }
        return false;
    };
    return bake_in_vec(bake_in_vec, grp.ops);
}

void scale_bpoly_extra_fields(CsgOpNode& op, float sx, float sy) {
    if (!(sx > 1e-4f) || !(sy > 1e-4f)) return;
    const float mean_xy = 0.5f * (std::abs(sx) + std::abs(sy));
    enum class ScaleKind : uint8_t { PointsXYZ = 0, Radii1D = 1, HandlesXY = 2 };
    auto scale_loop_str = [&](const std::string& val, ScaleKind kind) -> std::string {
        std::string out;
        size_t pos = 0;
        while (pos <= val.size()) {
            size_t semi = val.find(';', pos);
            if (semi == std::string::npos) semi = val.size();
            const std::string sub = val.substr(pos, semi - pos);
            std::istringstream iss(sub);
            std::vector<double> nums;
            double v = 0.0;
            while (iss >> v) nums.push_back(v);
            if (pos > 0) out += "; ";
            if (kind == ScaleKind::Radii1D) {
                for (size_t i = 0; i < nums.size(); ++i) {
                    if (i > 0) out += ' ';
                    char buf[48]{};
                    std::snprintf(buf, sizeof(buf), "%.4g", nums[i] * double(mean_xy));
                    out += buf;
                }
            } else if (kind == ScaleKind::HandlesXY) {
                for (size_t i = 0; i + 1u < nums.size(); i += 2u) {
                    if (i > 0) out += ' ';
                    char buf[72]{};
                    std::snprintf(buf, sizeof(buf), "%.4g %.4g",
                                  nums[i] * double(sx), nums[i + 1] * double(sy));
                    out += buf;
                }
            } else {
                for (size_t i = 0; i + 2u < nums.size(); i += 3u) {
                    if (i > 0) out += ' ';
                    char buf[96]{};
                    std::snprintf(buf, sizeof(buf), "%.4g %.4g %.4g",
                                  nums[i] * double(sx), nums[i + 1] * double(sy), nums[i + 2]);
                    out += buf;
                }
                if (nums.size() % 3u == 2u) {
                    const size_t i = nums.size() - 2u;
                    if (i > 0) out += ' ';
                    char buf[72]{};
                    std::snprintf(buf, sizeof(buf), "%.4g %.4g",
                                  nums[i] * double(sx), nums[i + 1] * double(sy));
                    out += buf;
                }
            }
            if (semi >= val.size()) break;
            pos = semi + 1u;
        }
        return out;
    };
    for (auto& ef : op.extra_fields) {
        if (ef.key == "v" || ef.key == "v_holes") {
            ef.value = scale_loop_str(ef.value, ScaleKind::PointsXYZ);
        } else if (ef.key == "v_r") {
            ef.value = scale_loop_str(ef.value, ScaleKind::Radii1D);
        } else if (ef.key == "v_handles") {
            ef.value = scale_loop_str(ef.value, ScaleKind::HandlesXY);
        }
    }
}

void bake_scale_op_tree(CsgOpNode& op, float k) {
    if (!(k > 1e-4f)) return;
    for (int a = 0; a < 3; ++a) {
        op.transform.t[a] *= k;
        op.transform.s[a] = std::clamp(op.transform.s[a] * k, 0.05f, 4000.0f);
    }
    if (op.has_blend) op.blend *= k;
    if (op.bevel_in_mm) op.bevel *= k;
    if (op.round_in_mm) op.round_v *= k;
    if (op.hole_in_mm) op.hole_v *= k;
    if (op.cone_in_mm) op.cone_v *= k;
    if (op.shell_in_mm) op.shell_v *= k;
    if (op.edge_chamfer_in_mm) op.edge_chamfer_pct *= k;
    if (op.slice_enabled) op.slice_offset *= k;
    op.rhombus_y_mid *= k;
    for (auto& s : op.stroke_samples) {
        for (int a = 0; a < 3; ++a) s.p[a] *= k;
        s.r *= k;
    }
    if (op.has_array && op.array.is_active()) {
        for (int a = 0; a < 3; ++a) op.array.spacing_mm[a] *= k;
        op.array.radial_radius_mm *= k;
        op.array.radial_axial_step_mm *= k;
        op.array.path_spacing_mm *= k;
        op.array.blend_k_mm *= k;
    }
    if (op.type == "bpoly") {
        scale_bpoly_extra_fields(op, k, k);
    }
    if (op.type == "gear") {
        op.gear.pitch_radius_mm *= k;
        op.gear.tooth_height_mm *= k;
        op.gear.bevel_mm *= k;
        op.gear.bore_radius_mm *= k;
        op.gear.thickness_mm *= k;
        op.gear.hub_radius_mm *= k;
        op.gear.hub_thickness_mm *= k;
        op.gear.keyway_width_mm *= k;
        op.gear.keyway_depth_mm *= k;
        op.gear.web_inner_r_mm *= k;
        op.gear.web_outer_r_mm *= k;
        op.gear.web_depth_mm *= k;
        op.gear.lighten_hole_r_mm *= k;
    }
    if (is_curve_op_type(op.type) || !op.curve_points.empty()) {
        op.pipe_fillet_mm *= k;
        op.tube_section_wall_mm *= k;
        op.tube_coil_pitch_mm *= k;
        op.tube_coil_wire_r_mm *= k;
        op.tube_bundle_twist_mm *= k;
        op.tube_bundle_sub_twist_mm *= k;
        op.tube_bundle_gap_mm *= k;
        op.tube_bundle_sub_gap_mm *= k;
        op.tube_profile.bulge_amp_mm *= k;
        op.tube_corrugation.period_mm *= k;
        op.tube_corrugation.amp_mm *= k;
        for (auto& cp : op.curve_points) {
            for (int a = 0; a < 3; ++a) {
                cp.pos[a] *= k;
                cp.handle_in[a] *= k;
                cp.handle_out[a] *= k;
            }
            cp.radius_mm *= k;
        }
        for (auto& tf : op.tube_fittings) {
            tf.width_mm *= k;
            tf.radius_add_mm *= k;
            tf.chamfer_mm *= k;
        }
    }
    for (auto& ch : op.children) {
        bake_scale_op_tree(ch, k);
    }
}

TransformTrs compose_transform_trs(const TransformTrs& parent_w,
                                   const TransformTrs& child_local,
                                   bool* out_nonuniform_warning) noexcept {
    const auto R_p = mat3d_from_r(parent_w.r);
    const auto R_c = mat3d_from_r(child_local.r);
    const Vec3d S_p{
        std::abs(parent_w.s[0]) > 1e-4f ? double(parent_w.s[0]) : 1.0,
        std::abs(parent_w.s[1]) > 1e-4f ? double(parent_w.s[1]) : 1.0,
        std::abs(parent_w.s[2]) > 1e-4f ? double(parent_w.s[2]) : 1.0,
    };
    const Vec3d S_c{double(child_local.s[0]), double(child_local.s[1]), double(child_local.s[2])};

    const bool uniform_p =
        (std::abs(S_p[0] - S_p[1]) <= 1e-3 && std::abs(S_p[1] - S_p[2]) <= 1e-3);
    if (out_nonuniform_warning && !uniform_p) {
        const double off_diag_r =
            std::abs(R_c[1]) + std::abs(R_c[2]) + std::abs(R_c[3]) +
            std::abs(R_c[5]) + std::abs(R_c[6]) + std::abs(R_c[7]);
        if (off_diag_r > 1e-3) *out_nonuniform_warning = true;
    }

    const Vec3d scaled_t{S_p[0] * double(child_local.t[0]), S_p[1] * double(child_local.t[1]), S_p[2] * double(child_local.t[2])};
    const Vec3d rot_t = mat3d_mul_vec(R_p, scaled_t);
    const auto R_w = mat3d_mul(R_p, R_c);

    TransformTrs out{};
    out.t = {
        static_cast<float>(double(parent_w.t[0]) + rot_t[0]),
        static_cast<float>(double(parent_w.t[1]) + rot_t[1]),
        static_cast<float>(double(parent_w.t[2]) + rot_t[2]),
    };
    for (int i = 0; i < 9; ++i) out.r[i] = static_cast<float>(R_w[i]);

    if (uniform_p) {
        out.s = {
            std::max(1e-4f, static_cast<float>(S_p[0] * S_c[0])),
            std::max(1e-4f, static_cast<float>(S_p[0] * S_c[1])),
            std::max(1e-4f, static_cast<float>(S_p[0] * S_c[2])),
        };
    } else {
        for (int j = 0; j < 3; ++j) {
            const Vec3d col{R_c[j * 3 + 0] * S_p[0], R_c[j * 3 + 1] * S_p[1], R_c[j * 3 + 2] * S_p[2]};
            out.s[j] = std::max(1e-4f, static_cast<float>(v3_len(col) * S_c[j]));
        }
    }
    return out;
}

TransformTrs world_to_parent_local_transform(const TransformTrs& parent_w,
                                             const TransformTrs& world_trs) noexcept {
    TransformTrs out = world_trs;
    std::array<double, 9> inv_R_p{};
    if (!mat3d_inverse(mat3d_from_r(parent_w.r), inv_R_p)) {
        inv_R_p = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    }
    const Vec3d S_p{
        std::abs(parent_w.s[0]) > 1e-4f ? double(parent_w.s[0]) : 1.0,
        std::abs(parent_w.s[1]) > 1e-4f ? double(parent_w.s[1]) : 1.0,
        std::abs(parent_w.s[2]) > 1e-4f ? double(parent_w.s[2]) : 1.0,
    };
    const Vec3d delta{
        double(world_trs.t[0]) - double(parent_w.t[0]),
        double(world_trs.t[1]) - double(parent_w.t[1]),
        double(world_trs.t[2]) - double(parent_w.t[2]),
    };
    const Vec3d local_t = mat3d_mul_vec(inv_R_p, delta);
    out.t = {
        static_cast<float>(local_t[0] / S_p[0]),
        static_cast<float>(local_t[1] / S_p[1]),
        static_cast<float>(local_t[2] / S_p[2]),
    };
    const auto R_c = mat3d_mul(inv_R_p, mat3d_from_r(world_trs.r));
    for (int i = 0; i < 9; ++i) out.r[i] = static_cast<float>(R_c[i]);

    const bool uniform_p = (std::abs(S_p[0] - S_p[1]) <= 1e-3 && std::abs(S_p[1] - S_p[2]) <= 1e-3);
    if (uniform_p) {
        out.s = {
            std::max(1e-4f, static_cast<float>(double(world_trs.s[0]) / S_p[0])),
            std::max(1e-4f, static_cast<float>(double(world_trs.s[1]) / S_p[0])),
            std::max(1e-4f, static_cast<float>(double(world_trs.s[2]) / S_p[0])),
        };
    } else {
        for (int j = 0; j < 3; ++j) {
            const Vec3d col{R_c[j * 3 + 0] * S_p[0], R_c[j * 3 + 1] * S_p[1], R_c[j * 3 + 2] * S_p[2]};
            const double len = std::max(1e-4, v3_len(col));
            out.s[j] = std::max(1e-4f, static_cast<float>(double(world_trs.s[j]) / len));
        }
    }
    return out;
}

ObjectHierarchyTable resolve_object_hierarchy(const SceneDocument& doc) {
    ObjectHierarchyTable tbl;
    tbl.resize(doc.objects.size());
    std::unordered_map<uint32_t, size_t> id_to_idx;
    id_to_idx.reserve(doc.objects.size());
    for (size_t i = 0; i < doc.objects.size(); ++i) {
        id_to_idx[doc.objects[i].id] = i;
        tbl[i].id = doc.objects[i].id;
        tbl[i].parent_id = doc.objects[i].parent_id;
        tbl[i].is_folder = doc.objects[i].is_folder();
        tbl[i].eff_visible = doc.objects[i].visible;
        tbl[i].eff_locked = doc.objects[i].locked;
        tbl[i].world_trs = doc.objects[i].transform;
        if (!doc.objects[i].has_s) tbl[i].world_trs.s = {1.0f, 1.0f, 1.0f};
    }

    std::vector<uint8_t> state(doc.objects.size(), 0u); // 0=unvisited, 1=visiting, 2=done
    std::function<void(size_t)> resolve_idx = [&](size_t i) {
        if (state[i] == 2u) return;
        if (state[i] == 1u) {
            // Cycle guard: fall back cleanly to root
            tbl[i].parent_id = 0u;
            state[i] = 2u;
            return;
        }
        state[i] = 1u;
        const auto& obj = doc.objects[i];
        TransformTrs local_trs = obj.transform;
        if (!obj.has_s) local_trs.s = {1.0f, 1.0f, 1.0f};
        bool self_nu_warn = false;
        if (obj.is_folder() || obj.scale_policy == KitbashScalePolicy::UniformOnly) {
            if (std::abs(local_trs.s[0] - local_trs.s[1]) > 1e-3f ||
                std::abs(local_trs.s[1] - local_trs.s[2]) > 1e-3f ||
                std::abs(local_trs.s[0] - local_trs.s[2]) > 1e-3f) {
                const double prod =
                    std::max(1e-12, double(std::max(1e-4f, local_trs.s[0])) *
                                        double(std::max(1e-4f, local_trs.s[1])) *
                                        double(std::max(1e-4f, local_trs.s[2])));
                const float u = std::max(1e-4f, static_cast<float>(std::cbrt(prod)));
                local_trs.s = {u, u, u};
                self_nu_warn = true;
            }
        }

        const auto pit = (obj.parent_id != 0u) ? id_to_idx.find(obj.parent_id) : id_to_idx.end();
        if (pit != id_to_idx.end() && pit->second != i && state[pit->second] != 1u) {
            const size_t pi = pit->second;
            resolve_idx(pi);
            tbl[i].depth = tbl[pi].depth + 1u;
            tbl[i].eff_visible = tbl[pi].eff_visible && obj.visible;
            tbl[i].eff_locked = tbl[pi].eff_locked || obj.locked;
            tbl[i].parent_world_trs = tbl[pi].world_trs;
            bool nu_warn = self_nu_warn;
            tbl[i].world_trs = compose_transform_trs(tbl[pi].world_trs, local_trs, &nu_warn);
            tbl[i].had_nonuniform_parent_warning = nu_warn;
        } else {
            tbl[i].parent_id = 0u;
            tbl[i].depth = 0u;
            tbl[i].eff_visible = obj.visible;
            tbl[i].eff_locked = obj.locked;
            tbl[i].parent_world_trs = TransformTrs{};
            tbl[i].world_trs = local_trs;
            tbl[i].had_nonuniform_parent_warning = self_nu_warn;
        }
        state[i] = 2u;
    };

    for (size_t i = 0; i < doc.objects.size(); ++i) {
        resolve_idx(i);
    }
    return tbl;
}

const ResolvedObjectInfo* find_resolved_object(const ObjectHierarchyTable& tbl, uint32_t object_id) noexcept {
    for (const auto& info : tbl) {
        if (info.id == object_id) return &info;
    }
    return nullptr;
}

TransformTrs effective_object_world_transform(const SceneDocument& doc, uint32_t object_id) noexcept {
    const ObjectNode* obj = find_object(doc, object_id);
    if (!obj) return TransformTrs{};
    if (obj->parent_id == 0u) {
        TransformTrs tr = obj->transform;
        if (!obj->has_s) tr.s = {1.0f, 1.0f, 1.0f};
        return tr;
    }
    const auto tbl = resolve_object_hierarchy(doc);
    if (const auto* ro = find_resolved_object(tbl, object_id)) {
        return ro->world_trs;
    }
    TransformTrs tr = obj->transform;
    if (!obj->has_s) tr.s = {1.0f, 1.0f, 1.0f};
    return tr;
}

bool world_to_object_local_point(const SceneDocument& doc,
                                 uint32_t object_id,
                                 const std::array<float, 3>& world_yup,
                                 std::array<float, 3>& out_local,
                                 std::array<double, 3>* out_scale) noexcept {
    const ObjectNode* obj = find_object(doc, object_id);
    if (!obj) return false;
    const TransformTrs wtrs = effective_object_world_transform(doc, object_id);
    const double mx = double(world_yup[0]);
    const double my = doc.z_up_coords ? -double(world_yup[2]) : double(world_yup[1]);
    const double mz = doc.z_up_coords ? double(world_yup[1]) : double(world_yup[2]);

    std::array<double, 9> inv_r{};
    if (!mat3d_inverse(mat3d_from_r(wtrs.r), inv_r)) return false;

    const double sx = std::abs(wtrs.s[0]) > 1e-4f ? double(wtrs.s[0]) : 1.0;
    const double sy = std::abs(wtrs.s[1]) > 1e-4f ? double(wtrs.s[1]) : 1.0;
    const double sz = std::abs(wtrs.s[2]) > 1e-4f ? double(wtrs.s[2]) : 1.0;
    if (out_scale) *out_scale = {sx, sy, sz};

    const Vec3d d{mx - double(wtrs.t[0]), my - double(wtrs.t[1]), mz - double(wtrs.t[2])};
    const Vec3d loc = mat3d_mul_vec(inv_r, d);
    out_local = {
        static_cast<float>(loc[0] / sx),
        static_cast<float>(loc[1] / sy),
        static_cast<float>(loc[2] / sz),
    };
    return true;
}

bool object_local_to_world_point(const SceneDocument& doc,
                                 uint32_t object_id,
                                 const std::array<float, 3>& local_pos,
                                 std::array<float, 3>& out_world_yup) noexcept {
    const ObjectNode* obj = find_object(doc, object_id);
    if (!obj) return false;
    const TransformTrs wtrs = effective_object_world_transform(doc, object_id);
    const Vec3d sp{
        double(wtrs.s[0]) * double(local_pos[0]),
        double(wtrs.s[1]) * double(local_pos[1]),
        double(wtrs.s[2]) * double(local_pos[2]),
    };
    const Vec3d rot = mat3d_mul_vec(mat3d_from_r(wtrs.r), sp);
    const double dx = double(wtrs.t[0]) + rot[0];
    const double dy = double(wtrs.t[1]) + rot[1];
    const double dz = double(wtrs.t[2]) + rot[2];
    if (doc.z_up_coords) {
        out_world_yup = {static_cast<float>(dx), static_cast<float>(dz), static_cast<float>(-dy)};
    } else {
        out_world_yup = {static_cast<float>(dx), static_cast<float>(dy), static_cast<float>(dz)};
    }
    return true;
}

bool is_object_ancestor(const SceneDocument& doc, uint32_t maybe_ancestor_id, uint32_t node_id) noexcept {
    if (maybe_ancestor_id == 0u || node_id == 0u) return false;
    uint32_t cur = node_id;
    for (size_t step = 0u; step <= doc.objects.size(); ++step) {
        const ObjectNode* o = find_object(doc, cur);
        if (!o || o->parent_id == 0u) return false;
        if (o->parent_id == maybe_ancestor_id) return true;
        cur = o->parent_id;
    }
    return false;
}

std::vector<uint32_t> collect_object_subtree_ids(const SceneDocument& doc, uint32_t root_id) {
    std::vector<uint32_t> out;
    if (!find_object(doc, root_id)) return out;
    out.push_back(root_id);
    for (size_t head = 0u; head < out.size(); ++head) {
        const uint32_t pid = out[head];
        for (const auto& o : doc.objects) {
            if (o.parent_id == pid && std::find(out.begin(), out.end(), o.id) == out.end()) {
                out.push_back(o.id);
            }
        }
    }
    return out;
}

std::vector<uint32_t> filter_object_selection_roots(const SceneDocument& doc,
                                                    const std::vector<uint32_t>& selected_ids) {
    std::unordered_set<uint32_t> sel_set(selected_ids.begin(), selected_ids.end());
    std::vector<uint32_t> roots;
    roots.reserve(selected_ids.size());
    for (uint32_t id : selected_ids) {
        if (!find_object(doc, id)) continue;
        bool has_sel_anc = false;
        uint32_t cur = id;
        for (size_t step = 0u; step <= doc.objects.size(); ++step) {
            const ObjectNode* o = find_object(doc, cur);
            if (!o || o->parent_id == 0u) break;
            if (sel_set.contains(o->parent_id)) {
                has_sel_anc = true;
                break;
            }
            cur = o->parent_id;
        }
        if (!has_sel_anc && std::find(roots.begin(), roots.end(), id) == roots.end()) {
            roots.push_back(id);
        }
    }
    return roots;
}

std::vector<uint32_t> filter_op_selection_roots(const std::vector<CsgOpNode>& ops,
                                                const std::vector<uint32_t>& selected_op_ids) {
    std::unordered_set<uint32_t> sel_set(selected_op_ids.begin(), selected_op_ids.end());
    std::unordered_set<uint32_t> keep_set;
    std::function<void(const std::vector<CsgOpNode>&, bool)> walk =
        [&](const std::vector<CsgOpNode>& list, bool anc_selected) {
            for (const auto& op : list) {
                const bool here = sel_set.contains(op.id);
                if (here && !anc_selected) keep_set.insert(op.id);
                walk(op.children, anc_selected || here);
            }
        };
    walk(ops, false);
    std::vector<uint32_t> roots;
    roots.reserve(selected_op_ids.size());
    for (uint32_t id : selected_op_ids) {
        if (keep_set.contains(id) && std::find(roots.begin(), roots.end(), id) == roots.end()) {
            roots.push_back(id);
        }
    }
    return roots;
}

std::vector<uint32_t> filter_op_selection_roots(const GroupDef& grp,
                                                const std::vector<uint32_t>& selected_op_ids) {
    return filter_op_selection_roots(grp.ops, selected_op_ids);
}

void normalize_selection(const SceneDocument& doc, SelectionState& sel) {
    std::vector<uint32_t> clean_objs;
    clean_objs.reserve(sel.selected_object_ids.size() + 1u);
    for (uint32_t id : sel.selected_object_ids) {
        if (id != 0u && find_object(doc, id) &&
            std::find(clean_objs.begin(), clean_objs.end(), id) == clean_objs.end()) {
            clean_objs.push_back(id);
        }
    }
    if (sel.object_id != 0u && !find_object(doc, sel.object_id)) sel.object_id = 0u;
    if (clean_objs.empty() && sel.object_id != 0u) {
        clean_objs.push_back(sel.object_id);
    } else if (!clean_objs.empty() &&
               std::find(clean_objs.begin(), clean_objs.end(), sel.object_id) == clean_objs.end()) {
        sel.object_id = clean_objs.back();
    }
    sel.selected_object_ids = std::move(clean_objs);

    const ObjectNode* active_obj = find_object(doc, sel.object_id);
    if (!active_obj || active_obj->is_folder()) {
        sel.op_id = 0u;
        sel.selected_op_ids.clear();
        sel.shape_mode = false;
        sel.curve_point_idx = -1;
        sel.bpoly_vert_idx = -1;
        sel.tube_sub_mode = CurveEditSubMode::Whole;
        sel.loft_station_idx = -1;
        sel.loft_vert_idx = -1;
        return;
    }

    const GroupDef* grp = find_group_by_cid(doc, active_obj->cid);
    if (!grp) {
        sel.op_id = 0u;
        sel.selected_op_ids.clear();
        sel.curve_point_idx = -1;
        sel.bpoly_vert_idx = -1;
        sel.tube_sub_mode = CurveEditSubMode::Whole;
        sel.loft_station_idx = -1;
        sel.loft_vert_idx = -1;
        return;
    }

    std::vector<uint32_t> clean_ops;
    clean_ops.reserve(sel.selected_op_ids.size() + 1u);
    for (uint32_t oid : sel.selected_op_ids) {
        if (oid != 0u && find_op_recursive(grp->ops, oid) &&
            std::find(clean_ops.begin(), clean_ops.end(), oid) == clean_ops.end()) {
            clean_ops.push_back(oid);
        }
    }
    if (sel.op_id != 0u && !find_op_recursive(grp->ops, sel.op_id)) sel.op_id = 0u;
    if (clean_ops.empty() && sel.op_id != 0u) {
        clean_ops.push_back(sel.op_id);
    } else if (!clean_ops.empty() &&
               std::find(clean_ops.begin(), clean_ops.end(), sel.op_id) == clean_ops.end()) {
        sel.op_id = clean_ops.back();
    }
    sel.selected_op_ids = std::move(clean_ops);
    if (sel.selected_op_ids.size() > 1u || !sel.shape_mode) {
        sel.curve_point_idx = -1;
        sel.bpoly_vert_idx = -1;
        sel.tube_sub_mode = CurveEditSubMode::Whole;
        sel.loft_station_idx = -1;
        sel.loft_vert_idx = -1;
    } else if (sel.op_id != 0u) {
        const CsgOpNode* aop = find_op_recursive(grp->ops, sel.op_id);
        if (!aop || !is_curve_op_type(aop->type) ||
            sel.curve_point_idx < 0 || static_cast<size_t>(sel.curve_point_idx) >= aop->curve_points.size()) {
            sel.curve_point_idx = -1;
        }
        if (!aop || aop->type != "bpoly" || sel.bpoly_vert_idx < 0) {
            sel.bpoly_vert_idx = -1;
        }
        if (!aop || !is_curve_op_type(aop->type) || aop->tube_struct_mode != TubeStructMode::Loft) {
            sel.tube_sub_mode = CurveEditSubMode::Whole;
            sel.loft_station_idx = -1;
            sel.loft_vert_idx = -1;
        } else {
            if (sel.loft_station_idx < 0 || static_cast<size_t>(sel.loft_station_idx) >= aop->tube_loft_stations.size()) {
                sel.loft_station_idx = -1;
                sel.loft_vert_idx = -1;
            } else if (sel.loft_vert_idx < 0 ||
                       static_cast<size_t>(sel.loft_vert_idx) >= aop->tube_loft_stations[static_cast<size_t>(sel.loft_station_idx)].verts.size()) {
                sel.loft_vert_idx = -1;
            }
        }
    } else {
        sel.curve_point_idx = -1;
        sel.bpoly_vert_idx = -1;
        sel.tube_sub_mode = CurveEditSubMode::Whole;
        sel.loft_station_idx = -1;
        sel.loft_vert_idx = -1;
    }
}

uint32_t count_non_folder_objects(const SceneDocument& doc) noexcept {
    uint32_t count = 0u;
    for (const auto& o : doc.objects) {
        if (!o.is_folder()) ++count;
    }
    return count;
}

uint32_t count_geometry_ops_in_group(const GroupDef& grp) noexcept {
    uint32_t total = 0u;
    std::function<void(const std::vector<CsgOpNode>&)> walk = [&](const std::vector<CsgOpNode>& ops) {
        for (const auto& op : ops) {
            if (op.type == "group") walk(op.children);
            else ++total;
        }
    };
    walk(grp.ops);
    return total;
}

uint32_t add_folder_object(SceneDocument& doc, const std::string& name, uint32_t parent_id) {
    if (parent_id != 0u) {
        const ObjectNode* p = find_object(doc, parent_id);
        if (!p || !p->is_folder()) parent_id = 0u;
    }
    ObjectNode f{};
    f.id = doc.allocate_id();
    f.cid = 0u;
    f.parent_id = parent_id;
    f.type = "folder";
    f.name = name.empty() ? make_unique_numbered_object_name(doc, "Folder") : name;
    f.scale_policy = KitbashScalePolicy::UniformOnly;
    const uint32_t fid = f.id;
    doc.objects.push_back(std::move(f));
    return fid;
}

uint32_t group_objects_into_folder(SceneDocument& doc,
                                   const std::vector<uint32_t>& object_ids,
                                   const std::string& name,
                                   bool center_pivot) {
    const std::vector<uint32_t> roots = filter_object_selection_roots(doc, object_ids);
    if (roots.empty()) {
        return add_folder_object(doc, name, 0u);
    }
    uint32_t common_parent = 0u;
    if (const ObjectNode* first = find_object(doc, roots[0])) {
        common_parent = first->parent_id;
        for (size_t i = 1u; i < roots.size(); ++i) {
            const ObjectNode* o = find_object(doc, roots[i]);
            if (!o || o->parent_id != common_parent) {
                common_parent = 0u;
                break;
            }
        }
    }
    const uint32_t fid = add_folder_object(doc, name, common_parent);
    if (fid == 0u) return 0u;
    if (center_pivot) {
        std::array<double, 3> avg{0.0, 0.0, 0.0};
        size_t cnt = 0u;
        for (uint32_t rid : roots) {
            const TransformTrs wtr = effective_object_world_transform(doc, rid);
            avg[0] += wtr.t[0];
            avg[1] += wtr.t[1];
            avg[2] += wtr.t[2];
            ++cnt;
        }
        if (cnt > 0u) {
            TransformTrs pivot_w{};
            pivot_w.t = {
                static_cast<float>(avg[0] / double(cnt)),
                static_cast<float>(avg[1] / double(cnt)),
                static_cast<float>(avg[2] / double(cnt)),
            };
            const TransformTrs pw = (common_parent != 0u) ? effective_object_world_transform(doc, common_parent) : TransformTrs{};
            if (ObjectNode* fo = find_object(doc, fid)) {
                fo->transform = world_to_parent_local_transform(pw, pivot_w);
                fo->has_t = true;
            }
        }
    }
    for (uint32_t rid : roots) {
        (void)reparent_object(doc, rid, fid, true);
    }
    return fid;
}

bool reparent_object(SceneDocument& doc,
                     uint32_t object_id,
                     uint32_t new_parent_id,
                     bool preserve_world_transform) {
    ObjectNode* obj = find_object(doc, object_id);
    if (!obj || object_id == new_parent_id) return false;
    if (new_parent_id != 0u) {
        const ObjectNode* np = find_object(doc, new_parent_id);
        if (!np || !np->is_folder()) return false;
        if (is_object_ancestor(doc, object_id, new_parent_id)) return false;
    }
    if (obj->parent_id == new_parent_id) return true;

    const TransformTrs old_world = effective_object_world_transform(doc, object_id);
    obj->parent_id = new_parent_id;
    if (preserve_world_transform) {
        const TransformTrs new_parent_w = (new_parent_id != 0u)
            ? effective_object_world_transform(doc, new_parent_id)
            : TransformTrs{};
        obj->transform = world_to_parent_local_transform(new_parent_w, old_world);
        obj->has_t = true;
        obj->has_r = true;
        obj->has_s = true;
    }
    return true;
}

bool reorder_object_relative(SceneDocument& doc,
                             uint32_t drag_id,
                             uint32_t target_id,
                             int placement,
                             bool preserve_world_transform) {
    if (drag_id == 0u || target_id == 0u || drag_id == target_id) return false;
    const ObjectNode* drag = find_object(doc, drag_id);
    const ObjectNode* tgt = find_object(doc, target_id);
    if (!drag || !tgt) return false;
    if (is_object_ancestor(doc, drag_id, target_id)) return false;

    const uint32_t new_parent = (placement == 0 && tgt->is_folder()) ? tgt->id : tgt->parent_id;
    if (!reparent_object(doc, drag_id, new_parent, preserve_world_transform)) return false;
    if (placement == 0) return true;

    size_t drag_idx = doc.objects.size();
    for (size_t i = 0; i < doc.objects.size(); ++i) {
        if (doc.objects[i].id == drag_id) { drag_idx = i; break; }
    }
    if (drag_idx >= doc.objects.size()) return false;
    ObjectNode moved = std::move(doc.objects[drag_idx]);
    doc.objects.erase(doc.objects.begin() + static_cast<ptrdiff_t>(drag_idx));

    size_t tgt_idx = doc.objects.size();
    for (size_t i = 0; i < doc.objects.size(); ++i) {
        if (doc.objects[i].id == target_id) { tgt_idx = i; break; }
    }
    if (tgt_idx >= doc.objects.size()) {
        doc.objects.push_back(std::move(moved));
        return true;
    }
    const size_t ins_idx = (placement > 0) ? (tgt_idx + 1u) : tgt_idx;
    doc.objects.insert(doc.objects.begin() + static_cast<ptrdiff_t>(ins_idx), std::move(moved));
    return true;
}

bool ungroup_folder(SceneDocument& doc,
                    uint32_t folder_id,
                    std::vector<uint32_t>* out_lifted_ids) {
    const ObjectNode* folder = find_object(doc, folder_id);
    if (!folder || !folder->is_folder()) return false;
    const uint32_t outer_parent = folder->parent_id;

    std::vector<uint32_t> direct_children;
    for (const auto& o : doc.objects) {
        if (o.parent_id == folder_id) direct_children.push_back(o.id);
    }
    for (uint32_t cid_obj : direct_children) {
        reparent_object(doc, cid_obj, outer_parent, true);
        if (out_lifted_ids) out_lifted_ids->push_back(cid_obj);
    }
    doc.objects.erase(
        std::remove_if(doc.objects.begin(), doc.objects.end(),
                       [folder_id](const ObjectNode& o) { return o.id == folder_id; }),
        doc.objects.end());
    return true;
}

bool move_folder_pivot_preserving_children(SceneDocument& doc,
                                           uint32_t folder_id,
                                           const TransformTrs& new_folder_world_trs) {
    ObjectNode* folder = find_object(doc, folder_id);
    if (!folder || !folder->is_folder()) return false;

    const TransformTrs old_folder_w = effective_object_world_transform(doc, folder_id);
    const TransformTrs parent_w = (folder->parent_id != 0u)
        ? effective_object_world_transform(doc, folder->parent_id)
        : TransformTrs{};

    std::vector<std::pair<uint32_t, TransformTrs>> child_worlds;
    for (const auto& o : doc.objects) {
        if (o.parent_id == folder_id) {
            child_worlds.push_back({o.id, compose_transform_trs(old_folder_w, o.transform)});
        }
    }

    TransformTrs safe_new_w = new_folder_world_trs;
    if (folder->scale_policy == KitbashScalePolicy::UniformOnly) {
        const float u = std::max(1e-4f, (safe_new_w.s[0] + safe_new_w.s[1] + safe_new_w.s[2]) / 3.0f);
        safe_new_w.s = {u, u, u};
    }

    folder->transform = world_to_parent_local_transform(parent_w, safe_new_w);
    folder->has_t = true;
    folder->has_r = true;
    folder->has_s = true;

    const TransformTrs actual_new_w = effective_object_world_transform(doc, folder_id);
    for (const auto& [cid_obj, cw] : child_worlds) {
        if (auto* ch = find_object(doc, cid_obj)) {
            ch->transform = world_to_parent_local_transform(actual_new_w, cw);
            ch->has_t = true;
            ch->has_r = true;
            ch->has_s = true;
        }
    }
    return true;
}

bool duplicate_object_subtree(SceneDocument& doc,
                              uint32_t root_id,
                              bool unique_groups,
                              uint32_t* out_new_root_id) {
    const ObjectNode* root = find_object(doc, root_id);
    if (!root) return false;
    const std::vector<uint32_t> sub_ids = collect_object_subtree_ids(doc, root_id);
    if (sub_ids.empty()) return false;

    std::unordered_map<uint32_t, uint32_t> old_to_new_id;
    std::unordered_map<uint32_t, uint32_t> old_to_new_cid;
    std::vector<ObjectNode> clones;
    clones.reserve(sub_ids.size());

    for (size_t si = 0; si < sub_ids.size(); ++si) {
        const ObjectNode* src = find_object(doc, sub_ids[si]);
        if (!src) continue;
        ObjectNode copy = *src;
        copy.id = doc.allocate_id();
        old_to_new_id[src->id] = copy.id;

        if (si == 0u) {
            const std::string base = src->name.empty() ? (src->is_folder() ? "Folder" : "PartObj") : src->name;
            copy.name = make_unique_numbered_object_name(doc, base);
            copy.transform.t[0] += 12.0f;
            copy.has_t = true;
        } else {
            const auto pit = old_to_new_id.find(src->parent_id);
            if (pit != old_to_new_id.end()) copy.parent_id = pit->second;
        }

        if (!copy.is_folder() && unique_groups) {
            const auto cit = old_to_new_cid.find(src->cid);
            if (cit != old_to_new_cid.end()) {
                copy.cid = cit->second;
            } else if (const GroupDef* sg = find_group_by_cid(doc, src->cid)) {
                GroupDef ng = *sg;
                ng.id = doc.allocate_id();
                ng.cid = allocate_unique_cid(doc);
                if (!ng.name.empty()) ng.name += "_copy";
                for (auto& op : ng.ops) reallocate_op_ids(doc, op);
                copy.cid = ng.cid;
                old_to_new_cid[src->cid] = ng.cid;
                doc.groups.push_back(std::move(ng));
            }
        }
        clones.push_back(std::move(copy));
    }

    if (clones.empty()) return false;
    const uint32_t new_root_id = clones.front().id;
    for (auto& c : clones) doc.objects.push_back(std::move(c));
    if (out_new_root_id) *out_new_root_id = new_root_id;
    return true;
}

bool is_csg_scope_group(const CsgOpNode& op) noexcept {
    if (op.type != "group") return false;
    return op.mode == "sub" || op.mode == "intersect" || op.mode == "inset" ||
           op.mode == "rep" || op.mode == "replace" ||
           (op.has_blend && op.blend > 1e-4f);
}

bool is_op_ancestor_in_tree(const std::vector<CsgOpNode>& ops,
                            uint32_t maybe_ancestor_id,
                            uint32_t target_id) noexcept {
    if (maybe_ancestor_id == 0u || target_id == 0u) return false;
    auto has_target = [&](const auto& self_fn, const CsgOpNode& node) -> bool {
        if (node.id == target_id) return true;
        for (const auto& ch : node.children) {
            if (self_fn(self_fn, ch)) return true;
        }
        return false;
    };
    const CsgOpNode* anc = find_op_recursive(ops, maybe_ancestor_id);
    if (!anc) return false;
    for (const auto& ch : anc->children) {
        if (has_target(has_target, ch)) return true;
    }
    return false;
}

uint32_t count_enclosing_csg_scope_depth(const GroupDef& grp, uint32_t target_op_id) noexcept {
    uint32_t depth = (count_geometry_ops_in_group(grp) > 1u) ? 1u : 0u;
    if (target_op_id == 0u) return depth;
    auto walk = [&](const auto& self_fn, const std::vector<CsgOpNode>& list, uint32_t acc) -> bool {
        for (const auto& op : list) {
            if (op.id == target_op_id) {
                depth += acc;
                return true;
            }
            if (!op.children.empty()) {
                const uint32_t next_acc = acc + (is_csg_scope_group(op) ? 1u : 0u);
                if (self_fn(self_fn, op.children, next_acc)) return true;
            }
        }
        return false;
    };
    (void)walk(walk, grp.ops, 0u);
    return depth;
}

uint32_t max_subtree_csg_scope_depth(const CsgOpNode& op) noexcept {
    uint32_t child_max = 0u;
    for (const auto& ch : op.children) {
        child_max = std::max(child_max, max_subtree_csg_scope_depth(ch));
    }
    return child_max + (is_csg_scope_group(op) ? 1u : 0u);
}

namespace {
std::vector<CsgOpNode>* find_op_parent_vector(std::vector<CsgOpNode>& ops, uint32_t target_id) noexcept {
    for (auto& op : ops) {
        if (op.id == target_id) return &ops;
        if (!op.children.empty()) {
            if (auto* pv = find_op_parent_vector(op.children, target_id)) return pv;
        }
    }
    return nullptr;
}
} // namespace

uint32_t add_csg_folder_to_group(SceneDocument& doc,
                                 GroupDef& grp,
                                 uint32_t after_or_parent_id,
                                 const std::string& name,
                                 const std::string& mode,
                                 float blend_mm) {
    CsgOpNode folder = make_basic_op(doc, "group", mode);
    folder.name = name.empty() ? "Folder" : name;
    if (blend_mm > 1e-4f) {
        folder.has_blend = true;
        folder.blend = std::clamp(blend_mm, 0.0f, 64.0f);
    }
    if (is_csg_scope_group(folder) && count_enclosing_csg_scope_depth(grp, after_or_parent_id) >= 7u) {
        folder.mode.clear();
        folder.has_blend = false;
        folder.blend = 0.0f;
    }
    const uint32_t fid = folder.id;
    if (after_or_parent_id != 0u) {
        if (auto* tgt = find_op_recursive(grp.ops, after_or_parent_id); tgt && tgt->type == "group") {
            tgt->children.push_back(std::move(folder));
            return fid;
        }
        if (insert_op_after_in_group(grp, after_or_parent_id, std::move(folder))) {
            return fid;
        }
    }
    grp.ops.push_back(std::move(folder));
    return fid;
}

bool wrap_ops_in_csg_group(SceneDocument& doc,
                           GroupDef& grp,
                           const std::vector<uint32_t>& op_ids,
                           const std::string& name,
                           const std::string& mode,
                           float blend_mm,
                           uint32_t* out_grp_id) {
    const std::vector<uint32_t> roots = filter_op_selection_roots(grp, op_ids);
    if (roots.empty()) return false;

    std::vector<CsgOpNode>* parent_vec = find_op_parent_vector(grp.ops, roots[0]);
    if (!parent_vec) return false;

    std::unordered_set<uint32_t> sel_in_vec;
    for (uint32_t rid : roots) {
        for (const auto& item : *parent_vec) {
            if (item.id == rid) {
                sel_in_vec.insert(rid);
                break;
            }
        }
    }
    if (sel_in_vec.empty()) return false;

    if (sel_in_vec.size() == 1u) {
        const uint32_t only_id = *sel_in_vec.begin();
        for (const auto& item : *parent_vec) {
            if (item.id == only_id && item.type == "group" && mode.empty() && blend_mm <= 1e-4f) {
                if (out_grp_id) *out_grp_id = item.id;
                return true;
            }
        }
    }

    CsgOpNode gnode = make_basic_op(doc, "group", mode);
    if (blend_mm > 1e-4f) {
        gnode.has_blend = true;
        gnode.blend = std::clamp(blend_mm, 0.0f, 64.0f);
    }
    const bool scope = is_csg_scope_group(gnode);
    if (scope) {
        uint32_t max_ch_depth = 0u;
        for (const auto& item : *parent_vec) {
            if (sel_in_vec.contains(item.id)) {
                max_ch_depth = std::max(max_ch_depth, max_subtree_csg_scope_depth(item));
            }
        }
        const uint32_t enc = count_enclosing_csg_scope_depth(grp, roots[0]);
        if (enc + 1u + max_ch_depth > 7u) {
            return false;
        }
    }
    if (!name.empty()) {
        gnode.name = name;
    } else if (sel_in_vec.size() == 1u) {
        const auto* first = find_op_recursive(*parent_vec, *sel_in_vec.begin());
        const std::string base = (first && !first->name.empty()) ? first->name : (first ? first->type : "Grp");
        gnode.name = base + (scope ? "_Grp" : "_Folder");
    } else {
        gnode.name = scope ? "CSG_Scope" : "Stack_Folder";
    }

    size_t insert_at = parent_vec->size();
    std::vector<CsgOpNode> remaining;
    remaining.reserve(parent_vec->size());
    for (size_t i = 0; i < parent_vec->size(); ++i) {
        auto& cand = (*parent_vec)[i];
        if (sel_in_vec.contains(cand.id)) {
            insert_at = std::min(insert_at, remaining.size());
            gnode.children.push_back(std::move(cand));
        } else {
            remaining.push_back(std::move(cand));
        }
    }
    if (gnode.children.empty()) return false;

    if (scope && gnode.children[0].type != "group") {
        // Inside a CSG Scope sub-buffer, first solid should establish base union shape rather than empty sub
        if (gnode.children[0].mode == "sub") {
            gnode.children[0].mode.clear();
        }
        gnode.children[0].has_blend = false;
        gnode.children[0].blend = 0.0f;
    }

    const uint32_t gid = gnode.id;
    remaining.insert(remaining.begin() + static_cast<ptrdiff_t>(std::min(insert_at, remaining.size())), std::move(gnode));
    *parent_vec = std::move(remaining);
    if (out_grp_id) *out_grp_id = gid;
    return true;
}

bool ungroup_csg_group(GroupDef& grp,
                       uint32_t group_op_id,
                       std::vector<uint32_t>* out_lifted_ids) {
    if (out_lifted_ids) out_lifted_ids->clear();
    std::vector<CsgOpNode>* parent_vec = find_op_parent_vector(grp.ops, group_op_id);
    if (!parent_vec) return false;
    for (size_t i = 0; i < parent_vec->size(); ++i) {
        if ((*parent_vec)[i].id != group_op_id) continue;
        if ((*parent_vec)[i].type != "group") return false;
        std::vector<CsgOpNode> children = std::move((*parent_vec)[i].children);
        if (out_lifted_ids) {
            for (const auto& ch : children) out_lifted_ids->push_back(ch.id);
        }
        parent_vec->erase(parent_vec->begin() + static_cast<ptrdiff_t>(i));
        parent_vec->insert(parent_vec->begin() + static_cast<ptrdiff_t>(i),
                           std::make_move_iterator(children.begin()),
                           std::make_move_iterator(children.end()));
        return true;
    }
    return false;
}

bool move_op_relative_tree(GroupDef& grp,
                           uint32_t drag_id,
                           uint32_t target_id,
                           int placement) {
    if (drag_id == 0u || target_id == 0u || drag_id == target_id) return false;
    if (is_op_ancestor_in_tree(grp.ops, drag_id, target_id)) return false;
    const CsgOpNode* drag_ptr = find_op_recursive(grp.ops, drag_id);
    const CsgOpNode* tgt_ptr = find_op_recursive(grp.ops, target_id);
    if (!drag_ptr || !tgt_ptr) return false;
    if (placement == 0 && tgt_ptr->type != "group") placement = 1;

    const uint32_t drag_scope_depth = max_subtree_csg_scope_depth(*drag_ptr);
    if (drag_scope_depth > 0u) {
        uint32_t dst_enc = count_enclosing_csg_scope_depth(grp, target_id);
        if (placement == 0 && is_csg_scope_group(*tgt_ptr)) {
            ++dst_enc;
        }
        if (dst_enc + drag_scope_depth > 7u) return false;
    }

    CsgOpNode extracted{};
    bool got = false;
    std::vector<CsgOpNode>* src_vec = find_op_parent_vector(grp.ops, drag_id);
    if (!src_vec) return false;
    for (size_t i = 0; i < src_vec->size(); ++i) {
        if ((*src_vec)[i].id == drag_id) {
            extracted = std::move((*src_vec)[i]);
            src_vec->erase(src_vec->begin() + static_cast<ptrdiff_t>(i));
            got = true;
            break;
        }
    }
    if (!got) return false;

    if (placement == 0) {
        if (auto* dst_grp = find_op_recursive(grp.ops, target_id); dst_grp && dst_grp->type == "group") {
            dst_grp->children.push_back(std::move(extracted));
            return true;
        }
    }
    std::vector<CsgOpNode>* dst_vec = find_op_parent_vector(grp.ops, target_id);
    if (!dst_vec) return false;
    for (size_t i = 0; i < dst_vec->size(); ++i) {
        if ((*dst_vec)[i].id == target_id) {
            const size_t pos = (placement < 0) ? i : (i + 1u);
            dst_vec->insert(dst_vec->begin() + static_cast<ptrdiff_t>(pos), std::move(extracted));
            return true;
        }
    }
    return false;
}

} // namespace sdf_studio::doc
