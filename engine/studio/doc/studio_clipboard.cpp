#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "studio_clipboard.h"
#include "mcsg_codec.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace sdf_studio::doc {

namespace {

constexpr std::string_view kClipMagic = "SDFSTUDIO_CLIP_V1|";

bool insert_op_after_recursive(std::vector<CsgOpNode>& ops, uint32_t after_op_id, const CsgOpNode& new_op) {
    if (after_op_id == 0u) return false;
    for (size_t i = 0; i < ops.size(); ++i) {
        if (ops[i].id == after_op_id) {
            ops.insert(ops.begin() + static_cast<ptrdiff_t>(i + 1u), new_op);
            return true;
        }
        if (insert_op_after_recursive(ops[i].children, after_op_id, new_op)) {
            return true;
        }
    }
    return false;
}

std::array<double, 9> mat3_from_trs(const TransformTrs& tr) noexcept {
    return {
        static_cast<double>(tr.r[0]), static_cast<double>(tr.r[1]), static_cast<double>(tr.r[2]),
        static_cast<double>(tr.r[3]), static_cast<double>(tr.r[4]), static_cast<double>(tr.r[5]),
        static_cast<double>(tr.r[6]), static_cast<double>(tr.r[7]), static_cast<double>(tr.r[8]),
    };
}

std::array<double, 3> mat3_mul_vec(const std::array<double, 9>& c, const std::array<double, 3>& v) noexcept {
    // r[0..2] = col0, r[3..5] = col1, r[6..8] = col2
    return {
        c[0] * v[0] + c[3] * v[1] + c[6] * v[2],
        c[1] * v[0] + c[4] * v[1] + c[7] * v[2],
        c[2] * v[0] + c[5] * v[1] + c[8] * v[2],
    };
}

std::array<double, 9> mat3_mul(const std::array<double, 9>& a, const std::array<double, 9>& b) noexcept {
    std::array<double, 9> out{};
    for (int col = 0; col < 3; ++col) {
        const std::array<double, 3> bv{b[col * 3 + 0], b[col * 3 + 1], b[col * 3 + 2]};
        const auto rv = mat3_mul_vec(a, bv);
        out[col * 3 + 0] = rv[0];
        out[col * 3 + 1] = rv[1];
        out[col * 3 + 2] = rv[2];
    }
    return out;
}

bool mat3_inverse(const std::array<double, 9>& m, std::array<double, 9>& out) noexcept {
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
    const double inv_det = 1.0 / det;
    out = {
        c00 * inv_det, c10 * inv_det, c20 * inv_det,
        c01 * inv_det, c11 * inv_det, c21 * inv_det,
        c02 * inv_det, c12 * inv_det, c22 * inv_det,
    };
    return true;
}

bool transforms_equal(const TransformTrs& a, const TransformTrs& b) noexcept {
    for (int i = 0; i < 3; ++i) {
        if (std::abs(a.t[i] - b.t[i]) > 1e-4f) return false;
        if (std::abs(a.s[i] - b.s[i]) > 1e-4f) return false;
    }
    for (int i = 0; i < 9; ++i) {
        if (std::abs(a.r[i] - b.r[i]) > 1e-4f) return false;
    }
    return true;
}

std::string strip_copy_suffix(std::string s) {
    while (s.size() > 5u && s.compare(s.size() - 5u, 5u, " Copy") == 0) {
        s.resize(s.size() - 5u);
    }
    while (s.size() > 5u && s.compare(s.size() - 5u, 5u, " Inst") == 0) {
        s.resize(s.size() - 5u);
    }
    return s;
}

void shift_op_tree_x(CsgOpNode& op, float dx) noexcept {
    op.transform.t[0] += dx;
    for (auto& ch : op.children) {
        shift_op_tree_x(ch, dx);
    }
}

void add_copy_suffix(CsgOpNode& op) {
    if (!op.name.empty() && op.name.find("_copy") == std::string::npos) {
        op.name += "_copy";
    }
}

TransformTrs effective_object_transform(const ObjectNode& obj) noexcept {
    TransformTrs tr = obj.transform;
    if (!obj.has_s) {
        tr.s = {1.0f, 1.0f, 1.0f};
    }
    return tr;
}

} // namespace

