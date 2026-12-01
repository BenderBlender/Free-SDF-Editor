#include "agent_session.h"
#include "agent_coords.h"
#include "qa_inspector.h"

#include "../doc/contour_builder.h"
#include "../doc/mcsg_codec.h"
#include "../rig/creature_rig.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>

namespace sdf_studio::agent {
namespace {

JsonValue make_error(std::string msg, std::string code = "error") {
    JsonValue j = JsonValue::object();
    j.set("ok", JsonValue::boolean(false));
    j.set("code", JsonValue::string(std::move(code)));
    j.set("error", JsonValue::string(std::move(msg)));
    return j;
}

std::string lower_ascii(std::string s) {
    for (char& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}

void set_or_replace_ef(std::vector<doc::ExtraField>& efs, const std::string& key, const std::string& val, bool is_complex = false) {
    for (auto& ef : efs) {
        if (ef.key == key) {
            ef.value = val;
            ef.is_array_or_object = is_complex;
            return;
        }
    }
    efs.push_back({key, val, is_complex});
}

void remove_ef(std::vector<doc::ExtraField>& efs, const std::string& key) {
    efs.erase(std::remove_if(efs.begin(), efs.end(), [&](const doc::ExtraField& ef) { return ef.key == key; }), efs.end());
}

std::string fmt_f(double v) {
    char b[48];
    std::snprintf(b, sizeof(b), "%.6g", v);
    return std::string(b);
}

doc::CsgOpNode* find_parent_group_for_op(std::vector<doc::CsgOpNode>& list, uint32_t op_id, std::vector<doc::CsgOpNode>*& out_vec) {
    for (auto& op : list) {
        if (op.id == op_id) {
            out_vec = &list;
            return nullptr;
        }
        if (!op.children.empty()) {
            std::vector<doc::CsgOpNode>* inner = nullptr;
            doc::CsgOpNode* nested = find_parent_group_for_op(op.children, op_id, inner);
            if (inner) {
                out_vec = inner;
                return nested ? nested : &op;
            }
        }
    }
    out_vec = nullptr;
    return nullptr;
}

bool world_yup_point_to_op_local(const doc::SceneDocument& doc,
                                 const doc::ObjectNode& obj,
                                 const doc::GroupDef& grp,
                                 uint32_t target_op_id,
                                 const std::array<float, 3>& p_yup,
                                 std::array<float, 3>& out_local) {
    std::vector<const doc::CsgOpNode*> chain;
    auto find_chain = [&](const auto& self_fn, const std::vector<doc::CsgOpNode>& list) -> bool {
        for (const auto& op : list) {
            if (op.id == target_op_id) {
                chain.push_back(&op);
                return true;
            }
            if (!op.children.empty() && self_fn(self_fn, op.children)) {
                chain.push_back(&op);
                return true;
            }
        }
        return false;
    };
    if (!find_chain(find_chain, grp.ops) || chain.empty()) return false;
    std::reverse(chain.begin(), chain.end()); // root ancestor .. target_op

    std::array<float, 3> p = yup_to_doc_pos(p_yup, doc.z_up_coords);
    // Invert effective world ObjectNode TRS (honoring folder ancestors)
    const doc::TransformTrs obj_w = doc::effective_object_world_transform(doc, obj.id);
    for (int a = 0; a < 3; ++a) p[a] -= obj_w.t[a];
    p = mat3_mul_vec(mat3_transpose(obj_w.r), p);
    for (int a = 0; a < 3; ++a) {
        const float s = (std::abs(obj_w.s[a]) < 1e-4f) ? (obj_w.s[a] < 0.0f ? -1e-4f : 1e-4f) : obj_w.s[a];
        p[a] /= s;
    }
    // Invert group ancestors then target op (for target op tube points, DocumentCompiler scales by ObjectNode::s only, NOT op.s!)
    for (size_t i = 0; i < chain.size(); ++i) {
        const auto* g = chain[i];
        for (int a = 0; a < 3; ++a) p[a] -= g->transform.t[a];
        p = mat3_mul_vec(mat3_transpose(g->transform.r), p);
        if (i + 1u < chain.size()) {
            for (int a = 0; a < 3; ++a) {
                const float s = (std::abs(g->transform.s[a]) < 1e-4f) ? (g->transform.s[a] < 0.0f ? -1e-4f : 1e-4f) : g->transform.s[a];
                p[a] /= s;
            }
        }
    }
    out_local = p;
    return true;
}

void build_parent_frame(const doc::SceneDocument& doc,
                        const doc::ObjectNode& obj,
                        const doc::GroupDef& grp,
                        uint32_t parent_group_op_id,
                        uint32_t target_op_id,
                        std::array<float, 3>& out_t,
                        std::array<float, 9>& out_r,
                        std::array<float, 3>& out_s) {
    const doc::TransformTrs obj_w = doc::effective_object_world_transform(doc, obj.id);
    out_t = obj_w.t;
    out_r = obj_w.r;
    out_s = obj_w.s;
    std::vector<const doc::CsgOpNode*> anc;
    auto find_anc = [&](const auto& self_fn, const std::vector<doc::CsgOpNode>& list, uint32_t goal, bool include_goal) -> bool {
        for (const auto& op : list) {
            if (op.id == goal) {
                if (include_goal) anc.push_back(&op);
                return true;
            }
            if (!op.children.empty() && self_fn(self_fn, op.children, goal, include_goal)) {
                anc.push_back(&op);
                return true;
            }
        }
        return false;
    };
    if (target_op_id != 0u) (void)find_anc(find_anc, grp.ops, target_op_id, false);
    else if (parent_group_op_id != 0u) (void)find_anc(find_anc, grp.ops, parent_group_op_id, true);
    std::reverse(anc.begin(), anc.end());
    for (const auto* g : anc) {
        std::array<float, 3> st{out_s[0] * g->transform.t[0], out_s[1] * g->transform.t[1], out_s[2] * g->transform.t[2]};
        std::array<float, 3> rt = mat3_mul_vec(out_r, st);
        out_t[0] += rt[0]; out_t[1] += rt[1]; out_t[2] += rt[2];
        out_r = mat3_mul(out_r, g->transform.r);
        out_s[0] *= g->transform.s[0]; out_s[1] *= g->transform.s[1]; out_s[2] *= g->transform.s[2];
    }
}

bool apply_object_transform_fields(const JsonValue& j,
                                   doc::TransformTrs& tr,
                                   bool doc_z_up,
                                   bool* mark_t,
                                   bool* mark_r,
                                   bool* mark_s,
                                   std::string& err) {
    const std::string space = lower_ascii(j.str("coord_space", "world_yup"));
    const bool use_yup = (space == "world_yup");
    if (!use_yup && space != "doc_zup" && space != "local_yup" && space != "object_local" && space != "op_local") {
        err = "Unknown coord_space: " + space;
        return false;
    }
    std::array<float, 3> v{};
    if (const auto* tv = j.get("pos_yup"); tv && tv->read_vec3(v)) {
        tr.t = yup_to_doc_pos(v, doc_z_up);
        if (mark_t) *mark_t = true;
    } else if (const auto* t2 = j.get("pos"); t2 && t2->read_vec3(v)) {
        tr.t = (space == "doc_zup") ? v : yup_to_doc_pos(v, doc_z_up);
        if (mark_t) *mark_t = true;
    }
    if (const auto* delta = j.get("delta_pos_yup"); delta && delta->read_vec3(v)) {
        const auto ddoc = yup_to_doc_pos(v, doc_z_up);
        tr.t[0] += ddoc[0];
        tr.t[1] += ddoc[1];
        tr.t[2] += ddoc[2];
        if (mark_t) *mark_t = true;
    }

    std::array<float, 9> rmat{};
    if (const auto* rv = j.get("rot_mat3_yup"); rv && rv->read_mat3(rmat)) {
        tr.r = yup_rot_to_doc(rmat, doc_z_up);
        if (mark_r) *mark_r = true;
    } else if (const auto* ev = j.get("euler_deg_yup"); ev && ev->read_vec3(v)) {
        tr.r = yup_rot_to_doc(euler_deg_to_basis(v), doc_z_up);
        if (mark_r) *mark_r = true;
    } else if (const auto* ed = j.get("euler_deg"); ed && ed->read_vec3(v)) {
        const auto b = euler_deg_to_basis(v);
        tr.r = (space == "doc_zup") ? b : yup_rot_to_doc(b, doc_z_up);
        if (mark_r) *mark_r = true;
    }

    if (const auto* sc = j.get("obj_scale") ? j.get("obj_scale") : j.get("scale"); sc && sc->read_vec3(v)) {
        tr.s = (space == "doc_zup") ? v : yup_to_doc_extents(v, doc_z_up);
        if (mark_s) *mark_s = true;
    }
    return true;
}

bool apply_object_node_transform_fields(const doc::SceneDocument& doc,
                                        doc::ObjectNode& obj,
                                        const JsonValue& j,
                                        std::string& err) {
    const std::string space = lower_ascii(j.str("coord_space", "world_yup"));
    const bool use_world = (obj.parent_id != 0u) && (space == "world_yup" || space == "doc_zup");
    if (use_world) {
        const doc::TransformTrs parent_w = doc::effective_object_world_transform(doc, obj.parent_id);
        doc::TransformTrs world_tr = doc::compose_transform_trs(parent_w, obj.transform);
        if (!apply_object_transform_fields(j, world_tr, doc.z_up_coords, &obj.has_t, &obj.has_r, &obj.has_s, err)) {
            return false;
        }
        obj.transform = doc::world_to_parent_local_transform(parent_w, world_tr);
    } else {
        if (!apply_object_transform_fields(j, obj.transform, doc.z_up_coords, &obj.has_t, &obj.has_r, &obj.has_s, err)) {
            return false;
        }
    }
    if (obj.is_folder()) {
        obj.scale_policy = doc::KitbashScalePolicy::UniformOnly;
        const float u = std::max(0.05f, std::cbrt(
            std::max(1e-4f, obj.transform.s[0]) *
            std::max(1e-4f, obj.transform.s[1]) *
            std::max(1e-4f, obj.transform.s[2])));
        obj.transform.s = {u, u, u};
    }
    return true;
}

bool apply_op_transform_fields(const doc::SceneDocument& doc,
                               const doc::ObjectNode& obj,
                               const doc::GroupDef& grp,
                               uint32_t parent_group_op_id,
                               uint32_t target_op_id,
                               doc::TransformTrs& tr,
                               const JsonValue& j,
                               std::string& err) {
    const std::string space = lower_ascii(j.str("coord_space", "world_yup"));
    const bool is_world_yup = (space == "world_yup");
    if (!is_world_yup && space != "local_yup" && space != "object_local" && space != "op_local" && space != "doc_zup") {
        err = "Unknown coord_space: " + space;
        return false;
    }

    std::array<float, 3> p_t{0, 0, 0};
    std::array<float, 9> p_r{1,0,0, 0,1,0, 0,0,1};
    std::array<float, 3> p_s{1, 1, 1};
    if (is_world_yup) {
        build_parent_frame(doc, obj, grp, parent_group_op_id, target_op_id, p_t, p_r, p_s);
    }
    const auto safe_s = [](float s) noexcept { return (std::abs(s) < 1e-4f) ? (s < 0.0f ? -1e-4f : 1e-4f) : s; };

    std::array<float, 3> v{};
    if (const auto* tv = j.get("pos_yup"); tv && tv->read_vec3(v)) {
        std::array<float, 3> d = yup_to_doc_pos(v, doc.z_up_coords);
        if (is_world_yup) {
            for (int a = 0; a < 3; ++a) d[a] -= p_t[a];
            d = mat3_mul_vec(mat3_transpose(p_r), d);
            for (int a = 0; a < 3; ++a) d[a] /= safe_s(p_s[a]);
        }
        tr.t = d;
    } else if (const auto* t2 = j.get("pos"); t2 && t2->read_vec3(v)) {
        std::array<float, 3> d = (space == "doc_zup" || space == "op_local") ? v : yup_to_doc_pos(v, doc.z_up_coords);
        if (is_world_yup) {
            for (int a = 0; a < 3; ++a) d[a] -= p_t[a];
            d = mat3_mul_vec(mat3_transpose(p_r), d);
            for (int a = 0; a < 3; ++a) d[a] /= safe_s(p_s[a]);
        }
        tr.t = d;
    }
    if (const auto* delta = j.get("delta_pos_yup"); delta && delta->read_vec3(v)) {
        std::array<float, 3> dd = yup_to_doc_pos(v, doc.z_up_coords);
        if (is_world_yup) {
            dd = mat3_mul_vec(mat3_transpose(p_r), dd);
            for (int a = 0; a < 3; ++a) dd[a] /= safe_s(p_s[a]);
        }
        tr.t[0] += dd[0]; tr.t[1] += dd[1]; tr.t[2] += dd[2];
    }

    auto set_rot = [&](const std::array<float, 9>& r_doc_space) {
        tr.r = is_world_yup ? mat3_mul(mat3_transpose(p_r), r_doc_space) : r_doc_space;
    };
    std::array<float, 9> rmat{};
    if (const auto* rv = j.get("rot_mat3_yup"); rv && rv->read_mat3(rmat)) {
        set_rot(yup_rot_to_doc(rmat, doc.z_up_coords));
    } else if (const auto* ev = j.get("euler_deg_yup"); ev && ev->read_vec3(v)) {
        set_rot(yup_rot_to_doc(euler_deg_to_basis(v), doc.z_up_coords));
    } else if (const auto* ed = j.get("euler_deg"); ed && ed->read_vec3(v)) {
        const auto b = euler_deg_to_basis(v);
        set_rot((space == "doc_zup" || space == "op_local") ? b : yup_rot_to_doc(b, doc.z_up_coords));
    }

    auto apply_doc_half = [&](const std::array<float, 3>& h_doc) {
        for (int a = 0; a < 3; ++a) {
            tr.s[a] = std::max(0.05f, is_world_yup ? (h_doc[a] / std::abs(safe_s(p_s[a]))) : h_doc[a]);
        }
    };
    if (const auto* sv = j.get("size_mm"); sv && sv->read_vec3(v)) {
        const std::array<float, 3> half{std::max(0.05f, 0.5f * v[0]), std::max(0.05f, 0.5f * v[1]), std::max(0.05f, 0.5f * v[2])};
        apply_doc_half((space == "doc_zup" || space == "op_local") ? half : yup_to_doc_extents(half, doc.z_up_coords));
    } else if (const auto* hv = j.get("half_size_mm"); hv && hv->read_vec3(v)) {
        const std::array<float, 3> half{std::max(0.05f, v[0]), std::max(0.05f, v[1]), std::max(0.05f, v[2])};
        apply_doc_half((space == "doc_zup" || space == "op_local") ? half : yup_to_doc_extents(half, doc.z_up_coords));
    } else if (const auto* rmm = j.get("radius_mm"); rmm && rmm->is_number()) {
        const float rf = std::max(0.05f, rmm->as_float());
        const float hf = j.contains("height_mm") ? std::max(0.05f, 0.5f * j.flt("height_mm", rf * 2.0f))
                       : (j.contains("half_height_mm") ? std::max(0.05f, j.flt("half_height_mm", rf)) : rf);
        apply_doc_half((space == "doc_zup" || space == "op_local") ? std::array<float, 3>{rf, rf, hf} : yup_to_doc_extents({rf, hf, rf}, doc.z_up_coords));
    } else if (const auto* sc = j.get("scale"); sc && sc->read_vec3(v)) {
        apply_doc_half((space == "doc_zup" || space == "op_local") ? v : yup_to_doc_extents(v, doc.z_up_coords));
    }
    return true;
}

bool apply_modifiers_to_op(doc::CsgOpNode& op, const JsonValue& args, bool doc_z_up, std::string& err) {
    if (args.contains("name")) op.name = args.str("name");
    if (args.contains("mode")) {
        std::string m = lower_ascii(args.str("mode"));
        if (m == "union") m.clear();
        else if (m == "subtract" || m == "diff" || m == "difference") m = "sub";
        else if (m == "replace") m = "rep";
        if (m != "" && m != "sub" && m != "intersect" && m != "inset" && m != "rep" && m != "paint") {
            err = "Invalid CSG mode: " + m;
            return false;
        }
        op.mode = m;
    }
    if (args.contains("blend_mm")) {
        op.blend = std::clamp(args.flt("blend_mm", 0.0f), 0.0f, 64.0f);
        op.has_blend = (op.blend > 1e-4f);
    }
    if (args.contains("blend_style")) {
        const std::string bs = lower_ascii(args.str("blend_style"));
        if (bs == "chamfer") { op.blend_style = 1u; op.blend_chamfer = true; }
        else if (bs == "inverted" || bs == "inverted_round") { op.blend_style = 2u; op.blend_chamfer = false; }
        else if (bs == "hard" || bs == "none") { op.has_blend = false; op.blend = 0.0f; op.blend_style = 0u; op.blend_chamfer = false; }
        else { op.blend_style = 0u; op.blend_chamfer = false; }
    }
    if (args.contains("bevel_mm")) { op.bevel = args.flt("bevel_mm"); op.has_bevel = op.bevel > 1e-4f; op.bevel_in_mm = true; }
    if (args.contains("bevel_pct")) { op.bevel_pct = args.flt("bevel_pct"); op.has_bevel_pct = op.bevel_pct > 1e-4f; op.bevel_in_mm = false; }
    if (args.contains("round_mm")) { op.round_v = args.flt("round_mm"); op.has_round_v = op.round_v > 1e-4f; op.round_in_mm = true; }
    if (args.contains("round_pct")) { op.round_pct = args.flt("round_pct"); op.has_round_pct = op.round_pct > 1e-4f; op.round_in_mm = false; }
    if (args.contains("hole_mm")) { op.hole_v = args.flt("hole_mm"); op.has_hole_v = op.hole_v > 1e-4f; op.hole_in_mm = true; }
    if (args.contains("hole_pct")) { op.hole_pct = args.flt("hole_pct"); op.has_hole_pct = op.hole_pct > 1e-4f; op.hole_in_mm = false; }
    if (args.contains("cone_mm")) { op.cone_v = args.flt("cone_mm"); op.has_cone_v = op.cone_v > 1e-4f; op.cone_in_mm = true; }
    if (args.contains("cone_pct")) { op.cone_pct = args.flt("cone_pct"); op.has_cone_pct = op.cone_pct > 1e-4f; op.cone_in_mm = false; }
    if (args.contains("cone_iso")) { op.cone_iso = args.flag("cone_iso"); }
    if (args.contains("shell_mm")) { op.shell_v = args.flt("shell_mm"); op.has_shell_v = op.shell_v > 1e-4f; op.shell_in_mm = true; }
    if (args.contains("shell_pct")) { op.shell_pct = args.flt("shell_pct"); op.has_shell_pct = op.shell_pct > 1e-4f; op.shell_in_mm = false; }
    if (args.contains("star_pct")) { op.star_pct = args.flt("star_pct"); op.has_star_pct = true; }
    if (args.contains("edge_chamfer_mm")) { op.edge_chamfer_pct = args.flt("edge_chamfer_mm"); op.has_edge_chamfer = op.edge_chamfer_pct > 1e-4f; op.edge_chamfer_in_mm = true; }
    if (args.contains("edge_chamfer_pct")) { op.edge_chamfer_pct = args.flt("edge_chamfer_pct"); op.has_edge_chamfer = op.edge_chamfer_pct > 1e-4f; op.edge_chamfer_in_mm = false; }
    if (args.contains("top_w_pct")) { op.top_w_pct = args.flt("top_w_pct"); op.has_top_w = true; }
    if (args.contains("top_v_pct")) { op.top_v_pct = args.flt("top_v_pct"); op.has_top_v = true; }
    if (args.contains("jt_curved")) { op.jt_curved = args.flag("jt_curved"); op.has_curved = true; }
    if (args.contains("rhombus_y_mid")) { op.rhombus_y_mid = args.flt("rhombus_y_mid"); }
    if (args.contains("power")) { op.power = args.flt("power"); op.has_power = true; }
    if (args.contains("n_sides")) { op.n_sides = std::clamp(args.int_val("n_sides"), 3, 24); op.has_n_sides = true; }
    if (args.contains("half_mask")) { op.half_mask = args.u32("half_mask") & 7u; op.has_half = (op.half_mask != 0u); }
    if (args.contains("m_flag")) { op.m_flag = static_cast<int32_t>(args.i64("m_flag") & 7); op.has_m_flag = (op.m_flag != 0); }
    if (args.contains("lm_mask")) { op.lm_mask = args.u32("lm_mask") & 7u; op.has_lm = (op.lm_mask != 0u); }
    if (args.contains("k_count")) { op.k_count = std::clamp(args.u32("k_count", 1u), 1u, 16u); }
    if (args.contains("k_axis")) { op.k_axis = std::min(args.u32("k_axis", 2u), 2u); }
    if (args.contains("k_dihedral")) { op.k_dihedral = args.flag("k_dihedral"); }
    if (const auto* sl = args.get("slice"); sl && sl->is_object()) {
        op.slice_enabled = sl->flag("enabled", true);
        std::array<float, 3> n_yup{0, 1, 0};
        if (const auto* nv = sl->get("normal_yup"); nv && nv->read_vec3(n_yup)) {
            op.slice_normal = yup_to_doc_pos(n_yup, doc_z_up);
        }
        if (sl->contains("offset_mm")) op.slice_offset = sl->flt("offset_mm");
        if (sl->contains("flip")) op.slice_flip = sl->flag("flip");
    }
    if (args.contains("paint_cut")) { op.paint_cut = args.flag("paint_cut"); op.has_paint_cut = true; }
    if (const auto* c = args.get("rgb"); c && c->read_u8_rgb(op.rgb)) { op.has_rgb = true; }
    if (args.contains("mtl_slot")) {
        const int slot = args.int_val("mtl_slot", -1);
        if (slot < 0) remove_ef(op.extra_fields, "mtl");
        else set_or_replace_ef(op.extra_fields, "mtl", std::to_string(slot), false);
    }
    if (args.contains("op_sweep")) {
        op.op = lower_ascii(args.str("op_sweep"));
    }
    return true;
}

bool apply_array_spec(const JsonValue& j, doc::ArraySpec& arr, bool doc_z_up) {
    if (j.contains("enabled")) {
        const bool en = j.flag("enabled");
        if (!en) {
            arr = {};
            arr.enabled = false;
            arr.mode = doc::ArrayMode::None;
            return false;
        }
    }
    arr.enabled = true;
    const std::string mode_str = lower_ascii(j.str("mode", j.str("kind", "grid")));
    if (mode_str == "radial") arr.mode = doc::ArrayMode::Radial;
    else if (mode_str == "path") arr.mode = doc::ArrayMode::Path;
    else if (mode_str == "none") arr.mode = doc::ArrayMode::None;
    else arr.mode = doc::ArrayMode::Grid3D;

    if (const auto* cv = j.get("count"); cv && cv->is_array() && cv->arr.size() >= 3u) {
        arr.count[0] = std::clamp(cv->arr[0].as_u32(1u), 1u, 64u);
        arr.count[1] = std::clamp(cv->arr[1].as_u32(1u), 1u, 64u);
        arr.count[2] = std::clamp(cv->arr[2].as_u32(1u), 1u, 64u);
    } else if (j.contains("count") && j.get("count")->is_number()) {
        arr.count[0] = std::clamp(j.u32("count", 3u), 1u, 64u);
        arr.count[1] = 1u;
        arr.count[2] = 1u;
    } else {
        arr.count[0] = std::clamp(j.u32("count_x", std::max(1u, arr.count[0])), 1u, 64u);
        arr.count[1] = std::clamp(j.u32("count_y", std::max(1u, arr.count[1])), 1u, 64u);
        arr.count[2] = std::clamp(j.u32("count_z", std::max(1u, arr.count[2])), 1u, 64u);
    }

    std::array<float, 3> v{};
    if (const auto* sv = j.get("spacing_yup"); sv && sv->read_vec3(v)) arr.spacing_mm = yup_to_doc_pos(v, doc_z_up);
    else if (const auto* s2 = j.get("step_yup"); s2 && s2->read_vec3(v)) arr.spacing_mm = yup_to_doc_pos(v, doc_z_up);
    else if (const auto* s3 = j.get("spacing_mm"); s3 && s3->read_vec3(v)) arr.spacing_mm = v;

    arr.centered = j.flag("centered", arr.centered);
    arr.local_space = j.flag("local_space", arr.local_space);
    arr.vector_step = j.flag("vector_step", arr.vector_step);
    if (j.contains("radial_axis")) arr.radial_axis = static_cast<uint8_t>(std::min(j.u32("radial_axis"), 2u));
    if (j.contains("radial_count")) arr.radial_count = std::clamp(j.u32("radial_count", 6u), 1u, 128u);
    if (j.contains("radial_radius_mm")) arr.radial_radius_mm = j.flt("radial_radius_mm", 30.0f);
    if (j.contains("radial_start_deg")) arr.radial_start_deg = j.flt("radial_start_deg", 0.0f);
    if (j.contains("radial_arc_deg")) arr.radial_arc_deg = j.flt("radial_arc_deg", 360.0f);
    if (j.contains("radial_axial_step_mm")) arr.radial_axial_step_mm = j.flt("radial_axial_step_mm", 0.0f);
    if (j.contains("radial_align_tangent")) arr.radial_align_tangent = j.flag("radial_align_tangent");
    if (j.contains("path_object_id")) arr.path_object_id = j.u32("path_object_id");
    if (j.contains("path_op_id")) arr.path_op_id = j.u32("path_op_id");
    if (j.contains("path_count")) arr.path_count = std::clamp(j.u32("path_count", 8u), 1u, 128u);
    if (j.contains("path_spacing_mm")) arr.path_spacing_mm = j.flt("path_spacing_mm", 0.0f);
    if (j.contains("path_align_tangent")) arr.path_align_tangent = j.flag("path_align_tangent");
    if (j.contains("blend_k_mm")) arr.blend_k_mm = j.flt("blend_k_mm");
    if (j.contains("per_step_scale")) arr.per_step_scale = j.flt("per_step_scale", 1.0f);
    if (j.contains("blend_op")) {
        const std::string bo = lower_ascii(j.str("blend_op"));
        if (bo == "smooth_union") arr.blend_op = doc::ArrayBlendOp::SmoothUnion;
        else if (bo == "chamfer_union") arr.blend_op = doc::ArrayBlendOp::ChamferUnion;
        else if (bo == "subtract") arr.blend_op = doc::ArrayBlendOp::Subtract;
        else if (bo == "smooth_subtract") arr.blend_op = doc::ArrayBlendOp::SmoothSubtract;
        else arr.blend_op = doc::ArrayBlendOp::Union;
    }
    return arr.is_active();
}

} // namespace

AgentSession::AgentSession() {
    std::error_code ec;
    workspace_root_ = std::filesystem::current_path(ec);
    for (auto cur = workspace_root_; !cur.empty(); cur = cur.parent_path()) {
        if (std::filesystem::exists(cur / "engine" / "CMakeLists.txt", ec)) {
            workspace_root_ = cur;
            break;
        }
        if (cur == cur.parent_path()) break;
    }
    if (!std::filesystem::exists(workspace_root_ / "engine" / "CMakeLists.txt", ec)) {
        const std::filesystem::path known("M:/Neyrosety/Conept-Art-3D-Modeler");
        if (std::filesystem::exists(known / "engine" / "CMakeLists.txt", ec)) {
            workspace_root_ = known;
        }
    }
}

AgentSession::~AgentSession() {
    release_gpu();
}

void AgentSession::set_workspace_root(std::filesystem::path root) {
    if (!root.empty()) {
        workspace_root_ = std::move(root);
        kitbash_ready_ = false;
    }
}

void AgentSession::ensure_kitbash_initialized() {
    if (kitbash_ready_) return;
    kitbash_.initialize(workspace_root_ / "assets" / "kitbash_user",
                        workspace_root_ / ".work" / "kitbash_cache");
    kitbash_ready_ = true;
}

std::filesystem::path AgentSession::resolve_doc_path(const std::string& raw_path) const {
    std::filesystem::path p(raw_path);
    if (p.is_relative()) p = workspace_root_ / p;
    std::error_code ec;
    const auto wp = std::filesystem::weakly_canonical(p, ec);
    return ec ? p : wp;
}

std::filesystem::path AgentSession::resolve_output_path(const std::string& raw_path) const {
    return resolve_doc_path(raw_path);
}

void AgentSession::refresh_disk_mtime(OpenDocEntry& entry) {
    std::error_code ec;
    const auto mt = std::filesystem::last_write_time(entry.path, ec);
    entry.has_mtime = !ec;
    if (!ec) entry.disk_mtime = mt;
}

bool AgentSession::get_or_load_doc(const std::string& raw_path, OpenDocEntry*& out_entry, std::string& out_err) {
    out_entry = nullptr;
    if (raw_path.empty()) {
        out_err = "Missing required 'path'";
        return false;
    }
    const auto p = resolve_doc_path(raw_path);
    const std::string key = p.generic_string();
    auto it = docs_.find(key);
    std::error_code ec;
    const bool exists = std::filesystem::exists(p, ec);
    if (it != docs_.end()) {
        if (exists && it->second->has_mtime) {
            const auto mt = std::filesystem::last_write_time(p, ec);
            if (!ec && mt != it->second->disk_mtime) {
                const auto reloaded = doc::load_document_file(p);
                if (reloaded.ok) {
                    it->second->doc = reloaded.doc;
                    it->second->sel = {};
                    it->second->history.reset(it->second->doc, it->second->sel);
                    it->second->disk_mtime = mt;
                }
            }
        }
        out_entry = it->second.get();
        return true;
    }
    if (!exists) {
        out_err = "Document file not found: " + p.string();
        return false;
    }
    const auto loaded = doc::load_document_file(p);
    if (!loaded.ok) {
        out_err = "Failed to load document: " + loaded.error;
        return false;
    }
    auto entry = std::make_unique<OpenDocEntry>();
    entry->path = p;
    entry->doc = loaded.doc;
    entry->history.reset(entry->doc, entry->sel);
    refresh_disk_mtime(*entry);
    out_entry = entry.get();
    docs_[key] = std::move(entry);
    return true;
}

bool AgentSession::commit_and_save_doc(OpenDocEntry& entry, const std::string& history_label, bool save_to_disk, std::string& out_err) {
    if (!history_label.empty()) {
        entry.history.commit(history_label, entry.doc, entry.sel);
    }
    if (!save_to_disk) return true;
    const bool is_sdf = (entry.path.extension() != ".mcsg");
    if (!doc::save_document_file(entry.doc, entry.path, is_sdf, &out_err)) {
        return false;
    }
    entry.history.mark_saved(entry.doc);
    refresh_disk_mtime(entry);
    return true;
}

void AgentSession::release_gpu() {
    if (gpu_engine_) {
        gpu_engine_->wait_idle();
        gpu_engine_.reset();
    }
    gpu_w_ = 0u;
    gpu_h_ = 0u;
    gpu_doc_key_.clear();
    gpu_ibl_key_.clear();
}

sdf_engine::Engine& AgentSession::ensure_gpu_engine(uint32_t w, uint32_t h) {
    const uint32_t cw = std::clamp(w, 64u, 2560u);
    const uint32_t ch = std::clamp(h, 64u, 2560u);
    if (!gpu_engine_ || gpu_w_ != cw || gpu_h_ != ch) {
        release_gpu();
        sdf_engine::Engine::CreateParams cp{};
        cp.initial_width = cw;
        cp.initial_height = ch;
        cp.wait_on_edit_sync = true;
        cp.non_blocking_frames = false;
        gpu_engine_ = std::make_unique<sdf_engine::Engine>(cp);
        gpu_w_ = cw;
        gpu_h_ = ch;
    }
    return *gpu_engine_;
}

JsonValue AgentSession::dispatch(const std::string& command, const JsonValue& args) {
    if (command == "studio_doc_create") return cmd_doc_create(args);
    if (command == "studio_doc_open_inspect") return cmd_doc_open_inspect(args);
    if (command == "studio_doc_save") return cmd_doc_save(args);
    if (command == "studio_doc_undo_redo") return cmd_doc_undo_redo(args);
    if (command == "studio_apply_ops") return cmd_apply_ops(args);
    if (command == "studio_op_set_modifiers") return cmd_op_set_modifiers(args);
    if (command == "studio_op_set_contour") return cmd_op_set_contour(args);
    if (command == "studio_op_set_gear") return cmd_op_set_gear(args);
    if (command == "studio_tube_edit") return cmd_tube_edit(args);
    if (command == "studio_kitbash_list") return cmd_kitbash_list(args);
    if (command == "studio_kitbash_insert") return cmd_kitbash_insert(args);
    if (command == "studio_kitbash_save") return cmd_kitbash_save(args);
    if (command == "studio_material_set") return cmd_material_set(args);
    if (command == "studio_surface_probe") return cmd_surface_probe(args);
    if (command == "studio_qa") return cmd_qa(args);
    if (command == "studio_render") return cmd_render(args);
    if (command == "studio_export_obj") return cmd_export_obj(args);
    if (command == "studio_hot_reload") return cmd_hot_reload(args);
    if (command == "studio_worker_control") return cmd_worker_control(args);
    return make_error("Unknown tool command: " + command, "unknown_command");
}

JsonValue AgentSession::cmd_doc_create(const JsonValue& args) {
    const std::string raw_path = args.str("path");
    if (raw_path.empty()) return make_error("path is required", "invalid_args");
    const auto p = resolve_doc_path(raw_path);
    std::error_code ec;
    if (!args.flag("overwrite", true) && std::filesystem::exists(p, ec)) {
        return make_error("File already exists (set overwrite=true): " + p.string(), "exists");
    }

    const std::string preset = lower_ascii(args.str("preset", "blank"));
    doc::SceneDocument d = (preset == "probe")
        ? doc::make_default_studio_document()
        : doc::make_blank_studio_document();
    if (preset == "blank" && args.flag("empty", true)) {
        // Optional clean canvas with 0 objects if requested (default keeps blank doc with empty objects when empty=true)
        d.objects.clear();
        d.groups.clear();
    }
    if (preset == "creature") {
        rig::CreatureSpec spec{};
        const std::string desc = args.str("description");
        if (!desc.empty()) {
            spec = rig::spec_from_description(desc);
        } else {
            rig::CreatureTemplate tmpl = rig::CreatureTemplate::Gibbon;
            (void)rig::template_from_name(args.str("creature_template", "gibbon"), &tmpl);
            spec = rig::make_creature_template(tmpl);
        }
        rig::build_creature_into_document(d, spec);
    }
    if (args.contains("z_up")) d.z_up_coords = args.flag("z_up", true);

    std::string err;
    const bool is_sdf = (p.extension() != ".mcsg");
    if (!doc::save_document_file(d, p, is_sdf, &err)) {
        return make_error(err, "io_error");
    }

    auto entry = std::make_unique<OpenDocEntry>();
    entry->path = p;
    entry->doc = std::move(d);
    entry->history.reset(entry->doc, entry->sel);
    entry->history.mark_saved(entry->doc);
    refresh_disk_mtime(*entry);
    const std::string key = p.generic_string();
    docs_[key] = std::move(entry);

    JsonValue inspect_args = JsonValue::object();
    inspect_args.set("path", JsonValue::string(p.generic_string()));
    return cmd_doc_open_inspect(inspect_args);
}

JsonValue AgentSession::cmd_doc_open_inspect(const JsonValue& args) {
    OpenDocEntry* entry = nullptr;
    std::string err;
    if (!get_or_load_doc(args.str("path"), entry, err)) return make_error(err, "not_found");

    const bool inc_ops = args.flag("include_ops", true);
    const bool inc_mats = args.flag("include_materials", true);
    const uint32_t filter_obj_id = args.u32("object_id", 0u);

    const auto& doc = entry->doc;
    const auto comp = doc::compile_document(doc);

    JsonValue out = JsonValue::object();
    out.set("ok", JsonValue::boolean(true));
    out.set("path", JsonValue::string(entry->path.generic_string()));
    out.set("coord_space", JsonValue::string("world_yup"));
    out.set("z_up_coords", JsonValue::boolean(doc.z_up_coords));
    out.set("object_count", JsonValue::integer(static_cast<int64_t>(doc.objects.size())));
    out.set("emitted_edits", JsonValue::integer(comp.stats.emitted_edits));
    out.set("has_bounds", JsonValue::boolean(comp.has_bounds));
    out.set("bounds_min_yup", JsonValue::vec3(comp.bounds_min));
    out.set("bounds_max_yup", JsonValue::vec3(comp.bounds_max));
    out.set("undo_count", JsonValue::integer(static_cast<int64_t>(entry->history.undo_count())));
    out.set("redo_count", JsonValue::integer(static_cast<int64_t>(entry->history.redo_count())));

    // Compute per-object compiled bounds quickly from pick_map
    struct ObjBnd { bool has = false; std::array<float, 3> mn{}; std::array<float, 3> mx{}; };
    std::unordered_map<uint32_t, ObjBnd> obnds;
    for (size_t i = 0; i < comp.world_edits.size() && i < comp.pick_map.size(); ++i) {
        const auto& we = comp.world_edits[i];
        const auto& pm = comp.pick_map[i];
        if (we.op == sdf_engine::Operation::Difference || we.op == sdf_engine::Operation::Replace) continue;
        try {
            const auto gb = sdf::primitive_bounds(we.type, we.transform, we.params);
            const auto eb = sdf::conservative_influence_bounds(we, gb, 0.0f);
            if (!eb) continue;
            auto& ob = obnds[pm.object_id];
            if (!ob.has) {
                ob.has = true;
                ob.mn = {eb->lower[0], eb->lower[1], eb->lower[2]};
                ob.mx = {eb->upper[0], eb->upper[1], eb->upper[2]};
            } else {
                for (int a = 0; a < 3; ++a) {
                    ob.mn[a] = std::min(ob.mn[a], eb->lower[a]);
                    ob.mx[a] = std::max(ob.mx[a], eb->upper[a]);
                }
            }
        } catch (...) {
        }
    }

    auto serialize_op = [&](const auto& self_fn, const doc::CsgOpNode& op) -> JsonValue {
        JsonValue jo = JsonValue::object();
        jo.set("op_id", JsonValue::integer(op.id));
        jo.set("name", JsonValue::string(op.name));
        jo.set("type", JsonValue::string(op.type));
        jo.set("mode", JsonValue::string(op.mode.empty() ? "union" : op.mode));
        jo.set("pos_yup", JsonValue::vec3(doc_to_yup_pos(op.transform.t, doc.z_up_coords)));
        jo.set("euler_deg_yup", JsonValue::vec3(basis_to_euler_deg(doc_rot_to_yup(op.transform.r, doc.z_up_coords))));
        jo.set("half_size_yup", JsonValue::vec3(doc_to_yup_extents(op.transform.s, doc.z_up_coords)));
        jo.set("blend_mm", JsonValue::number(op.has_blend ? op.blend : 0.0f));
        jo.set("m_flag", JsonValue::integer(op.has_m_flag ? op.m_flag : 0));
        if (op.has_paint_cut || op.paint_cut) jo.set("paint_cut", JsonValue::boolean(op.paint_cut));
        if (op.has_rgb) jo.set("rgb", JsonValue::u8_rgb(op.rgb));
        if (!op.curve_points.empty()) jo.set("curve_point_count", JsonValue::integer(static_cast<int64_t>(op.curve_points.size())));
        if (op.type == "gear") jo.set("teeth", JsonValue::integer(op.gear.teeth));
        if (!op.children.empty()) {
            JsonValue ch = JsonValue::array();
            for (const auto& c : op.children) ch.push(self_fn(self_fn, c));
            jo.set("children", std::move(ch));
        }
        return jo;
    };

    const auto hierarchy = doc::resolve_object_hierarchy(doc);
    JsonValue jobjs = JsonValue::array();
    for (size_t oi = 0; oi < doc.objects.size(); ++oi) {
        const auto& obj = doc.objects[oi];
        if (filter_obj_id != 0u && obj.id != filter_obj_id) continue;
        const auto& rinfo = hierarchy[oi];
        JsonValue jo = JsonValue::object();
        jo.set("object_id", JsonValue::integer(obj.id));
        jo.set("parent_id", JsonValue::integer(obj.parent_id));
        jo.set("type", JsonValue::string(obj.type));
        jo.set("is_folder", JsonValue::boolean(obj.is_folder()));
        jo.set("cid", JsonValue::integer(obj.is_folder() ? 0u : obj.cid));
        jo.set("cid_users", JsonValue::integer(obj.is_folder() ? 0u : doc::count_cid_users(doc, obj.cid)));
        jo.set("name", JsonValue::string(obj.name));
        jo.set("res", JsonValue::integer(obj.res));
        jo.set("mid", JsonValue::integer(obj.mid));
        jo.set("mid2", JsonValue::integer(obj.mid2));
        jo.set("visible", JsonValue::boolean(obj.visible));
        jo.set("eff_visible", JsonValue::boolean(rinfo.eff_visible));
        jo.set("locked", JsonValue::boolean(obj.locked));
        jo.set("eff_locked", JsonValue::boolean(rinfo.eff_locked));
        jo.set("pos_yup", JsonValue::vec3(doc_to_yup_pos(rinfo.world_trs.t, doc.z_up_coords)));
        jo.set("euler_deg_yup", JsonValue::vec3(basis_to_euler_deg(doc_rot_to_yup(rinfo.world_trs.r, doc.z_up_coords))));
        jo.set("scale_yup", JsonValue::vec3(doc_to_yup_extents(rinfo.world_trs.s, doc.z_up_coords)));
        if (rinfo.parent_id != 0u) {
            jo.set("local_pos_yup", JsonValue::vec3(doc_to_yup_pos(obj.transform.t, doc.z_up_coords)));
        }
        const auto bit = obnds.find(obj.id);
        if (bit != obnds.end() && bit->second.has) {
            jo.set("bounds_min_yup", JsonValue::vec3(bit->second.mn));
            jo.set("bounds_max_yup", JsonValue::vec3(bit->second.mx));
        }
        if (inc_ops && !obj.is_folder()) {
            if (const auto* grp = doc::find_group_by_cid(doc, obj.cid)) {
                JsonValue jops = JsonValue::array();
                for (const auto& op : grp->ops) jops.push(serialize_op(serialize_op, op));
                jo.set("ops", std::move(jops));
            }
        }
        jobjs.push(std::move(jo));
    }
    out.set("objects", std::move(jobjs));

    if (inc_mats) {
        JsonValue jmats = JsonValue::array();
        for (size_t i = 0; i < doc.materials.size(); ++i) {
            const auto& m = doc.materials[i];
            JsonValue jm = JsonValue::object();
            jm.set("slot", JsonValue::integer(static_cast<int64_t>(i)));
            jm.set("name", JsonValue::string(m.name));
            jm.set("rough", JsonValue::number(m.rough));
            jm.set("metal", JsonValue::number(m.metal));
            jm.set("emit", JsonValue::number(m.emit));
            jm.set("shader_type", JsonValue::integer(m.shader_type));
            jm.set("proc_mode", JsonValue::integer(m.proc_mode));
            jm.set("edge_wear", JsonValue::number(m.edge_wear));
            jm.set("cavity_strength", JsonValue::number(m.cavity_strength));
            jm.set("albedo_rgb", JsonValue::vec3(m.albedo_rgb));
            jmats.push(std::move(jm));
        }
        out.set("materials", std::move(jmats));
    }

    JsonValue jdiag = JsonValue::array();
    for (const auto& d : comp.diagnostics) {
        JsonValue jd = JsonValue::object();
        jd.set("object_id", JsonValue::integer(d.object_id));
        jd.set("op_id", JsonValue::integer(d.op_id));
        jd.set("message", JsonValue::string(d.message));
        jdiag.push(std::move(jd));
    }
    out.set("diagnostics", std::move(jdiag));
    return out;
}

JsonValue AgentSession::cmd_doc_save(const JsonValue& args) {
    OpenDocEntry* entry = nullptr;
    std::string err;
    if (!get_or_load_doc(args.str("path"), entry, err)) return make_error(err, "not_found");
    const std::string save_as = args.str("save_as_path");
    const std::string fmt = lower_ascii(args.str("format"));
    std::filesystem::path target = save_as.empty() ? entry->path : resolve_doc_path(save_as);
    const bool is_sdf = fmt.empty() ? (target.extension() != ".mcsg") : (fmt != "mcsg");
    if (!doc::save_document_file(entry->doc, target, is_sdf, &err)) {
        return make_error(err, "save_error");
    }
    if (save_as.empty() && is_sdf) {
        entry->history.mark_saved(entry->doc);
        refresh_disk_mtime(*entry);
    }
    JsonValue out = JsonValue::object();
    out.set("ok", JsonValue::boolean(true));
    out.set("saved_path", JsonValue::string(target.generic_string()));
    out.set("format", JsonValue::string(is_sdf ? "sdfdoc" : "mcsg"));
    return out;
}

JsonValue AgentSession::cmd_doc_undo_redo(const JsonValue& args) {
    OpenDocEntry* entry = nullptr;
    std::string err;
    if (!get_or_load_doc(args.str("path"), entry, err)) return make_error(err, "not_found");
    const std::string action = lower_ascii(args.str("action", "status"));
    const int steps = std::clamp(args.int_val("steps", 1), 1, 64);
    int applied = 0;
    if (action == "undo") {
        for (int s = 0; s < steps && entry->history.can_undo(); ++s) {
            if (entry->history.undo(entry->doc, entry->sel)) ++applied;
        }
        if (applied > 0 && !commit_and_save_doc(*entry, "", true, err)) return make_error(err, "save_error");
    } else if (action == "redo") {
        for (int s = 0; s < steps && entry->history.can_redo(); ++s) {
            if (entry->history.redo(entry->doc, entry->sel)) ++applied;
        }
        if (applied > 0 && !commit_and_save_doc(*entry, "", true, err)) return make_error(err, "save_error");
    }
    JsonValue out = JsonValue::object();
    out.set("ok", JsonValue::boolean(true));
    out.set("applied", JsonValue::integer(applied));
    out.set("can_undo", JsonValue::boolean(entry->history.can_undo()));
    out.set("can_redo", JsonValue::boolean(entry->history.can_redo()));
    out.set("undo_count", JsonValue::integer(static_cast<int64_t>(entry->history.undo_count())));
    out.set("redo_count", JsonValue::integer(static_cast<int64_t>(entry->history.redo_count())));
    return out;
}

JsonValue AgentSession::cmd_apply_ops(const JsonValue& args) {
    OpenDocEntry* entry = nullptr;
    std::string err;
    if (!get_or_load_doc(args.str("path"), entry, err)) return make_error(err, "not_found");
    const auto* ops_arr = args.get("operations");
    if (!ops_arr || !ops_arr->is_array()) return make_error("operations[] array is required", "invalid_args");

    doc::SceneDocument backup_doc = entry->doc;
    doc::SelectionState backup_sel = entry->sel;
    auto& doc = entry->doc;
    std::unordered_map<std::string, uint32_t> id_map;

    auto resolve_id = [&](const JsonValue& step, std::string_view id_key, std::string_view ref_key) -> uint32_t {
        if (step.contains(id_key)) {
            const uint32_t v = step.u32(id_key, 0u);
            if (v > 0u) return v;
        }
        if (step.contains(ref_key)) {
            const auto it = id_map.find(step.str(ref_key));
            if (it != id_map.end()) return it->second;
        }
        return 0u;
    };

    const bool default_isolate = args.flag("isolate_shared_group", false);
    const bool allow_shared = args.flag("allow_shared_group_edit", false);
    auto check_shared_safe = [&](doc::ObjectNode* obj, const JsonValue& step) -> bool {
        if (!obj || obj->is_folder()) {
            err = "Object not found or is a folder";
            return false;
        }
        if (doc::count_cid_users(doc, obj->cid) <= 1u) return true;
        if (step.flag("isolate_instance", default_isolate)) {
            return doc::make_object_unique(doc, obj->id);
        }
        if (step.flag("allow_shared_group_edit", allow_shared)) return true;
        err = "Object cid is shared by multiple instances (set isolate_instance=true or allow_shared_group_edit=true)";
        return false;
    };

    auto rollback = [&](std::string msg, std::string code = "op_failed") {
        entry->doc = std::move(backup_doc);
        entry->sel = backup_sel;
        return make_error(std::move(msg), std::move(code));
    };

    for (size_t idx = 0; idx < ops_arr->arr.size(); ++idx) {
        const auto& step = ops_arr->arr[idx];
        const std::string action = lower_ascii(step.str("action"));
        const std::string cid_ref = step.str("client_id");

        if (action == "create_object") {
            const std::string prim = lower_ascii(step.str("primitive", "cube"));
            const std::string name = step.str("name", doc::make_unique_numbered_object_name(doc, doc::default_object_prefix_for_primitive(prim)));
            uint32_t op_id = 0u;
            const uint32_t obj_id = doc::add_object_with_primitive(doc, name, prim, &op_id);
            auto* obj = doc::find_object(doc, obj_id);
            auto* grp = obj ? doc::find_group_by_cid(doc, obj->cid) : nullptr;
            if (!obj || !grp || grp->ops.empty()) return rollback("Failed to allocate object");

            if (step.contains("res")) obj->res = std::clamp(step.u32("res", 56u), 16u, 192u);
            if (step.contains("mid")) obj->mid = step.u32("mid", 0u);
            if (step.contains("mid2")) obj->mid2 = step.u32("mid2", 1u);
            if (step.contains("visible")) obj->visible = step.flag("visible", true);
            if (step.contains("locked")) obj->locked = step.flag("locked", false);
            if (step.contains("parent_id") || step.contains("parent_ref")) {
                const uint32_t pid = resolve_id(step, "parent_id", "parent_ref");
                if (pid != 0u && !doc::reparent_object(doc, obj_id, pid, false)) {
                    return rollback("Failed assigning parent_id=" + std::to_string(pid));
                }
                obj = doc::find_object(doc, obj_id);
                grp = obj ? doc::find_group_by_cid(doc, obj->cid) : nullptr;
            }

            // Pos/Rot/ObjScale -> ObjectNode::transform; Primitive Size/Radius/Height -> root CsgOpNode
            if (!apply_object_node_transform_fields(doc, *obj, step, err)) {
                return rollback(err);
            }
            if (step.contains("op_size_mm") || step.contains("size_mm") || step.contains("half_size_mm") ||
                step.contains("radius_mm") || step.contains("height_mm") || step.contains("half_height_mm")) {
                JsonValue op_sz = JsonValue::object();
                if (step.contains("coord_space")) op_sz.set("coord_space", JsonValue::string(step.str("coord_space")));
                if (const auto* a = step.get("op_size_mm") ? step.get("op_size_mm") : step.get("size_mm")) op_sz.set("size_mm", *a);
                if (const auto* a = step.get("half_size_mm")) op_sz.set("half_size_mm", *a);
                if (const auto* a = step.get("radius_mm")) op_sz.set("radius_mm", *a);
                if (const auto* a = step.get("height_mm")) op_sz.set("height_mm", *a);
                if (const auto* a = step.get("half_height_mm")) op_sz.set("half_height_mm", *a);
                if (!apply_op_transform_fields(doc, *obj, *grp, 0u, op_id, grp->ops[0].transform, op_sz, err)) {
                    return rollback(err);
                }
            }
            if (!apply_modifiers_to_op(grp->ops[0], step, doc.z_up_coords, err)) return rollback(err);
            if (step.contains("op_name")) grp->ops[0].name = step.str("op_name");
            if (!cid_ref.empty()) id_map[cid_ref] = obj_id;
            const std::string op_ref = step.str("op_client_id");
            if (!op_ref.empty()) id_map[op_ref] = op_id;
        } else if (action == "create_folder") {
            const std::string name = step.str("name", doc::make_unique_numbered_object_name(doc, "Folder"));
            const uint32_t pid = resolve_id(step, "parent_id", "parent_ref");
            std::vector<uint32_t> child_ids;
            if (const auto* ids_j = step.get("object_ids"); ids_j && ids_j->is_array()) {
                for (const auto& iv : ids_j->arr) {
                    if (iv.is_string()) {
                        const auto it = id_map.find(iv.as_string());
                        if (it != id_map.end()) child_ids.push_back(it->second);
                    } else if (iv.as_u32() > 0u) {
                        child_ids.push_back(iv.as_u32());
                    }
                }
            }
            const bool center_pivot = step.flag("center_pivot", false);
            const uint32_t fid = child_ids.empty()
                ? doc::add_folder_object(doc, name, pid)
                : doc::group_objects_into_folder(doc, child_ids, name, center_pivot);
            if (fid == 0u) return rollback("create_folder failed");
            if (!child_ids.empty() && pid != 0u) {
                (void)doc::reparent_object(doc, fid, pid, true);
            }
            if (auto* fo = doc::find_object(doc, fid)) {
                if (step.contains("visible")) fo->visible = step.flag("visible", true);
                if (step.contains("locked")) fo->locked = step.flag("locked", false);
                if (!apply_object_node_transform_fields(doc, *fo, step, err)) return rollback(err);
            }
            if (!cid_ref.empty()) id_map[cid_ref] = fid;
        } else if (action == "reparent_object") {
            const uint32_t obj_id = resolve_id(step, "object_id", "object_ref");
            const uint32_t pid = resolve_id(step, "parent_id", "parent_ref");
            const bool preserve_w = step.flag("preserve_world", true);
            if (!doc::reparent_object(doc, obj_id, pid, preserve_w)) {
                return rollback("reparent_object failed");
            }
        } else if (action == "ungroup_folder") {
            const uint32_t fid = resolve_id(step, "object_id", "object_ref");
            if (!doc::ungroup_folder(doc, fid)) {
                return rollback("ungroup_folder failed");
            }
        } else if (action == "delete_object") {
            const uint32_t obj_id = resolve_id(step, "object_id", "object_ref");
            if (!doc::delete_object(doc, obj_id)) return rollback("delete_object failed for id " + std::to_string(obj_id));
        } else if (action == "duplicate_instance") {
            const uint32_t obj_id = resolve_id(step, "object_id", "object_ref");
            uint32_t new_id = 0u;
            if (!doc::duplicate_object_instance(doc, obj_id, &new_id)) return rollback("duplicate_instance failed");
            if (auto* no = doc::find_object(doc, new_id)) {
                if (step.contains("name")) no->name = step.str("name");
                if (!apply_object_node_transform_fields(doc, *no, step, err)) return rollback(err);
            }
            if (!cid_ref.empty()) id_map[cid_ref] = new_id;
        } else if (action == "make_unique") {
            const uint32_t obj_id = resolve_id(step, "object_id", "object_ref");
            uint32_t new_cid = 0u;
            if (!doc::make_object_unique(doc, obj_id, &new_cid)) return rollback("make_unique failed");
        } else if (action == "rename_object" || action == "set_object_props") {
            const uint32_t obj_id = resolve_id(step, "object_id", "object_ref");
            auto* obj = doc::find_object(doc, obj_id);
            if (!obj) return rollback("Object not found: " + std::to_string(obj_id));
            if (step.contains("parent_id") || step.contains("parent_ref")) {
                const uint32_t pid = resolve_id(step, "parent_id", "parent_ref");
                if (!doc::reparent_object(doc, obj_id, pid, step.flag("preserve_world", true))) {
                    return rollback("Failed reparenting object to parent_id=" + std::to_string(pid));
                }
                obj = doc::find_object(doc, obj_id);
                if (!obj) return rollback("Object vanished after reparent");
            }
            if (step.contains("name")) obj->name = step.str("name");
            if (step.contains("res")) obj->res = std::clamp(step.u32("res", obj->res), 16u, 192u);
            if (step.contains("mid")) obj->mid = step.u32("mid", obj->mid);
            if (step.contains("mid2")) obj->mid2 = step.u32("mid2", obj->mid2);
            if (step.contains("visible")) obj->visible = step.flag("visible", obj->visible);
            if (step.contains("locked")) obj->locked = step.flag("locked", obj->locked);
            if (!apply_object_node_transform_fields(doc, *obj, step, err)) return rollback(err);
            if (!obj->is_folder()) {
                if (const auto* arr_j = step.get("array"); arr_j && arr_j->is_object()) {
                    obj->has_array = apply_array_spec(*arr_j, obj->array, doc.z_up_coords);
                }
            }
        } else if (action == "add_op") {
            const uint32_t obj_id = resolve_id(step, "object_id", "object_ref");
            auto* obj = doc::find_object(doc, obj_id);
            if (!check_shared_safe(obj, step)) return rollback(err, "cid_shared");
            auto* grp = doc::find_group_by_cid(doc, obj->cid);
            if (!grp) return rollback("Group missing");

            const std::string prim = lower_ascii(step.str("primitive", "cube"));
            std::string m = lower_ascii(step.str("mode", ""));
            if (m == "union") m.clear();
            doc::CsgOpNode nop = doc::make_basic_op(doc, prim, m);
            if (prim == "tube" || prim == "pipe") nop.curve_is_3d = step.flag("curve_is_3d", true);

            const uint32_t parent_gid = resolve_id(step, "parent_group_op_id", "parent_group_ref");
            const uint32_t after_id = resolve_id(step, "after_op_id", "after_op_ref");
            if (!apply_op_transform_fields(doc, *obj, *grp, parent_gid, 0u, nop.transform, step, err)) {
                return rollback(err);
            }
            if (!apply_modifiers_to_op(nop, step, doc.z_up_coords, err)) return rollback(err);
            if (const auto* arr_j = step.get("array"); arr_j && arr_j->is_object()) {
                nop.has_array = apply_array_spec(*arr_j, nop.array, doc.z_up_coords);
            }
            const uint32_t new_op_id = nop.id;
            if (parent_gid != 0u) {
                auto* pg = doc::find_op_recursive(grp->ops, parent_gid);
                if (!pg || pg->type != "group") return rollback("parent_group_op_id is not a group");
                if (after_id != 0u) {
                    auto it = std::find_if(pg->children.begin(), pg->children.end(), [&](const auto& c) { return c.id == after_id; });
                    if (it != pg->children.end()) pg->children.insert(std::next(it), std::move(nop));
                    else pg->children.push_back(std::move(nop));
                } else {
                    pg->children.push_back(std::move(nop));
                }
            } else {
                doc::insert_op_after_in_group(*grp, after_id, std::move(nop));
            }
            if (!cid_ref.empty()) id_map[cid_ref] = new_op_id;
        } else if (action == "update_op") {
            const uint32_t obj_id = resolve_id(step, "object_id", "object_ref");
            const uint32_t op_id = resolve_id(step, "op_id", "op_ref");
            auto* obj = doc::find_object(doc, obj_id);
            if (!check_shared_safe(obj, step)) return rollback(err, "cid_shared");
            auto* grp = doc::find_group_by_cid(doc, obj->cid);
            auto* op = grp ? doc::find_op_recursive(grp->ops, op_id) : nullptr;
            if (!op) return rollback("op_id not found: " + std::to_string(op_id));
            if (!apply_op_transform_fields(doc, *obj, *grp, 0u, op_id, op->transform, step, err)) return rollback(err);
            if (!apply_modifiers_to_op(*op, step, doc.z_up_coords, err)) return rollback(err);
            if (const auto* arr_j = step.get("array"); arr_j && arr_j->is_object()) {
                op->has_array = apply_array_spec(*arr_j, op->array, doc.z_up_coords);
            }
        } else if (action == "delete_op") {
            const uint32_t obj_id = resolve_id(step, "object_id", "object_ref");
            const uint32_t op_id = resolve_id(step, "op_id", "op_ref");
            auto* obj = doc::find_object(doc, obj_id);
            if (!check_shared_safe(obj, step)) return rollback(err, "cid_shared");
            auto* grp = doc::find_group_by_cid(doc, obj->cid);
            if (!grp || !doc::delete_op_in_group(*grp, op_id)) return rollback("delete_op failed");
        } else if (action == "move_op") {
            const uint32_t obj_id = resolve_id(step, "object_id", "object_ref");
            const uint32_t op_id = resolve_id(step, "op_id", "op_ref");
            auto* obj = doc::find_object(doc, obj_id);
            if (!check_shared_safe(obj, step)) return rollback(err, "cid_shared");
            auto* grp = doc::find_group_by_cid(doc, obj->cid);
            if (!grp || !doc::move_op_in_group(*grp, op_id, step.int_val("delta", 1))) return rollback("move_op failed");
        } else if (action == "duplicate_op") {
            const uint32_t obj_id = resolve_id(step, "object_id", "object_ref");
            const uint32_t op_id = resolve_id(step, "op_id", "op_ref");
            auto* obj = doc::find_object(doc, obj_id);
            if (!check_shared_safe(obj, step)) return rollback(err, "cid_shared");
            auto* grp = doc::find_group_by_cid(doc, obj->cid);
            uint32_t new_op = 0u;
            if (!grp || !doc::duplicate_op_in_group(doc, *grp, op_id, &new_op)) return rollback("duplicate_op failed");
            if (auto* dup = doc::find_op_recursive(grp->ops, new_op)) {
                if (!apply_op_transform_fields(doc, *obj, *grp, 0u, new_op, dup->transform, step, err)) return rollback(err);
                if (!apply_modifiers_to_op(*dup, step, doc.z_up_coords, err)) return rollback(err);
            }
            if (!cid_ref.empty()) id_map[cid_ref] = new_op;
        } else if (action == "wrap_group") {
            const uint32_t obj_id = resolve_id(step, "object_id", "object_ref");
            auto* obj = doc::find_object(doc, obj_id);
            if (!check_shared_safe(obj, step)) return rollback(err, "cid_shared");
            auto* grp = doc::find_group_by_cid(doc, obj->cid);
            if (!grp) return rollback("Group not found");
            const auto* ids_j = step.get("op_ids");
            std::vector<uint32_t> target_ids;
            if (ids_j && ids_j->is_array()) {
                for (const auto& iv : ids_j->arr) target_ids.push_back(iv.as_u32());
            } else {
                const uint32_t single_op = resolve_id(step, "op_id", "op_ref");
                if (single_op > 0u) target_ids.push_back(single_op);
            }
            if (target_ids.empty()) return rollback("wrap_group needs op_ids[] or op_id");
            std::vector<doc::CsgOpNode>* parent_vec = nullptr;
            (void)find_parent_group_for_op(grp->ops, target_ids[0], parent_vec);
            if (!parent_vec) return rollback("op_id not found in group");

            doc::CsgOpNode gnode{};
            gnode.id = doc.allocate_id();
            gnode.type = "group";
            gnode.name = step.str("name", "SubGroup");
            if (!apply_modifiers_to_op(gnode, step, doc.z_up_coords, err)) return rollback(err);

            size_t first_idx = parent_vec->size();
            std::vector<doc::CsgOpNode> remaining;
            for (size_t i = 0; i < parent_vec->size(); ++i) {
                auto& cand = (*parent_vec)[i];
                if (std::find(target_ids.begin(), target_ids.end(), cand.id) != target_ids.end()) {
                    first_idx = std::min(first_idx, remaining.size());
                    gnode.children.push_back(std::move(cand));
                } else {
                    remaining.push_back(std::move(cand));
                }
            }
            if (gnode.children.empty()) return rollback("No matching ops to wrap");
            const uint32_t gid = gnode.id;
            remaining.insert(remaining.begin() + static_cast<ptrdiff_t>(std::min(first_idx, remaining.size())), std::move(gnode));
            *parent_vec = std::move(remaining);
            if (!cid_ref.empty()) id_map[cid_ref] = gid;
        } else if (action == "bake_array") {
            const uint32_t obj_id = resolve_id(step, "object_id", "object_ref");
            const uint32_t op_id = resolve_id(step, "op_id", "op_ref");
            if (op_id == 0u) {
                if (!doc::bake_object_array(doc, obj_id, step.flag("unique_groups", true))) return rollback("bake_object_array failed");
            } else {
                auto* obj = doc::find_object(doc, obj_id);
                if (!check_shared_safe(obj, step)) return rollback(err, "cid_shared");
                auto* grp = doc::find_group_by_cid(doc, obj->cid);
                if (!grp || !doc::bake_op_array(doc, *grp, obj->id, op_id)) return rollback("bake_op_array failed");
            }
        } else if (action == "drop_to_floor" || action == "align_to_target") {
            const uint32_t obj_id = resolve_id(step, "object_id", "object_ref");
            auto* obj = doc::find_object(doc, obj_id);
            if (!obj) return rollback("Object not found for align/drop");
            QaOptions qopt{};
            qopt.samples_per_body = 96u;
            qopt.check_tube_endpoints = false;
            qopt.check_mirror_seams = false;
            const auto rep = run_studio_qa(doc, qopt);
            const auto collect_id_bounds = [&](uint32_t root_id, std::array<float, 3>& out_mn, std::array<float, 3>& out_mx) -> bool {
                const auto sub = doc::collect_object_subtree_ids(doc, root_id);
                bool found = false;
                for (const auto& b : rep.bodies) {
                    if (b.empty_after_csg) continue;
                    if (std::find(sub.begin(), sub.end(), b.object_id) == sub.end()) continue;
                    if (!found) { out_mn = b.bounds_min_yup; out_mx = b.bounds_max_yup; found = true; }
                    else {
                        for (int k = 0; k < 3; ++k) {
                            out_mn[k] = std::min(out_mn[k], b.bounds_min_yup[k]);
                            out_mx[k] = std::max(out_mx[k], b.bounds_max_yup[k]);
                        }
                    }
                }
                return found;
            };
            std::array<float, 3> smin{}, smax{};
            if (!collect_id_bounds(obj_id, smin, smax)) return rollback("Source object has no compiled surface bounds");
            std::array<float, 3> shift{0, 0, 0};
            if (action == "drop_to_floor") {
                const float fy = step.flt("floor_y_mm", 0.0f);
                shift[1] = fy - smin[1];
            } else {
                const uint32_t tgt_id = resolve_id(step, "target_object_id", "target_ref");
                std::array<float, 3> tmin{}, tmax{};
                if (!collect_id_bounds(tgt_id, tmin, tmax)) return rollback("target_object_id has no compiled surface bounds");
                const std::string mode = lower_ascii(step.str("mode", "on_top"));
                const float gap = step.flt("gap_mm", 0.0f);
                if (mode == "on_top") shift[1] = (tmax[1] + gap) - smin[1];
                else if (mode == "under") shift[1] = (tmin[1] - gap) - smax[1];
                else if (mode == "right_of") shift[0] = (tmax[0] + gap) - smin[0];
                else if (mode == "left_of") shift[0] = (tmin[0] - gap) - smax[0];
                else if (mode == "front_of") shift[2] = (tmax[2] + gap) - smin[2];
                else if (mode == "back_of") shift[2] = (tmin[2] - gap) - smax[2];
                else if (mode == "center_x") shift[0] = 0.5f * ((tmin[0] + tmax[0]) - (smin[0] + smax[0]));
                else if (mode == "center_y") shift[1] = 0.5f * ((tmin[1] + tmax[1]) - (smin[1] + smax[1]));
                else if (mode == "center_z") shift[2] = 0.5f * ((tmin[2] + tmax[2]) - (smin[2] + smax[2]));
                else return rollback("Unknown align_to_target mode: " + mode);
            }
            const auto ddoc = yup_to_doc_pos(shift, doc.z_up_coords);
            if (obj->parent_id != 0u) {
                const doc::TransformTrs parent_w = doc::effective_object_world_transform(doc, obj->parent_id);
                doc::TransformTrs wtr = doc::compose_transform_trs(parent_w, obj->transform);
                wtr.t[0] += ddoc[0];
                wtr.t[1] += ddoc[1];
                wtr.t[2] += ddoc[2];
                obj->transform = doc::world_to_parent_local_transform(parent_w, wtr);
            } else {
                obj->transform.t[0] += ddoc[0];
                obj->transform.t[1] += ddoc[1];
                obj->transform.t[2] += ddoc[2];
            }
            obj->has_t = true;
        } else {
            return rollback("Unknown operation action: " + action);
        }
    }

    if (!doc::validate_scene_document(doc, &err)) {
        return rollback("Document validation failed: " + err, "validation_error");
    }
    const auto comp = doc::compile_document(doc);
    if (!commit_and_save_doc(*entry, args.str("label", "Apply Ops Batch"), args.flag("save", true), err)) {
        return make_error(err, "save_error");
    }

    JsonValue out = JsonValue::object();
    out.set("ok", JsonValue::boolean(true));
    JsonValue jmap = JsonValue::object();
    for (const auto& [k, v] : id_map) jmap.set(k, JsonValue::integer(v));
    out.set("id_map", std::move(jmap));
    out.set("object_count", JsonValue::integer(static_cast<int64_t>(doc.objects.size())));
    out.set("emitted_edits", JsonValue::integer(comp.stats.emitted_edits));
    out.set("bounds_min_yup", JsonValue::vec3(comp.bounds_min));
    out.set("bounds_max_yup", JsonValue::vec3(comp.bounds_max));
    JsonValue jdiag = JsonValue::array();
    for (const auto& d : comp.diagnostics) jdiag.push(JsonValue::string(d.message));
    out.set("diagnostics", std::move(jdiag));
    return out;
}

JsonValue AgentSession::cmd_op_set_modifiers(const JsonValue& args) {
    OpenDocEntry* entry = nullptr;
    std::string err;
    if (!get_or_load_doc(args.str("path"), entry, err)) return make_error(err, "not_found");
    auto* obj = doc::find_object(entry->doc, args.u32("object_id"));
    if (!obj) return make_error("object_id not found", "not_found");
    if (doc::count_cid_users(entry->doc, obj->cid) > 1u && !args.flag("allow_shared_group_edit", false)) {
        if (args.flag("isolate_instance", false)) doc::make_object_unique(entry->doc, obj->id);
        else return make_error("Shared cid instance: pass isolate_instance=true", "cid_shared");
    }
    auto* grp = doc::find_group_by_cid(entry->doc, obj->cid);
    auto* op = grp ? doc::find_op_recursive(grp->ops, args.u32("op_id")) : nullptr;
    if (!op) return make_error("op_id not found", "not_found");
    if (!apply_modifiers_to_op(*op, args, entry->doc.z_up_coords, err)) return make_error(err, "invalid_args");
    if (!commit_and_save_doc(*entry, "Op Set Modifiers", args.flag("save", true), err)) return make_error(err, "save_error");

    JsonValue out = JsonValue::object();
    out.set("ok", JsonValue::boolean(true));
    out.set("object_id", JsonValue::integer(obj->id));
    out.set("op_id", JsonValue::integer(op->id));
    return out;
}

JsonValue AgentSession::cmd_op_set_contour(const JsonValue& args) {
    OpenDocEntry* entry = nullptr;
    std::string err;
    if (!get_or_load_doc(args.str("path"), entry, err)) return make_error(err, "not_found");
    auto* obj = doc::find_object(entry->doc, args.u32("object_id"));
    if (!obj) return make_error("object_id not found", "not_found");
    if (doc::count_cid_users(entry->doc, obj->cid) > 1u && !args.flag("allow_shared_group_edit", false)) {
        if (args.flag("isolate_instance", false)) doc::make_object_unique(entry->doc, obj->id);
        else return make_error("Shared cid instance", "cid_shared");
    }
    auto* grp = doc::find_group_by_cid(entry->doc, obj->cid);
    if (!grp) return make_error("group not found", "not_found");

    const std::string kind = lower_ascii(args.str("kind", "bpoly"));
    uint32_t op_id = args.u32("op_id", 0u);
    doc::CsgOpNode* op = (op_id > 0u) ? doc::find_op_recursive(grp->ops, op_id) : nullptr;
    if (!op) {
        op_id = doc::add_op_to_group(entry->doc, *grp, kind, args.str("mode"));
        op = doc::find_op_recursive(grp->ops, op_id);
    }
    if (!op) return make_error("Failed to create contour op");

    op->type = kind;
    if (args.contains("sweep")) op->op = lower_ascii(args.str("sweep"));
    if (args.contains("name")) op->name = args.str("name");
    if (!apply_op_transform_fields(entry->doc, *obj, *grp, 0u, op->id, op->transform, args, err)) return make_error(err);
    if (!apply_modifiers_to_op(*op, args, entry->doc.z_up_coords, err)) return make_error(err);

    if (kind == "bpoly") {
        if (const auto* vj = args.get("verts_2d"); vj && vj->is_array()) {
            std::string v_s, vr_s;
            for (size_t i = 0; i < vj->arr.size(); ++i) {
                const auto& pt = vj->arr[i];
                float x = 0, y = 0, r = 0;
                if (pt.is_array() && pt.arr.size() >= 2u) {
                    x = pt.arr[0].as_float(); y = pt.arr[1].as_float();
                    if (pt.arr.size() >= 3u) r = pt.arr[2].as_float();
                } else if (pt.is_object()) {
                    x = pt.flt("x"); y = pt.flt("y"); r = pt.flt("fillet_mm");
                }
                if (i > 0) { v_s += " "; vr_s += " "; }
                v_s += fmt_f(x) + " " + fmt_f(y);
                vr_s += fmt_f(r);
            }
            set_or_replace_ef(op->extra_fields, "v_n", std::to_string(vj->arr.size()), false);
            set_or_replace_ef(op->extra_fields, "v", v_s, false);
            set_or_replace_ef(op->extra_fields, "v_r", vr_s, false);
        }
        if (args.contains("closed")) set_or_replace_ef(op->extra_fields, "closed", args.flag("closed", true) ? "1" : "0", false);
    } else if (kind == "svg") {
        if (args.contains("svg_d")) set_or_replace_ef(op->extra_fields, "svg", args.str("svg_d"), false);
    } else if (kind == "chr") {
        if (args.contains("text")) set_or_replace_ef(op->extra_fields, "text", args.str("text"), false);
        if (args.contains("font")) set_or_replace_ef(op->extra_fields, "font", args.str("font"), false);
        if (args.contains("font_path")) set_or_replace_ef(op->extra_fields, "font_path", args.str("font_path"), false);
    } else if (kind == "circle") {
        if (args.contains("angle_deg")) set_or_replace_ef(op->extra_fields, "angle", fmt_f(args.flt("angle_deg", 360.0f)), false);
    }
    if (!commit_and_save_doc(*entry, "Set Contour", args.flag("save", true), err)) return make_error(err, "save_error");

    JsonValue out = JsonValue::object();
    out.set("ok", JsonValue::boolean(true));
    out.set("object_id", JsonValue::integer(obj->id));
    out.set("op_id", JsonValue::integer(op->id));
    return out;
}

JsonValue AgentSession::cmd_op_set_gear(const JsonValue& args) {
    OpenDocEntry* entry = nullptr;
    std::string err;
    if (!get_or_load_doc(args.str("path"), entry, err)) return make_error(err, "not_found");
    auto* obj = doc::find_object(entry->doc, args.u32("object_id"));
    if (!obj) return make_error("object_id not found", "not_found");
    if (doc::count_cid_users(entry->doc, obj->cid) > 1u && !args.flag("allow_shared_group_edit", false)) {
        if (args.flag("isolate_instance", false)) doc::make_object_unique(entry->doc, obj->id);
        else return make_error("Shared cid instance", "cid_shared");
    }
    auto* grp = doc::find_group_by_cid(entry->doc, obj->cid);
    if (!grp) return make_error("group not found");

    uint32_t op_id = args.u32("op_id", 0u);
    doc::CsgOpNode* op = (op_id > 0u) ? doc::find_op_recursive(grp->ops, op_id) : nullptr;
    if (!op) {
        op_id = doc::add_op_to_group(entry->doc, *grp, "gear", args.str("mode"));
        op = doc::find_op_recursive(grp->ops, op_id);
    }
    if (!op) return make_error("Failed to create gear op");
    op->type = "gear";
    if (!apply_op_transform_fields(entry->doc, *obj, *grp, 0u, op->id, op->transform, args, err)) return make_error(err);
    if (!apply_modifiers_to_op(*op, args, entry->doc.z_up_coords, err)) return make_error(err);

    const JsonValue& gj = args.get("gear") ? *args.get("gear") : args;
    auto& g = op->gear;
    if (gj.contains("teeth")) g.teeth = static_cast<uint8_t>(std::clamp(gj.u32("teeth", 16u), 5u, 72u));
    if (gj.contains("kind")) {
        const std::string k = lower_ascii(gj.str("kind"));
        if (k == "herringbone") g.kind = doc::GearKind::Herringbone;
        else if (k == "internal" || k == "internal_ring") g.kind = doc::GearKind::InternalRing;
        else if (k == "rack") g.kind = doc::GearKind::Rack;
        else g.kind = doc::GearKind::SpurHelical;
    }
    if (gj.contains("profile")) {
        const std::string p = lower_ascii(gj.str("profile"));
        if (p == "trapezoid") g.profile = doc::GearProfile::Trapezoid;
        else g.profile = doc::GearProfile::Involute;
    }
    if (gj.contains("pitch_radius_mm")) g.pitch_radius_mm = std::max(1.0f, gj.flt("pitch_radius_mm"));
    if (gj.contains("tooth_height_mm")) g.tooth_height_mm = std::max(0.2f, gj.flt("tooth_height_mm"));
    if (gj.contains("pressure_angle_deg")) g.pressure_angle_deg = std::clamp(gj.flt("pressure_angle_deg"), 10.0f, 35.0f);
    if (gj.contains("bevel_mm")) g.bevel_mm = std::max(0.0f, gj.flt("bevel_mm"));
    if (gj.contains("helix_angle_deg")) g.helix_angle_deg = std::clamp(gj.flt("helix_angle_deg"), -45.0f, 45.0f);
    if (gj.contains("bore_radius_mm")) g.bore_radius_mm = std::max(0.0f, gj.flt("bore_radius_mm"));
    if (gj.contains("tooth_round_norm")) g.tooth_round_norm = std::clamp(gj.flt("tooth_round_norm"), 0.0f, 0.9f);
    if (gj.contains("add_ratio")) g.add_ratio = std::clamp(gj.flt("add_ratio"), 0.1f, 0.9f);
    if (gj.contains("thickness_mm")) g.thickness_mm = std::max(0.4f, gj.flt("thickness_mm"));
    if (gj.contains("has_hub")) g.has_hub = gj.flag("has_hub");
    if (gj.contains("hub_radius_mm")) g.hub_radius_mm = gj.flt("hub_radius_mm");
    if (gj.contains("hub_thickness_mm")) g.hub_thickness_mm = gj.flt("hub_thickness_mm");
    if (gj.contains("keyway_width_mm")) g.keyway_width_mm = gj.flt("keyway_width_mm");
    if (gj.contains("keyway_depth_mm")) g.keyway_depth_mm = gj.flt("keyway_depth_mm");
    if (gj.contains("has_web_recess")) g.has_web_recess = gj.flag("has_web_recess");
    if (gj.contains("web_inner_r_mm")) g.web_inner_r_mm = gj.flt("web_inner_r_mm");
    if (gj.contains("web_outer_r_mm")) g.web_outer_r_mm = gj.flt("web_outer_r_mm");
    if (gj.contains("web_depth_mm")) g.web_depth_mm = gj.flt("web_depth_mm");
    if (gj.contains("lighten_holes")) g.lighten_holes = std::clamp(gj.u32("lighten_holes"), 0u, 24u);
    if (gj.contains("lighten_hole_r_mm")) g.lighten_hole_r_mm = gj.flt("lighten_hole_r_mm");
    if (gj.contains("hub_material")) g.hub_material = static_cast<int32_t>(gj.i64("hub_material", -1));

    // Sync transform.s tightly around gear radius & half-thickness for compiler/bounds
    const float outer_r = g.pitch_radius_mm + g.tooth_height_mm + 1.0f;
    const float half_h = std::max(0.5f * g.thickness_mm, 0.5f * g.hub_thickness_mm) + 0.5f;
    op->transform.s = {outer_r, outer_r, half_h};

    if (!commit_and_save_doc(*entry, "Set Parametric Gear", args.flag("save", true), err)) return make_error(err, "save_error");

    JsonValue out = JsonValue::object();
    out.set("ok", JsonValue::boolean(true));
    out.set("object_id", JsonValue::integer(obj->id));
    out.set("op_id", JsonValue::integer(op->id));
    out.set("outer_radius_mm", JsonValue::number(outer_r));
    return out;
}

JsonValue AgentSession::cmd_tube_edit(const JsonValue& args) {
    OpenDocEntry* entry = nullptr;
    std::string err;
    if (!get_or_load_doc(args.str("path"), entry, err)) return make_error(err, "not_found");
    auto& doc = entry->doc;
    auto* obj = doc::find_object(doc, args.u32("object_id"));
    if (!obj) return make_error("object_id not found", "not_found");
    if (doc::count_cid_users(doc, obj->cid) > 1u && !args.flag("allow_shared_group_edit", false)) {
        if (args.flag("isolate_instance", false)) doc::make_object_unique(doc, obj->id);
        else return make_error("Shared cid instance", "cid_shared");
    }
    auto* grp = doc::find_group_by_cid(doc, obj->cid);
    if (!grp) return make_error("group not found");

    const std::string ptype = lower_ascii(args.str("primitive", "tube"));
    uint32_t op_id = args.u32("op_id", 0u);
    doc::CsgOpNode* op = (op_id > 0u) ? doc::find_op_recursive(grp->ops, op_id) : nullptr;
    if (!op) {
        op_id = doc::add_op_to_group(doc, *grp, (ptype == "pipe") ? "pipe" : "tube", args.str("mode"));
        op = doc::find_op_recursive(grp->ops, op_id);
    }
    if (!op) return make_error("Failed to create tube op");

    if (args.contains("preset_id")) doc::apply_tube_preset(*op, args.int_val("preset_id"));
    if (args.contains("section_preset_id")) doc::apply_tube_section_preset(*op, args.int_val("section_preset_id"));
    if (args.contains("segment_preset_id")) doc::apply_tube_segment_preset(*op, args.int_val("segment_preset_id"));

    if (!apply_op_transform_fields(doc, *obj, *grp, 0u, op->id, op->transform, args, err)) return make_error(err);
    if (!apply_modifiers_to_op(*op, args, doc.z_up_coords, err)) return make_error(err);

    if (args.contains("curve_mode")) {
        const std::string cm = lower_ascii(args.str("curve_mode"));
        if (cm == "pipepath" || cm == "pipe") op->curve_mode = doc::CurveInterpMode::PipePath;
        else if (cm == "catmullrom" || cm == "catmull") op->curve_mode = doc::CurveInterpMode::CatmullRom;
        else if (cm == "polyline") op->curve_mode = doc::CurveInterpMode::Polyline;
        else op->curve_mode = doc::CurveInterpMode::BezierCubic;
    }
    op->curve_is_3d = args.flag("curve_is_3d", true);
    if (args.contains("closed")) { op->closed = args.flag("closed"); op->has_closed = true; }
    if (args.contains("pipe_fillet_mm")) op->pipe_fillet_mm = std::max(0.2f, args.flt("pipe_fillet_mm"));
    if (args.contains("size_mode")) {
        const std::string sm = lower_ascii(args.str("size_mode"));
        if (sm == "uniform") op->tube_size_mode = doc::TubeSizeMode::Uniform;
        else if (sm == "lineartaper" || sm == "linear_taper" || sm == "taper") op->tube_size_mode = doc::TubeSizeMode::LinearTaper;
        else op->tube_size_mode = doc::TubeSizeMode::Variable;
    }

    const std::string pt_space = lower_ascii(args.str("coord_space", "world_yup"));
    auto convert_pt_to_op_local = [&](const std::array<float, 3>& pt_in, std::array<float, 3>& out_loc) -> bool {
        if (pt_space == "op_local") { out_loc = pt_in; return true; }
        const std::array<float, 3> pw = (pt_space == "world_yup") ? pt_in : doc_to_yup_pos(pt_in, doc.z_up_coords);
        return world_yup_point_to_op_local(doc, *obj, *grp, op->id, pw, out_loc);
    };

    if (const auto* pj = args.get("points"); pj && pj->is_array() && !pj->arr.empty()) {
        op->curve_points.clear();
        for (const auto& item : pj->arr) {
            doc::CurvePointNode cp{};
            std::array<float, 3> p_in{0, 0, 0};
            if (const auto* pv = item.get("pos_yup") ? item.get("pos_yup") : item.get("pos")) {
                pv->read_vec3(p_in);
            }
            if (!convert_pt_to_op_local(p_in, cp.pos)) return make_error("Failed transforming curve point into op space");
            cp.radius_mm = std::max(0.15f, item.flt("radius_mm", args.flt("default_radius_mm", 3.0f)));
            cp.smooth_corner = item.flag("smooth_corner", true);
            if (const auto* hi = item.get("handle_in"); hi && hi->read_vec3(cp.handle_in)) {
                cp.has_handles = true;
                if (pt_space != "op_local") {
                    std::array<float, 3> h0{}, hp{};
                    convert_pt_to_op_local(p_in, h0);
                    convert_pt_to_op_local({p_in[0] + cp.handle_in[0], p_in[1] + cp.handle_in[1], p_in[2] + cp.handle_in[2]}, hp);
                    cp.handle_in = {hp[0] - h0[0], hp[1] - h0[1], hp[2] - h0[2]};
                }
            }
            if (const auto* ho = item.get("handle_out"); ho && ho->read_vec3(cp.handle_out)) {
                cp.has_handles = true;
                if (pt_space != "op_local") {
                    std::array<float, 3> h0{}, hp{};
                    convert_pt_to_op_local(p_in, h0);
                    convert_pt_to_op_local({p_in[0] + cp.handle_out[0], p_in[1] + cp.handle_out[1], p_in[2] + cp.handle_out[2]}, hp);
                    cp.handle_out = {hp[0] - h0[0], hp[1] - h0[1], hp[2] - h0[2]};
                }
            }
            op->curve_points.push_back(cp);
        }
        // Automatically preserve 3D extent if points span multiple axes
        op->curve_is_3d = args.flag("curve_is_3d", true);
    }

    // Optional automatic SDF surface endpoint snapping ("anchor_start" / "anchor_end")
    auto anchor_endpoint = [&](const JsonValue* aj, bool is_start) {
        if (!aj || !aj->is_object() || op->curve_points.size() < 2u) return;
        SceneEvalContext eval_ctx;
        eval_ctx.build(doc);
        SurfaceProbeQuery pq{};
        pq.kind = SurfaceProbeQuery::Kind::ClosestPoint;
        if (!aj->get("hint_world_yup") || !aj->get("hint_world_yup")->read_vec3(pq.point_yup)) return;
        pq.exclude_op_id = op->id;
        const uint32_t target_obj_id = aj->u32("target_object_id", 0u);
        if (target_obj_id != 0u) {
            for (const auto& cand_obj : doc.objects) {
                if (cand_obj.id != target_obj_id) pq.exclude_object_ids.push_back(cand_obj.id);
            }
        }
        const auto hit = eval_ctx.probe(pq);
        if (!hit.hit) return;
        const float embed = aj->flt("embed_mm", 1.0f);
        const std::array<float, 3> snapped_yup{
            hit.point_yup[0] - hit.normal_yup[0] * embed,
            hit.point_yup[1] - hit.normal_yup[1] * embed,
            hit.point_yup[2] - hit.normal_yup[2] * embed};
        std::array<float, 3> snapped_loc{};
        if (world_yup_point_to_op_local(doc, *obj, *grp, op->id, snapped_yup, snapped_loc)) {
            if (is_start) op->curve_points.front().pos = snapped_loc;
            else op->curve_points.back().pos = snapped_loc;
        }
        if (aj->contains("auto_fitting_kind")) {
            doc::TubeFittingSpec tf{};
            const std::string fk = lower_ascii(aj->str("auto_fitting_kind"));
            if (fk == "flange") tf.kind = doc::TubeFittingKind::Flange;
            else if (fk == "hexnut" || fk == "hex_nut") tf.kind = doc::TubeFittingKind::HexNut;
            else if (fk == "ferrulesleeve" || fk == "ferrule") tf.kind = doc::TubeFittingKind::FerruleSleeve;
            else if (fk == "thimbleeye" || fk == "thimble_eye") tf.kind = doc::TubeFittingKind::ThimbleEye;
            else if (fk == "turnbuckle") tf.kind = doc::TubeFittingKind::Turnbuckle;
            else tf.kind = doc::TubeFittingKind::Collar;
            tf.u = is_start ? 0.0f : 1.0f;
            tf.width_mm = aj->flt("width_mm", 6.0f);
            tf.radius_add_mm = aj->flt("radius_add_mm", 2.5f);
            tf.chamfer_mm = aj->flt("chamfer_mm", 0.6f);
            tf.material_override = static_cast<int32_t>(aj->i64("fitting_material", -1));
            op->tube_fittings.push_back(tf);
        }
    };
    anchor_endpoint(args.get("anchor_start"), true);
    anchor_endpoint(args.get("anchor_end"), false);

    if (const auto* sec = args.get("section"); sec && sec->is_object()) {
        const std::string k = lower_ascii(sec->str("kind", "circle"));
        if (k == "ellipse") op->tube_section = doc::TubeSectionKind::Ellipse;
        else if (k == "rhombus") op->tube_section = doc::TubeSectionKind::Rhombus;
        else if (k == "ngon") op->tube_section = doc::TubeSectionKind::NGon;
        else if (k == "custom2d") op->tube_section = doc::TubeSectionKind::Custom2D;
        else op->tube_section = doc::TubeSectionKind::Circle;
        if (sec->contains("aspect")) op->tube_section_aspect = sec->flt("aspect", 1.0f);
        if (sec->contains("sides")) op->tube_section_sides = static_cast<uint8_t>(std::clamp(sec->u32("sides", 6u), 3u, 16u));
        if (sec->contains("round")) op->tube_section_round = std::clamp(sec->flt("round", 0.15f), 0.0f, 0.9f);
        if (sec->contains("wall_mm")) op->tube_section_wall_mm = std::max(0.0f, sec->flt("wall_mm", 0.0f));
    }

    if (args.contains("struct_mode")) {
        const std::string sm = lower_ascii(args.str("struct_mode"));
        if (sm == "coilspring" || sm == "coil_spring" || sm == "spring") op->tube_struct_mode = doc::TubeStructMode::CoilSpring;
        else if (sm == "wirebundle" || sm == "wire_bundle" || sm == "cable" || sm == "rope") op->tube_struct_mode = doc::TubeStructMode::WireBundle;
        else op->tube_struct_mode = doc::TubeStructMode::Solid;
    }
    if (const auto* coil = args.get("coil"); coil && coil->is_object()) {
        op->tube_struct_mode = doc::TubeStructMode::CoilSpring;
        if (coil->contains("pitch_mm")) op->tube_coil_pitch_mm = std::max(0.5f, coil->flt("pitch_mm"));
        if (coil->contains("wire_r_mm")) op->tube_coil_wire_r_mm = std::max(0.2f, coil->flt("wire_r_mm"));
        if (coil->contains("flat_ends")) op->tube_coil_flat_ends = coil->flag("flat_ends");
    }
    if (const auto* bnd = args.get("bundle"); bnd && bnd->is_object()) {
        op->tube_struct_mode = doc::TubeStructMode::WireBundle;
        if (bnd->contains("count")) op->tube_bundle_count = static_cast<uint8_t>(std::clamp(bnd->u32("count", 7u), 2u, 19u));
        if (bnd->contains("layout")) op->tube_bundle_layout = static_cast<uint8_t>(std::min(bnd->u32("layout", 1u), 3u));
        if (bnd->contains("twist_mm")) op->tube_bundle_twist_mm = bnd->flt("twist_mm", 60.0f);
        if (bnd->contains("gap_mm")) op->tube_bundle_gap_mm = bnd->flt("gap_mm", 0.35f);
        if (bnd->contains("sub_twist_mm")) op->tube_bundle_sub_twist_mm = bnd->flt("sub_twist_mm", -22.0f);
        if (bnd->contains("sub_gap_mm")) op->tube_bundle_sub_gap_mm = bnd->flt("sub_gap_mm", 0.12f);
    }
    if (const auto* cor = args.get("corrugation"); cor && cor->is_object()) {
        op->tube_corrugation.enabled = cor->flag("enabled", true);
        if (cor->contains("style")) op->tube_corrugation.style = static_cast<doc::TubeRibStyle>(std::min(cor->u32("style", 0u), 3u));
        if (cor->contains("period_mm")) op->tube_corrugation.period_mm = cor->flt("period_mm", 4.0f);
        if (cor->contains("amp_mm")) op->tube_corrugation.amp_mm = cor->flt("amp_mm", 1.2f);
        else if (cor->contains("amplitude_mm")) op->tube_corrugation.amp_mm = cor->flt("amplitude_mm", 1.2f);
        if (cor->contains("crest_duty")) op->tube_corrugation.crest_duty = cor->flt("crest_duty", 0.45f);
        else if (cor->contains("duty_cycle")) op->tube_corrugation.crest_duty = cor->flt("duty_cycle", 0.45f);
        if (cor->contains("smooth_joints")) op->tube_corrugation.smooth_joints = cor->flag("smooth_joints", true);
        if (cor->contains("phase_rad")) op->tube_corrugation.phase_rad = cor->flt("phase_rad", 0.0f);
    }
    if (args.contains("pipe_auto_joints")) op->pipe_auto_joints = args.flag("pipe_auto_joints");
    if (args.contains("pipe_joint_kind")) {
        const std::string jk = lower_ascii(args.str("pipe_joint_kind"));
        if (jk == "socketbell" || jk == "socket_bell") op->pipe_joint_kind = doc::PipeJointKind::SocketBell;
        else if (jk == "couplingcollar" || jk == "collar") op->pipe_joint_kind = doc::PipeJointKind::CouplingCollar;
        else if (jk == "elbowfitting" || jk == "elbow") op->pipe_joint_kind = doc::PipeJointKind::ElbowFitting;
        else if (jk == "unionhexnut" || jk == "hexnut") op->pipe_joint_kind = doc::PipeJointKind::UnionHexNut;
        else if (jk == "flangebolted" || jk == "flange") op->pipe_joint_kind = doc::PipeJointKind::FlangeBolted;
        else if (jk == "teestub" || jk == "tee") op->pipe_joint_kind = doc::PipeJointKind::TeeStub;
        else op->pipe_joint_kind = doc::PipeJointKind::None;
    }
    if (args.contains("pipe_joint_scale")) op->pipe_joint_scale = args.flt("pipe_joint_scale", 1.28f);
    if (args.contains("pipe_joint_material")) op->pipe_joint_material = static_cast<int32_t>(args.i64("pipe_joint_material", -1));
    if (const auto* caps = args.get("caps"); caps && caps->is_object()) {
        if (caps->contains("start")) op->tube_cap_start = static_cast<uint8_t>(caps->str("start") == "flat" ? 1u : caps->u32("start"));
        if (caps->contains("end")) op->tube_cap_end = static_cast<uint8_t>(caps->str("end") == "flat" ? 1u : caps->u32("end"));
    }
    if (const auto* fj = args.get("fittings"); fj && fj->is_array()) {
        if (args.flag("replace_fittings", false)) op->tube_fittings.clear();
        for (const auto& f : fj->arr) {
            doc::TubeFittingSpec tf{};
            const std::string fk = lower_ascii(f.str("kind", "collar"));
            if (fk == "flange") tf.kind = doc::TubeFittingKind::Flange;
            else if (fk == "hexnut" || fk == "hex_nut") tf.kind = doc::TubeFittingKind::HexNut;
            else if (fk == "ferrulesleeve" || fk == "ferrule") tf.kind = doc::TubeFittingKind::FerruleSleeve;
            else if (fk == "thimbleeye" || fk == "thimble_eye") tf.kind = doc::TubeFittingKind::ThimbleEye;
            else if (fk == "turnbuckle") tf.kind = doc::TubeFittingKind::Turnbuckle;
            else tf.kind = doc::TubeFittingKind::Collar;
            tf.u = std::clamp(f.flt("u", f.flt("u_pos", 0.5f)), 0.0f, 1.0f);
            tf.width_mm = f.flt("width_mm", f.flt("length_mm", 6.0f));
            tf.radius_add_mm = f.flt("radius_add_mm", 2.5f);
            tf.chamfer_mm = f.flt("chamfer_mm", 0.6f);
            tf.material_override = static_cast<int32_t>(f.i64("material_override", -1));
            op->tube_fittings.push_back(tf);
        }
    }

    if (!commit_and_save_doc(*entry, "Edit Tube/Pipe", args.flag("save", true), err)) return make_error(err, "save_error");

    JsonValue out = JsonValue::object();
    out.set("ok", JsonValue::boolean(true));
    out.set("object_id", JsonValue::integer(obj->id));
    out.set("op_id", JsonValue::integer(op->id));
    out.set("point_count", JsonValue::integer(static_cast<int64_t>(op->curve_points.size())));
    out.set("fitting_count", JsonValue::integer(static_cast<int64_t>(op->tube_fittings.size())));
    out.set("curve_is_3d", JsonValue::boolean(op->curve_is_3d));
    return out;
}

JsonValue AgentSession::cmd_material_set(const JsonValue& args) {
    OpenDocEntry* entry = nullptr;
    std::string err;
    if (!get_or_load_doc(args.str("path"), entry, err)) return make_error(err, "not_found");
    auto& doc = entry->doc;
    if (doc.materials.empty()) doc.materials.resize(1);

    int slot = args.contains("slot") ? args.int_val("slot", 0) : -1;
    if (slot < 0) {
        slot = static_cast<int>(doc.materials.size());
        doc.materials.push_back(doc::MaterialDef{});
    } else if (slot >= static_cast<int>(doc.materials.size())) {
        if (slot > 63) return make_error("Material slot exceeds 63", "invalid_args");
        doc.materials.resize(static_cast<size_t>(slot + 1));
    }
    doc::MaterialDef& m = doc.materials[static_cast<size_t>(slot)];

    if (args.contains("preset")) {
        struct Pre { const char* name; uint32_t sh; uint32_t pr; uint32_t fl; float r; float me; float em; float ior; float cw; float cr; float sss; float ps; float pst; float pd; float b; float w; float cav; float sr; float pw; float ao; std::array<float,3> a; std::array<float,3> s; std::array<float,3> t; };
        static constexpr Pre kPre[12]{
            {"Plastic",0,0,1,0.38f,0,0,1.48f,0,0.08f,2,0.2f,0.3f,3,0.1f,0,0,0.15f,0,0,{0.78f,0.78f,0.78f},{0.18f,0.2f,0.24f},{0.9f,0.95f,0.98f}},
            {"CarPaint",1,0,1,0.24f,0.35f,0,1.52f,0.95f,0.04f,2,0.2f,0.3f,3,0.1f,0,0,0.1f,0,0,{0.82f,0.14f,0.14f},{0.1f,0.12f,0.16f},{0.96f,0.98f,1}},
            {"Chrome",0,0,33,0.02f,1,0,2.2f,0,0.02f,2,0.2f,0,3,0,0,0,0,0,1,{0.93f,0.95f,0.98f},{0.5f,0.52f,0.55f},{0.96f,0.98f,1}},
            {"Gold",0,0,33,0.14f,1,0,2.1f,0,0.05f,2,0.2f,0,3,0,0,0,0,0,1,{0.96f,0.76f,0.32f},{0.42f,0.28f,0.08f},{1,0.88f,0.55f}},
            {"Brushed",4,3,41,0.24f,0.95f,0,1.9f,0.85f,0.06f,2,1.4f,0.25f,3.5f,0.14f,0,0,0.12f,0.05f,0.85f,{0.74f,0.77f,0.81f},{0.52f,0.55f,0.6f},{0.88f,0.92f,0.96f}},
            {"Glass",2,0,1,0.03f,0,0,1.52f,0,0.06f,2,0.2f,0,3,0,0,0,0,0,0,{0.82f,0.96f,0.99f},{0.4f,0.6f,0.7f},{0.72f,0.94f,0.99f}},
            {"Wax/SSS",3,0,1,0.38f,0,0,1.42f,0,0.08f,4.8f,0.2f,0,3,0,0,0.25f,0,0,0,{0.56f,0.92f,0.72f},{0.25f,0.55f,0.38f},{0.98f,0.52f,0.42f}},
            {"Neon",5,0,1,0.15f,0,2.8f,1.45f,0,0.05f,2,0.2f,0,3,0,0,0,0,0,0,{0.2f,0.88f,1},{0.05f,0.3f,0.4f},{0.45f,0.95f,1}},
            {"Velvet",6,0,1,0.84f,0,0,1.38f,0,0.12f,2,0.2f,0,3,0,0,0.35f,0,0,0,{0.42f,0.22f,0.52f},{0.22f,0.12f,0.3f},{0.92f,0.72f,1}},
            {"Toon",7,0,1,0.5f,0,0,1.45f,0,0.08f,2,0.2f,0,3,0,0,0.2f,0,0,0,{0.92f,0.65f,0.3f},{0.3f,0.22f,0.12f},{0.98f,0.98f,1}},
            {"WearMtl",0,1,47,0.32f,0.78f,0,1.65f,0,0.08f,2,0.28f,0.42f,4,0.22f,0.78f,0.6f,0.22f,0.35f,0.85f,{0.26f,0.34f,0.28f},{0.15f,0.19f,0.16f},{0.88f,0.9f,0.94f}},
            {"Carbon",0,2,57,0.22f,0.25f,0,1.55f,0.5f,0.05f,2,0.85f,0.85f,3,0.26f,0.15f,0.3f,0.2f,0,1,{0.16f,0.17f,0.19f},{0.07f,0.08f,0.1f},{0.82f,0.86f,0.92f}},
        };
        int pidx = -1;
        const auto* pv = args.get("preset");
        if (pv->is_number()) pidx = std::clamp(pv->as_int(), 0, 11);
        else {
            const std::string pn = lower_ascii(pv->as_string());
            for (int k = 0; k < 12; ++k) if (lower_ascii(kPre[k].name) == pn) pidx = k;
        }
        if (pidx >= 0) {
            const auto& p = kPre[pidx];
            m.name = p.name; m.shader_type = p.sh; m.proc_mode = p.pr; m.flags = p.fl;
            m.rough = p.r; m.metal = p.me; m.emit = p.em; m.ior = p.ior;
            m.coat_weight = p.cw; m.coat_rough = p.cr; m.sss_radius = p.sss;
            m.proc_scale = p.ps; m.proc_strength = p.pst; m.proc_detail = p.pd;
            m.bump_strength = p.b; m.edge_wear = p.w; m.cavity_strength = p.cav;
            m.sec_rough_delta = p.sr; m.proc_warp = p.pw; m.albedo_override = p.ao;
            m.albedo_rgb = p.a; m.secondary_rgb = p.s; m.tint_rgb = p.t;
        }
    }

    const JsonValue& pr = args.get("params") ? *args.get("params") : args;
    if (pr.contains("name")) m.name = pr.str("name");
    if (pr.contains("shader_type")) m.shader_type = pr.u32("shader_type");
    if (pr.contains("proc_mode")) m.proc_mode = pr.u32("proc_mode");
    if (pr.contains("flags")) m.flags = pr.u32("flags");
    if (pr.contains("rough")) m.rough = pr.flt("rough");
    if (pr.contains("metal")) m.metal = pr.flt("metal");
    if (pr.contains("emit")) m.emit = pr.flt("emit");
    if (pr.contains("ior")) m.ior = pr.flt("ior");
    if (pr.contains("coat_weight")) m.coat_weight = pr.flt("coat_weight");
    if (pr.contains("coat_rough")) m.coat_rough = pr.flt("coat_rough");
    if (pr.contains("sss_radius")) m.sss_radius = pr.flt("sss_radius");
    if (pr.contains("proc_scale")) m.proc_scale = pr.flt("proc_scale");
    if (pr.contains("proc_strength")) m.proc_strength = pr.flt("proc_strength");
    if (pr.contains("proc_detail")) m.proc_detail = pr.flt("proc_detail");
    if (pr.contains("bump_strength")) m.bump_strength = pr.flt("bump_strength");
    if (pr.contains("edge_wear")) m.edge_wear = pr.flt("edge_wear");
    if (pr.contains("cavity_strength")) m.cavity_strength = pr.flt("cavity_strength");
    if (pr.contains("sec_rough_delta")) m.sec_rough_delta = pr.flt("sec_rough_delta");
    if (pr.contains("spec_tint")) m.spec_tint = pr.flt("spec_tint");
    if (pr.contains("proc_warp")) m.proc_warp = pr.flt("proc_warp");
    if (pr.contains("albedo_override")) m.albedo_override = pr.flt("albedo_override");
    if (const auto* v = pr.get("albedo_rgb"); v && v->read_vec3(m.albedo_rgb)) { m.albedo_override = pr.flt("albedo_override", 1.0f); m.flags |= 32u; }
    if (const auto* v = pr.get("secondary_rgb"); v && v->read_vec3(m.secondary_rgb)) { m.flags |= 16u; }
    if (const auto* v = pr.get("tint_rgb"); v) v->read_vec3(m.tint_rgb);
    if (const auto* v = pr.get("proc_offset"); v) v->read_vec3(m.proc_offset);

    if (const auto* ao = args.get("assign_objects"); ao && ao->is_array()) {
        for (const auto& ov : ao->arr) {
            const uint32_t oid = ov.is_number() ? ov.as_u32() : ov.u32("object_id");
            if (auto* obj = doc::find_object(doc, oid)) {
                if (ov.is_object() && ov.flag("mid2", false)) obj->mid2 = static_cast<uint32_t>(slot);
                else obj->mid = static_cast<uint32_t>(slot);
            }
        }
    }
    if (const auto* ap = args.get("assign_ops"); ap && ap->is_array()) {
        for (const auto& item : ap->arr) {
            auto* obj = doc::find_object(doc, item.u32("object_id"));
            auto* grp = obj ? doc::find_group_by_cid(doc, obj->cid) : nullptr;
            auto* op = grp ? doc::find_op_recursive(grp->ops, item.u32("op_id")) : nullptr;
            if (!op) continue;
            set_or_replace_ef(op->extra_fields, "mtl", std::to_string(slot), false);
            if (item.contains("paint_cut")) { op->paint_cut = item.flag("paint_cut"); op->has_paint_cut = true; }
            if (const auto* c = item.get("rgb"); c && c->read_u8_rgb(op->rgb)) op->has_rgb = true;
        }
    }

    if (!commit_and_save_doc(*entry, "Material Set", args.flag("save", true), err)) return make_error(err, "save_error");

    JsonValue out = JsonValue::object();
    out.set("ok", JsonValue::boolean(true));
    out.set("slot", JsonValue::integer(slot));
    out.set("name", JsonValue::string(m.name));
    out.set("material_count", JsonValue::integer(static_cast<int64_t>(doc.materials.size())));
    return out;
}

} // namespace sdf_studio::agent