std::array<float, 16> transform_trs_to_mat4(const TransformTrs& tr) noexcept {
    std::array<float, 16> m{};
    m[0] = tr.r[0] * tr.s[0];
    m[1] = tr.r[1] * tr.s[0];
    m[2] = tr.r[2] * tr.s[0];
    m[3] = 0.0f;
    m[4] = tr.r[3] * tr.s[1];
    m[5] = tr.r[4] * tr.s[1];
    m[6] = tr.r[5] * tr.s[1];
    m[7] = 0.0f;
    m[8] = tr.r[6] * tr.s[2];
    m[9] = tr.r[7] * tr.s[2];
    m[10] = tr.r[8] * tr.s[2];
    m[11] = 0.0f;
    m[12] = tr.t[0];
    m[13] = tr.t[1];
    m[14] = tr.t[2];
    m[15] = 1.0f;
    return m;
}

TransformTrs mat4_to_transform_trs(const std::array<float, 16>& m) noexcept {
    TransformTrs tr{};
    tr.t = {m[12], m[13], m[14]};
    for (int col = 0; col < 3; ++col) {
        const float cx = m[col * 4 + 0];
        const float cy = m[col * 4 + 1];
        const float cz = m[col * 4 + 2];
        const float len = std::sqrt(cx * cx + cy * cy + cz * cz);
        tr.s[col] = std::max(0.05f, len);
        if (len > 1e-6f) {
            tr.r[col * 3 + 0] = cx / len;
            tr.r[col * 3 + 1] = cy / len;
            tr.r[col * 3 + 2] = cz / len;
        }
    }
    return tr;
}

void remap_op_tree_transform(const TransformTrs& src_obj_tr,
                             const TransformTrs& dst_obj_tr,
                             CsgOpNode& op) noexcept {
    if (!transforms_equal(src_obj_tr, dst_obj_tr)) {
        const auto R_src = mat3_from_trs(src_obj_tr);
        const auto R_dst = mat3_from_trs(dst_obj_tr);
        std::array<double, 9> inv_R_dst{};
        if (mat3_inverse(R_dst, inv_R_dst)) {
            const double sx_src = static_cast<double>(src_obj_tr.s[0]);
            const double sy_src = static_cast<double>(src_obj_tr.s[1]);
            const double sz_src = static_cast<double>(src_obj_tr.s[2]);
            const double sx_dst = (std::abs(dst_obj_tr.s[0]) > 1e-4f) ? static_cast<double>(dst_obj_tr.s[0]) : 1.0;
            const double sy_dst = (std::abs(dst_obj_tr.s[1]) > 1e-4f) ? static_cast<double>(dst_obj_tr.s[1]) : 1.0;
            const double sz_dst = (std::abs(dst_obj_tr.s[2]) > 1e-4f) ? static_cast<double>(dst_obj_tr.s[2]) : 1.0;

            const std::array<double, 3> scaled_t_src{
                sx_src * static_cast<double>(op.transform.t[0]),
                sy_src * static_cast<double>(op.transform.t[1]),
                sz_src * static_cast<double>(op.transform.t[2]),
            };
            const auto off_src = mat3_mul_vec(R_src, scaled_t_src);
            const std::array<double, 3> pos_doc{
                static_cast<double>(src_obj_tr.t[0]) + off_src[0],
                static_cast<double>(src_obj_tr.t[1]) + off_src[1],
                static_cast<double>(src_obj_tr.t[2]) + off_src[2],
            };
            const std::array<double, 3> delta_dst{
                pos_doc[0] - static_cast<double>(dst_obj_tr.t[0]),
                pos_doc[1] - static_cast<double>(dst_obj_tr.t[1]),
                pos_doc[2] - static_cast<double>(dst_obj_tr.t[2]),
            };
            const auto d_local = mat3_mul_vec(inv_R_dst, delta_dst);
            op.transform.t = {
                static_cast<float>(d_local[0] / sx_dst),
                static_cast<float>(d_local[1] / sy_dst),
                static_cast<float>(d_local[2] / sz_dst),
            };

            const auto R_op = mat3_from_trs(op.transform);
            const auto R_new = mat3_mul(inv_R_dst, mat3_mul(R_src, R_op));
            for (int k = 0; k < 9; ++k) {
                op.transform.r[k] = static_cast<float>(R_new[k]);
            }

            op.transform.s = {
                std::max(0.05f, static_cast<float>(static_cast<double>(op.transform.s[0]) * std::abs(sx_src / sx_dst))),
                std::max(0.05f, static_cast<float>(static_cast<double>(op.transform.s[1]) * std::abs(sy_src / sy_dst))),
                std::max(0.05f, static_cast<float>(static_cast<double>(op.transform.s[2]) * std::abs(sz_src / sz_dst))),
            };
        }
    }
    for (auto& ch : op.children) {
        remap_op_tree_transform(src_obj_tr, dst_obj_tr, ch);
    }
}

void StudioClipboard::clear() noexcept {
    payload_ = {};
    last_serialized_.clear();
}

bool StudioClipboard::copy_objects(const SceneDocument& doc, const std::vector<uint32_t>& object_ids, bool is_cut) {
    const std::vector<uint32_t> roots = filter_object_selection_roots(doc, object_ids);
    if (roots.empty()) return false;

    std::unordered_set<uint32_t> included_ids;
    for (uint32_t rid : roots) {
        const auto sub = collect_object_subtree_ids(doc, rid);
        included_ids.insert(sub.begin(), sub.end());
    }
    if (included_ids.empty()) return false;

    ClipboardPayload next{};
    next.kind = ClipboardPayload::Kind::Objects;
    next.was_cut = is_cut;
    next.paste_repeat_count = 0;

    std::unordered_set<uint32_t> added_cids;
    for (const auto& obj : doc.objects) {
        if (!included_ids.contains(obj.id)) continue;
        ObjectNode co = obj;
        if (co.parent_id != 0u && !included_ids.contains(co.parent_id)) {
            co.transform = effective_object_world_transform(doc, obj.id);
            co.has_t = co.has_r = co.has_s = true;
            co.parent_id = 0u;
        }
        if (!co.is_folder()) {
            const GroupDef* grp = find_group_by_cid(doc, co.cid);
            if (!grp) continue;
            if (added_cids.insert(co.cid).second) {
                next.referenced_groups.push_back(*grp);
            }
        } else {
            co.cid = 0u;
        }
        next.objects.push_back(std::move(co));
    }
    if (next.objects.empty()) return false;

    const ObjectNode* primary = find_object(doc, roots[0]);
    next.source_object_id = primary ? primary->id : next.objects[0].id;
    next.source_group_id = (primary && !primary->is_folder()) ? primary->cid : next.objects[0].cid;
    next.source_obj_transform = next.objects[0].transform;

    payload_ = std::move(next);
    last_serialized_ = serialize_payload(payload_);
    if (use_os_clipboard_) {
        write_os_clipboard_text(last_serialized_);
    }
    return true;
}

bool StudioClipboard::copy_object(const SceneDocument& doc, uint32_t object_id, bool is_cut) {
    return copy_objects(doc, {object_id}, is_cut);
}

bool StudioClipboard::copy_ops(const SceneDocument& doc, uint32_t object_id, const std::vector<uint32_t>& op_ids, bool is_cut) {
    const ObjectNode* obj = find_object(doc, object_id);
    if (!obj || obj->is_folder()) return false;
    const GroupDef* grp = find_group_by_cid(doc, obj->cid);
    if (!grp) return false;

    const std::vector<uint32_t> roots = filter_op_selection_roots(grp->ops, op_ids);
    if (roots.empty()) return false;

    ClipboardPayload next{};
    next.kind = ClipboardPayload::Kind::CsgOps;
    next.source_object_id = obj->id;
    next.source_group_id = obj->cid;
    next.source_obj_transform = effective_object_world_transform(doc, obj->id);
    for (uint32_t oid : roots) {
        if (const CsgOpNode* op = find_op_recursive(grp->ops, oid)) {
            next.ops.push_back(*op);
        }
    }
    if (next.ops.empty()) return false;
    next.was_cut = is_cut;
    next.paste_repeat_count = 0;

    payload_ = std::move(next);
    last_serialized_ = serialize_payload(payload_);
    if (use_os_clipboard_) {
        write_os_clipboard_text(last_serialized_);
    }
    return true;
}

bool StudioClipboard::copy_op(const SceneDocument& doc, uint32_t object_id, uint32_t op_id, bool is_cut) {
    return copy_ops(doc, object_id, {op_id}, is_cut);
}

std::string StudioClipboard::serialize_payload(const ClipboardPayload& p) {
    if (!p.valid()) return {};
    SceneDocument mini{};
    mini.z_up_coords = true;
    mini.next_node_id = 1u;

    std::ostringstream hdr;
    hdr << kClipMagic
        << (p.kind == ClipboardPayload::Kind::Objects ? "OBJECTS" : "OPS")
        << "|src_obj=" << p.source_object_id
        << "|src_cid=" << p.source_group_id
        << "|cut=" << (p.was_cut ? 1 : 0) << "\n";

    if (p.kind == ClipboardPayload::Kind::Objects) {
        mini.objects = p.objects;
        mini.groups = p.referenced_groups;
    } else {
        ObjectNode holder{};
        holder.id = mini.allocate_id();
        holder.cid = 0u;
        holder.name = "__clip_src_obj";
        holder.transform = p.source_obj_transform;
        holder.has_t = true;
        holder.has_r = true;
        holder.has_s = true;
        mini.objects.push_back(holder);

        GroupDef grp{};
        grp.id = mini.allocate_id();
        grp.cid = 0u;
        grp.name = "__clip_ops";
        grp.ops = p.ops;
        for (auto& op : grp.ops) {
            reallocate_op_ids(mini, op);
        }
        mini.groups.push_back(std::move(grp));
    }

    return hdr.str() + serialize_sdfdoc(mini);
}

bool StudioClipboard::deserialize_payload(std::string_view text, ClipboardPayload& out_payload, std::string* out_error) {
    out_payload = {};
    if (text.size() < kClipMagic.size() || text.substr(0, kClipMagic.size()) != kClipMagic) {
        if (out_error) *out_error = "Clipboard text does not have SDFSTUDIO_CLIP_V1 header";
        return false;
    }
    const size_t nl = text.find('\n');
    if (nl == std::string_view::npos) {
        if (out_error) *out_error = "Missing clipboard payload body";
        return false;
    }

    const std::string_view header = text.substr(kClipMagic.size(), nl - kClipMagic.size());
    const std::string_view body = text.substr(nl + 1u);

    ClipboardPayload parsed{};
    size_t pos = 0u;
    bool first_tok = true;
    while (pos <= header.size()) {
        const size_t bar = header.find('|', pos);
        const std::string_view tok = (bar == std::string_view::npos)
            ? header.substr(pos)
            : header.substr(pos, bar - pos);
        if (first_tok) {
            if (tok == "OBJECTS") parsed.kind = ClipboardPayload::Kind::Objects;
            else if (tok == "OPS") parsed.kind = ClipboardPayload::Kind::CsgOps;
            else {
                if (out_error) *out_error = "Unknown clipboard payload kind";
                return false;
            }
            first_tok = false;
        } else {
            if (tok.rfind("src_obj=", 0) == 0) {
                parsed.source_object_id = static_cast<uint32_t>(std::strtoul(std::string(tok.substr(8)).c_str(), nullptr, 10));
            } else if (tok.rfind("src_cid=", 0) == 0) {
                parsed.source_group_id = static_cast<uint32_t>(std::strtoul(std::string(tok.substr(8)).c_str(), nullptr, 10));
            } else if (tok.rfind("cut=", 0) == 0) {
                parsed.was_cut = (tok.substr(4) == "1");
            }
        }
        if (bar == std::string_view::npos) break;
        pos = bar + 1u;
    }

    const CodecResult cr = parse_mcsg_or_sdfdoc(body);
    if (!cr.ok) {
        if (out_error) *out_error = cr.error;
        return false;
    }

    if (parsed.kind == ClipboardPayload::Kind::Objects) {
        const bool all_folders = !cr.doc.objects.empty() && std::all_of(
            cr.doc.objects.begin(), cr.doc.objects.end(), [](const ObjectNode& o) { return o.is_folder(); });
        if (cr.doc.objects.empty() || (!all_folders && cr.doc.groups.empty())) {
            if (out_error) *out_error = "Clipboard Objects payload is empty";
            return false;
        }
        parsed.objects = cr.doc.objects;
        parsed.referenced_groups = cr.doc.groups;
        parsed.source_obj_transform = cr.doc.objects[0].transform;
    } else {
        if (cr.doc.groups.empty() || cr.doc.groups[0].ops.empty()) {
            if (out_error) *out_error = "Clipboard CsgOps payload is empty";
            return false;
        }
        parsed.ops = cr.doc.groups[0].ops;
        if (!cr.doc.objects.empty()) {
            parsed.source_obj_transform = cr.doc.objects[0].transform;
        }
    }

    out_payload = std::move(parsed);
    return out_payload.valid();
}

bool StudioClipboard::apply_payload_paste(ClipboardPayload& active,
                                          SceneDocument& doc,
                                          SelectionState& sel,
                                          bool as_instance,
                                          bool preserve_local,
                                          std::string* out_status) {
    if (!active.valid()) {
        if (out_status) *out_status = "Clipboard is empty";
        return false;
    }

    float shift_step = 0.0f;
    if (active.was_cut) {
        shift_step = 0.0f;
        active.was_cut = false;
        active.paste_repeat_count = 0u;
    } else {
        ++active.paste_repeat_count;
        shift_step = static_cast<float>(active.paste_repeat_count);
    }

    if (active.kind == ClipboardPayload::Kind::Objects) {
        std::unordered_map<uint32_t, uint32_t> obj_id_remap;
        obj_id_remap.reserve(active.objects.size());
        for (const auto& src_obj : active.objects) {
            obj_id_remap[src_obj.id] = doc.allocate_id();
        }
        std::unordered_map<uint32_t, const GroupDef*> src_grp_by_cid;
        for (const auto& rg : active.referenced_groups) {
            src_grp_by_cid[rg.cid] = &rg;
        }
        std::unordered_map<uint32_t, uint32_t> new_cid_map;
        std::vector<uint32_t> pasted_roots;
        std::vector<uint32_t> pasted_all;
        for (const auto& src_obj : active.objects) {
            ObjectNode copy = src_obj;
            copy.id = obj_id_remap[src_obj.id];
            const bool is_root = (src_obj.parent_id == 0u || !obj_id_remap.contains(src_obj.parent_id));
            copy.parent_id = is_root ? 0u : obj_id_remap[src_obj.parent_id];

            const std::string base_name = strip_copy_suffix(copy.name.empty() ? (copy.is_folder() ? "Folder" : "Object") : copy.name);
            if (copy.is_folder()) {
                copy.cid = 0u;
                if (is_root) copy.name = base_name + " Copy";
            } else if (as_instance) {
                const uint32_t target_cid = src_obj.cid;
                if (find_group_by_cid(doc, target_cid) != nullptr) {
                    copy.cid = target_cid;
                    copy.name = base_name + " Inst";
                } else {
                    auto it_mapped = new_cid_map.find(src_obj.cid);
                    if (it_mapped != new_cid_map.end()) {
                        copy.cid = it_mapped->second;
                        copy.name = base_name + " Inst";
                    } else {
                        const auto git = src_grp_by_cid.find(src_obj.cid);
                        const GroupDef* src_grp = (git != src_grp_by_cid.end())
                            ? git->second
                            : (!active.referenced_groups.empty() ? &active.referenced_groups[0] : nullptr);
                        if (!src_grp) return false;
                        GroupDef new_grp = *src_grp;
                        new_grp.id = doc.allocate_id();
                        new_grp.cid = allocate_unique_cid(doc);
                        for (auto& op : new_grp.ops) reallocate_op_ids(doc, op);
                        new_cid_map[src_obj.cid] = new_grp.cid;
                        copy.cid = new_grp.cid;
                        copy.name = base_name + " Copy";
                        doc.groups.push_back(std::move(new_grp));
                    }
                }
            } else {
                auto it_mapped = new_cid_map.find(src_obj.cid);
                if (it_mapped != new_cid_map.end()) {
                    copy.cid = it_mapped->second;
                } else {
                    const auto git = src_grp_by_cid.find(src_obj.cid);
                    const GroupDef* src_grp = (git != src_grp_by_cid.end())
                        ? git->second
                        : (!active.referenced_groups.empty() ? &active.referenced_groups[0] : nullptr);
                    if (!src_grp) return false;
                    GroupDef new_grp = *src_grp;
                    new_grp.id = doc.allocate_id();
                    new_grp.cid = allocate_unique_cid(doc);
                    if (!new_grp.name.empty()) {
                        new_grp.name = strip_copy_suffix(new_grp.name) + " Copy";
                    }
                    for (auto& op : new_grp.ops) reallocate_op_ids(doc, op);
                    new_cid_map[src_obj.cid] = new_grp.cid;
                    copy.cid = new_grp.cid;
                    doc.groups.push_back(std::move(new_grp));
                }
                if (is_root || active.objects.size() == 1u) {
                    copy.name = base_name + " Copy";
                }
            }

            if (is_root) {
                copy.transform.t[0] += 12.0f * shift_step;
                copy.has_t = true;
                pasted_roots.push_back(copy.id);
            }
            pasted_all.push_back(copy.id);
            doc.objects.push_back(std::move(copy));
        }

        if (pasted_roots.empty()) pasted_roots = pasted_all;
        sel.object_id = pasted_roots.back();
        sel.selected_object_ids = pasted_roots;
        sel.op_id = 0u;
        sel.selected_op_ids.clear();
        sel.shape_mode = false;
        sel.mirror_x_side = false;
        sel.mirror_copy_mask = 0u;
        normalize_selection(doc, sel);
        if (out_status) {
            *out_status = (pasted_roots.size() > 1u)
                ? ("Pasted " + std::to_string(pasted_roots.size()) + " Objects")
                : (as_instance ? "Pasted Object Instance" : "Pasted Unique Object");
        }
        return true;
    }

    // Kind::CsgOps
    ObjectNode* dst_obj = find_object(doc, sel.object_id);
    if (dst_obj && dst_obj->is_folder()) dst_obj = nullptr;
    if (!dst_obj) {
        for (auto& cand : doc.objects) {
            if (!cand.is_folder()) { dst_obj = &cand; break; }
        }
    }
    if (!dst_obj) {
        if (out_status) *out_status = "No target object for Paste";
        return false;
    }
    GroupDef* dst_grp = find_group_by_cid(doc, dst_obj->cid);
    if (!dst_grp) {
        if (out_status) *out_status = "Target object has no GroupDef";
        return false;
    }

    const TransformTrs dst_world_tr = effective_object_world_transform(doc, dst_obj->id);
    uint32_t insert_after = sel.op_id;
    std::vector<uint32_t> pasted_op_ids;
    for (const auto& src_op : active.ops) {
        CsgOpNode op_copy = src_op;
        reallocate_op_ids(doc, op_copy);
        add_copy_suffix(op_copy);
        if (!preserve_local) {
            remap_op_tree_transform(active.source_obj_transform, dst_world_tr, op_copy);
        }
        if (shift_step > 0.0f) {
            shift_op_tree_x(op_copy, 4.0f * shift_step);
        }

        const uint32_t pasted_op_id = op_copy.id;
        if (!insert_op_after_recursive(dst_grp->ops, insert_after, op_copy)) {
            dst_grp->ops.push_back(std::move(op_copy));
        }
        insert_after = pasted_op_id;
        pasted_op_ids.push_back(pasted_op_id);
    }

    sel.object_id = dst_obj->id;
    sel.selected_object_ids = {dst_obj->id};
    sel.op_id = pasted_op_ids.back();
    sel.selected_op_ids = pasted_op_ids;
    sel.shape_mode = true;
    sel.mirror_x_side = false;
    sel.mirror_copy_mask = 0u;
    normalize_selection(doc, sel);
    if (out_status) {
        *out_status = (pasted_op_ids.size() > 1u)
            ? ("Pasted " + std::to_string(pasted_op_ids.size()) + " CSG Ops")
            : "Pasted CSG Op";
    }
    return true;
}

bool StudioClipboard::paste_into(SceneDocument& doc,
                                 SelectionState& sel,
                                 bool as_instance,
                                 bool preserve_local,
                                 std::string* out_status) {
    if (use_os_clipboard_) {
        std::string os_txt;
        if (read_os_clipboard_text(os_txt) && !os_txt.empty()) {
            if (os_txt.rfind(kClipMagic, 0) == 0) {
                if (payload_.valid() && os_txt == last_serialized_) {
                    return apply_payload_paste(payload_, doc, sel, as_instance, preserve_local, out_status);
                }
                ClipboardPayload ext{};
                std::string err;
                if (!deserialize_payload(os_txt, ext, &err)) {
                    if (out_status) *out_status = "Invalid clipboard payload: " + err;
                    return false;
                }
                payload_ = std::move(ext);
                last_serialized_ = os_txt;
                return apply_payload_paste(payload_, doc, sel, as_instance, preserve_local, out_status);
            }
            if (!payload_.valid()) {
                if (out_status) *out_status = "OS clipboard does not contain SDF-Studio scene data";
                return false;
            }
        }
    }
    return apply_payload_paste(payload_, doc, sel, as_instance, preserve_local, out_status);
}

bool StudioClipboard::paste_from_text(std::string_view clip_text,
                                      SceneDocument& doc,
                                      SelectionState& sel,
                                      bool as_instance,
                                      bool preserve_local,
                                      std::string* out_status) {
    ClipboardPayload ext{};
    std::string err;
    if (!deserialize_payload(clip_text, ext, &err)) {
        if (out_status) *out_status = "Clipboard text rejected: " + err;
        return false;
    }
    return apply_payload_paste(ext, doc, sel, as_instance, preserve_local, out_status);
}

bool write_os_clipboard_text(std::string_view utf8_text) {
    if (utf8_text.empty()) return false;
    const int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8_text.data(), static_cast<int>(utf8_text.size()), nullptr, 0);
    if (wlen <= 0) return false;
    const size_t bytes = (static_cast<size_t>(wlen) + 1u) * sizeof(wchar_t);
    HGLOBAL hmem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!hmem) return false;
    void* dst = GlobalLock(hmem);
    if (!dst) {
        GlobalFree(hmem);
        return false;
    }
    auto* wdst = static_cast<wchar_t*>(dst);
    MultiByteToWideChar(CP_UTF8, 0, utf8_text.data(), static_cast<int>(utf8_text.size()), wdst, wlen);
    wdst[wlen] = L'\0';
    GlobalUnlock(hmem);

    if (!OpenClipboard(nullptr)) {
        GlobalFree(hmem);
        return false;
    }
    EmptyClipboard();
    if (!SetClipboardData(CF_UNICODETEXT, hmem)) {
        CloseClipboard();
        GlobalFree(hmem);
        return false;
    }
    CloseClipboard();
    return true;
}

bool read_os_clipboard_text(std::string& out_utf8_text) {
    out_utf8_text.clear();
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) return false;
    if (!OpenClipboard(nullptr)) return false;
    HANDLE hdata = GetClipboardData(CF_UNICODETEXT);
    if (!hdata) {
        CloseClipboard();
        return false;
    }
    const auto* wstr = static_cast<const wchar_t*>(GlobalLock(hdata));
    if (wstr) {
        const int u8len = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
        if (u8len > 1) {
            out_utf8_text.resize(static_cast<size_t>(u8len - 1));
            WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out_utf8_text.data(), u8len, nullptr, nullptr);
        }
        GlobalUnlock(hdata);
    }
    CloseClipboard();
    return !out_utf8_text.empty();
}

} // namespace sdf_studio::doc
