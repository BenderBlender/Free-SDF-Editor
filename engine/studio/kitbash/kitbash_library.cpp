#include "kitbash_library.h"

#include "../doc/mcsg_codec.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <unordered_map>

namespace sdf_studio::kitbash {
namespace {

uint64_t fnv1a_hash(std::string_view data) noexcept {
    uint64_t h = 14695981039346656037ull;
    for (unsigned char c : data) {
        h ^= uint64_t(c);
        h *= 1099511628211ull;
    }
    return h;
}

std::string sanitize_slug(std::string_view name) {
    std::string out;
    out.reserve(name.size());
    for (unsigned char c : name) {
        if (std::isalnum(c)) out.push_back(static_cast<char>(std::tolower(c)));
        else if (c == '_' || c == '-') out.push_back(static_cast<char>(c));
        else if (c == ' ' || c == '/' || c == '\\') out.push_back('_');
        else {
            char buf[4]{};
            std::snprintf(buf, sizeof(buf), "%02x", unsigned(c));
            out += buf;
        }
    }
    while (!out.empty() && out.back() == '_') out.pop_back();
    if (out.empty()) out = "kit_part";
    return out;
}

void norm3(std::array<float, 3>& v) noexcept {
    const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (l > 1e-6f) {
        v[0] /= l; v[1] /= l; v[2] /= l;
    } else {
        v = {0.0f, 1.0f, 0.0f};
    }
}

std::array<float, 9> mat3_mul(const std::array<float, 9>& a, const std::array<float, 9>& b) noexcept {
    // column-major 3x3: cols[col][row]
    std::array<float, 9> r{};
    for (int col = 0; col < 3; ++col) {
        for (int row = 0; row < 3; ++row) {
            r[col * 3 + row] = a[0 * 3 + row] * b[col * 3 + 0] +
                               a[1 * 3 + row] * b[col * 3 + 1] +
                               a[2 * 3 + row] * b[col * 3 + 2];
        }
    }
    return r;
}

std::array<float, 3> mat3_mul_vec(const std::array<float, 9>& m, const std::array<float, 3>& v) noexcept {
    return {
        m[0] * v[0] + m[3] * v[1] + m[6] * v[2],
        m[1] * v[0] + m[4] * v[1] + m[7] * v[2],
        m[2] * v[0] + m[5] * v[1] + m[8] * v[2],
    };
}

std::array<float, 9> rotation_align_vectors(std::array<float, 3> from, std::array<float, 3> to) noexcept {
    norm3(from);
    norm3(to);
    const float d = std::clamp(from[0] * to[0] + from[1] * to[1] + from[2] * to[2], -1.0f, 1.0f);
    if (d > 0.99995f) return {1,0,0, 0,1,0, 0,0,1};
    std::array<float, 3> axis{
        from[1] * to[2] - from[2] * to[1],
        from[2] * to[0] - from[0] * to[2],
        from[0] * to[1] - from[1] * to[0],
    };
    const float alen = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
    if (alen < 1e-5f) {
        // 180-degree flip orthogonal axis
        std::array<float, 3> ortho = (std::abs(from[0]) < 0.8f) ? std::array<float, 3>{1, 0, 0} : std::array<float, 3>{0, 1, 0};
        axis = {
            from[1] * ortho[2] - from[2] * ortho[1],
            from[2] * ortho[0] - from[0] * ortho[2],
            from[0] * ortho[1] - from[1] * ortho[0],
        };
        norm3(axis);
    } else {
        axis[0] /= alen; axis[1] /= alen; axis[2] /= alen;
    }
    const float c = d;
    const float s = std::sqrt(std::max(0.0f, 1.0f - c * c));
    const float oc = 1.0f - c;
    const float x = axis[0], y = axis[1], z = axis[2];
    return {
        c + x * x * oc,     y * x * oc + z * s, z * x * oc - y * s,
        x * y * oc - z * s, c + y * y * oc,     z * y * oc + x * s,
        x * z * oc + y * s, y * z * oc - x * s, c + z * z * oc,
    };
}

bool materials_equivalent(const doc::MaterialDef& a, const doc::MaterialDef& b) noexcept {
    if (a.name != b.name || a.shader_type != b.shader_type || a.proc_mode != b.proc_mode || a.flags != b.flags) return false;
    const auto feq = [](float x, float y) { return std::abs(x - y) <= 1e-4f; };
    if (!feq(a.ior, b.ior) || !feq(a.rough, b.rough) || !feq(a.metal, b.metal) || !feq(a.emit, b.emit)) return false;
    if (!feq(a.coat_weight, b.coat_weight) || !feq(a.coat_rough, b.coat_rough) || !feq(a.sss_radius, b.sss_radius)) return false;
    if (!feq(a.albedo_override, b.albedo_override) || !feq(a.proc_scale, b.proc_scale) || !feq(a.proc_strength, b.proc_strength)) return false;
    for (int i = 0; i < 3; ++i) {
        if (!feq(a.albedo_rgb[i], b.albedo_rgb[i]) || !feq(a.secondary_rgb[i], b.secondary_rgb[i]) ||
            !feq(a.tint_rgb[i], b.tint_rgb[i])) return false;
    }
    return true;
}

uint32_t merge_material_slot(doc::SceneDocument& dst, const doc::MaterialDef& src_m) {
    for (size_t i = 0; i < dst.materials.size(); ++i) {
        if (materials_equivalent(dst.materials[i], src_m)) {
            return static_cast<uint32_t>(i);
        }
    }
    const uint32_t idx = static_cast<uint32_t>(dst.materials.size());
    dst.materials.push_back(src_m);
    return idx;
}

int parse_mtl_extra_slot(const doc::CsgOpNode& op) {
    for (const auto& ef : op.extra_fields) {
        if (ef.key == "mtl") {
            char* endp = nullptr;
            const long v = std::strtol(ef.value.c_str(), &endp, 10);
            if (endp != ef.value.c_str() && v >= 0) return static_cast<int>(v);
        }
    }
    return -1;
}

void set_mtl_extra_slot(doc::CsgOpNode& op, int slot) {
    for (auto& ef : op.extra_fields) {
        if (ef.key == "mtl") {
            ef.value = std::to_string(slot);
            return;
        }
    }
    op.extra_fields.push_back({"mtl", std::to_string(slot), false});
}

void expand_palette_and_collect_materials(const doc::SceneDocument& src_doc,
                                          uint32_t obj_mid,
                                          uint32_t obj_mid2,
                                          doc::CsgOpNode& op,
                                          std::vector<uint32_t>& used_src_mats,
                                          std::unordered_map<uint32_t, uint32_t>& src_to_local) {
    auto register_mat = [&](int32_t src_idx) -> int32_t {
        if (src_idx < 0 || static_cast<size_t>(src_idx) >= src_doc.materials.size()) return -1;
        const uint32_t su = static_cast<uint32_t>(src_idx);
        const auto it = src_to_local.find(su);
        if (it != src_to_local.end()) return static_cast<int32_t>(it->second);
        const uint32_t loc = static_cast<uint32_t>(used_src_mats.size());
        used_src_mats.push_back(su);
        src_to_local[su] = loc;
        return static_cast<int32_t>(loc);
    };

    if (!op.has_rgb && src_doc.has_palette) {
        for (const auto& ef : op.extra_fields) {
            if (ef.key == "pal") {
                char* endp = nullptr;
                const long idx = std::strtol(ef.value.c_str(), &endp, 10);
                if (endp != ef.value.c_str() && idx >= 0 && idx < 256) {
                    op.rgb = src_doc.palette[static_cast<size_t>(idx)];
                    op.has_rgb = true;
                }
                break;
            }
        }
    }

    const int mtl_slot = parse_mtl_extra_slot(op);
    if (mtl_slot == 1) {
        set_mtl_extra_slot(op, 1);
        register_mat(static_cast<int32_t>(obj_mid2));
    } else if (mtl_slot >= 2) {
        const int32_t remapped = register_mat(mtl_slot);
        if (remapped >= 0) set_mtl_extra_slot(op, remapped);
    } else if (mtl_slot == 0) {
        register_mat(static_cast<int32_t>(obj_mid));
        set_mtl_extra_slot(op, 0);
    }

    if (op.type == "gear" && op.gear.hub_material >= 0) {
        op.gear.hub_material = register_mat(op.gear.hub_material);
    }
    if (op.pipe_joint_material >= 0) {
        op.pipe_joint_material = register_mat(op.pipe_joint_material);
    }
    for (auto& tf : op.tube_fittings) {
        if (tf.material_override >= 0) {
            tf.material_override = register_mat(tf.material_override);
        }
    }
    for (auto& ch : op.children) {
        expand_palette_and_collect_materials(src_doc, obj_mid, obj_mid2, ch, used_src_mats, src_to_local);
    }
}

void remap_op_materials_for_insert(const std::vector<doc::MaterialDef>& src_mats,
                                   doc::SceneDocument& dst_doc,
                                   uint32_t mapped_mid,
                                   uint32_t mapped_mid2,
                                   doc::CsgOpNode& op,
                                   const std::unordered_map<uint32_t, uint32_t>& mat_remap) {
    (void)src_mats;
    (void)dst_doc;
    (void)mapped_mid;
    (void)mapped_mid2;
    const int mtl_slot = parse_mtl_extra_slot(op);
    if (mtl_slot >= 2) {
        const auto it = mat_remap.find(static_cast<uint32_t>(mtl_slot));
        if (it != mat_remap.end()) {
            set_mtl_extra_slot(op, static_cast<int>(it->second));
        }
    }
    if (op.type == "gear" && op.gear.hub_material >= 0) {
        const auto it = mat_remap.find(static_cast<uint32_t>(op.gear.hub_material));
        if (it != mat_remap.end()) op.gear.hub_material = static_cast<int32_t>(it->second);
    }
    if (op.pipe_joint_material >= 0) {
        const auto it = mat_remap.find(static_cast<uint32_t>(op.pipe_joint_material));
        if (it != mat_remap.end()) op.pipe_joint_material = static_cast<int32_t>(it->second);
    }
    for (auto& tf : op.tube_fittings) {
        if (tf.material_override >= 0) {
            const auto it = mat_remap.find(static_cast<uint32_t>(tf.material_override));
            if (it != mat_remap.end()) tf.material_override = static_cast<int32_t>(it->second);
        }
    }
    for (auto& ch : op.children) {
        remap_op_materials_for_insert(src_mats, dst_doc, mapped_mid, mapped_mid2, ch, mat_remap);
    }
}

uint32_t max_group_nesting_depth(const std::vector<doc::CsgOpNode>& ops) noexcept {
    uint32_t mx = 0u;
    for (const auto& op : ops) {
        if (op.type == "group" || !op.children.empty()) {
            mx = std::max(mx, 1u + max_group_nesting_depth(op.children));
        }
    }
    return mx;
}

uint32_t find_op_depth_in_list(const std::vector<doc::CsgOpNode>& ops, uint32_t op_id, uint32_t cur = 0u) noexcept {
    for (const auto& op : ops) {
        if (op.id == op_id) return cur;
        if (!op.children.empty()) {
            const uint32_t d = find_op_depth_in_list(op.children, op_id, cur + 1u);
            if (d != UINT32_MAX) return d;
        }
    }
    return UINT32_MAX;
}

void flatten_excess_groups(std::vector<doc::CsgOpNode>& ops, uint32_t cur_depth, uint32_t max_depth) {
    std::vector<doc::CsgOpNode> out;
    out.reserve(ops.size());
    for (auto& op : ops) {
        if (op.type == "group" && cur_depth >= max_depth) {
            for (auto& ch : op.children) {
                for (int a = 0; a < 3; ++a) ch.transform.t[a] += op.transform.t[a];
                out.push_back(std::move(ch));
            }
            flatten_excess_groups(out, cur_depth, max_depth);
        } else {
            if (!op.children.empty()) flatten_excess_groups(op.children, cur_depth + 1u, max_depth);
            out.push_back(std::move(op));
        }
    }
    ops = std::move(out);
}

void insert_asset_into_folder_tree(KitbashFolderNode& root, const std::string& cat_path, size_t asset_idx) {
    KitbashFolderNode* cur = &root;
    size_t pos = 0;
    std::string prefix;
    while (pos < cat_path.size()) {
        size_t slash = cat_path.find('/', pos);
        if (slash == std::string::npos) slash = cat_path.size();
        const std::string seg = cat_path.substr(pos, slash - pos);
        pos = (slash < cat_path.size()) ? (slash + 1u) : slash;
        if (seg.empty()) continue;
        prefix = prefix.empty() ? seg : (prefix + "/" + seg);
        KitbashFolderNode* found = nullptr;
        for (auto& sub : cur->subfolders) {
            if (sub.name == seg) {
                found = &sub;
                break;
            }
        }
        if (!found) {
            cur->subfolders.push_back({seg, prefix, {}, {}});
            found = &cur->subfolders.back();
        }
        cur = found;
    }
    cur->asset_indices.push_back(asset_idx);
}

} // namespace

void KitbashLibrary::initialize(std::filesystem::path user_root,
                                std::filesystem::path thumb_cache_dir) {
    user_root_ = std::move(user_root);
    cache_dir_ = std::move(thumb_cache_dir);
    std::error_code ec;
    std::filesystem::create_directories(user_root_, ec);
    std::filesystem::create_directories(cache_dir_, ec);

    assets_.clear();
    build_builtin_kitbash_assets(assets_);
    for (auto& a : assets_) {
        const std::string serialized = doc::serialize_sdfdoc(a.asset_doc);
        a.content_hash = fnv1a_hash(serialized);
        a.doc_loaded = true;
    }

    refresh_user_assets();
}

void KitbashLibrary::refresh_user_assets() {
    // Keep built-in assets at the front and rescan user folder cleanly.
    std::vector<KitbashAsset> builtins;
    for (auto& a : assets_) {
        if (a.meta.is_builtin) builtins.push_back(std::move(a));
    }
    assets_ = std::move(builtins);

    std::error_code ec;
    if (std::filesystem::exists(user_root_, ec)) {
        std::vector<std::filesystem::path> files;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(user_root_, ec)) {
            if (entry.is_regular_file() && entry.path().extension() == ".sdfdoc") {
                files.push_back(entry.path());
            }
        }
        std::sort(files.begin(), files.end());
        for (const auto& fp : files) {
            const auto loaded = doc::load_document_file(fp);
            if (!loaded.ok) continue;
            KitbashAsset a{};
            a.file_path = fp;
            a.asset_doc = loaded.doc;
            a.doc_loaded = true;
            if (loaded.doc.has_kitbash_meta) {
                a.meta = loaded.doc.kitbash_meta;
            } else {
                a.meta.name = fp.stem().string();
            }
            a.meta.is_builtin = false;
            if (a.meta.id.empty()) {
                a.meta.id = "usr_" + sanitize_slug(fp.stem().string());
            }
            if (a.meta.name.empty()) {
                a.meta.name = fp.stem().string();
            }
            if (a.meta.category_path.empty()) {
                const auto rel = std::filesystem::relative(fp.parent_path(), user_root_, ec);
                std::string cat = rel.generic_string();
                if (cat == "." || cat.empty()) cat = "Мои детали";
                else cat = "Мои детали/" + cat;
                a.meta.category_path = cat;
            }
            const std::string ser = doc::serialize_sdfdoc(a.asset_doc);
            a.content_hash = fnv1a_hash(ser);
            assets_.push_back(std::move(a));
        }
    }

    for (size_t i = 0; i < assets_.size(); ++i) {
        assets_[i].thumb_slot = static_cast<uint32_t>(i);
    }
    rebuild_folder_tree();
}

void KitbashLibrary::rebuild_folder_tree() {
    root_folder_ = {"Root", "", {}, {}};
    for (size_t i = 0; i < assets_.size(); ++i) {
        const std::string cat = assets_[i].meta.category_path.empty() ? "Прочее" : assets_[i].meta.category_path;
        insert_asset_into_folder_tree(root_folder_, cat, i);
    }
}

const KitbashAsset* KitbashLibrary::find_by_id(const std::string& id) const noexcept {
    const int idx = find_index_by_id(id);
    return (idx >= 0) ? &assets_[static_cast<size_t>(idx)] : nullptr;
}

int KitbashLibrary::find_index_by_id(const std::string& id) const noexcept {
    for (size_t i = 0; i < assets_.size(); ++i) {
        if (assets_[i].meta.id == id) return static_cast<int>(i);
    }
    return -1;
}

std::filesystem::path KitbashLibrary::thumb_cache_path(const KitbashAsset& a) const {
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(a.content_hash));
    return cache_dir_ / (sanitize_slug(a.meta.id) + "_" + buf + ".png");
}

bool KitbashLibrary::insert_asset(size_t asset_idx,
                                  doc::SceneDocument& dst_doc,
                                  const KitbashInsertParams& params,
                                  uint32_t* out_object_id,
                                  uint32_t* out_op_id,
                                  std::string* out_error) const {
    if (asset_idx >= assets_.size()) {
        if (out_error) *out_error = "Kitbash asset index out of range";
        return false;
    }
    const KitbashAsset& a = assets_[asset_idx];
    if (a.asset_doc.objects.empty() || a.asset_doc.groups.empty()) {
        if (out_error) *out_error = "Kitbash asset contains no objects/groups";
        return false;
    }

    const doc::ObjectNode src_obj = a.asset_doc.objects[0];
    const doc::GroupDef* src_grp = doc::find_group_by_cid(a.asset_doc, src_obj.cid);
    if (!src_grp || src_grp->ops.empty()) {
        if (out_error) *out_error = "Kitbash asset references empty group";
        return false;
    }

    // 1) Deduplicate & merge materials from asset slice into destination document
    if (dst_doc.materials.empty()) dst_doc.materials.resize(1);
    std::unordered_map<uint32_t, uint32_t> mat_remap;
    for (uint32_t i = 0; i < static_cast<uint32_t>(a.asset_doc.materials.size()); ++i) {
        mat_remap[i] = merge_material_slot(dst_doc, a.asset_doc.materials[i]);
    }
    const uint32_t mapped_mid = mat_remap.contains(src_obj.mid) ? mat_remap[src_obj.mid] : 0u;
    const uint32_t mapped_mid2 = mat_remap.contains(src_obj.mid2) ? mat_remap[src_obj.mid2] : mapped_mid;

    // 2) Determine uniform scale factor & align asset axis convention to destination doc
    const std::array<float, 9> z2y{1,0,0, 0,0,-1, 0,1,0};
    const std::array<float, 9> y2z{1,0,0, 0,0,1, 0,-1,0};
    float k_scale = std::clamp(params.scale_value, 0.01f, 500.0f);
    if (params.scale_is_target_mm) {
        const auto raw_comp = doc::compile_document(a.asset_doc);
        if (raw_comp.has_bounds) {
            const float dx = raw_comp.bounds_max[0] - raw_comp.bounds_min[0];
            const float dy = raw_comp.bounds_max[1] - raw_comp.bounds_min[1];
            const float dz = raw_comp.bounds_max[2] - raw_comp.bounds_min[2];
            const float cur_max = std::max({0.25f, dx, dy, dz});
            k_scale = std::clamp(params.scale_value / cur_max, 0.01f, 200.0f);
        }
    }

    // Clone ops with fresh IDs, remapped materials, and matched coordinate basis (Z-up <-> Y-up)
    std::vector<doc::CsgOpNode> cloned_ops = src_grp->ops;
    const bool conv_axes = (a.asset_doc.z_up_coords != dst_doc.z_up_coords);
    const std::array<float, 9> M_axis = a.asset_doc.z_up_coords ? z2y : y2z;
    for (auto& op : cloned_ops) {
        doc::reallocate_op_ids(dst_doc, op);
        remap_op_materials_for_insert(a.asset_doc.materials, dst_doc, mapped_mid, mapped_mid2, op, mat_remap);
        if (conv_axes) {
            op.transform.t = mat3_mul_vec(M_axis, op.transform.t);
            op.transform.r = mat3_mul(M_axis, op.transform.r);
        }
        if (params.bake_scale && std::abs(k_scale - 1.0f) > 1e-5f) {
            doc::bake_scale_op_tree(op, k_scale);
        }
    }

    // 3) Measure isolated scaled bounds for accurate surface/pivot landing
    doc::SceneDocument probe = doc::make_blank_studio_document();
    probe.z_up_coords = dst_doc.z_up_coords;
    probe.materials = dst_doc.materials;
    probe.objects.clear();
    probe.groups.clear();
    doc::GroupDef pg{};
    pg.id = probe.allocate_id();
    pg.cid = 0u;
    pg.name = "probe_grp";
    pg.ops = cloned_ops;
    doc::ObjectNode po = src_obj;
    po.id = probe.allocate_id();
    po.cid = 0u;
    po.mid = mapped_mid;
    po.mid2 = mapped_mid2;
    po.transform.t = {0.0f, 0.0f, 0.0f};
    po.transform.r = {1,0,0, 0,1,0, 0,0,1};
    po.transform.s = params.bake_scale ? std::array<float, 3>{1.0f, 1.0f, 1.0f} : std::array<float, 3>{k_scale, k_scale, k_scale};
    po.has_s = !params.bake_scale;
    po.has_t = false;
    po.has_r = false;
    probe.groups.push_back(pg);
    probe.objects.push_back(po);
    const auto comp_scaled = doc::compile_document(probe);

    // 4) Compute world alignment rotation & landing offset in document coordinates
    std::array<float, 3> pos_doc{params.world_pos_yup[0], params.world_pos_yup[1], params.world_pos_yup[2]};
    std::array<float, 3> n_doc{params.world_normal_yup[0], params.world_normal_yup[1], params.world_normal_yup[2]};
    if (dst_doc.z_up_coords) {
        pos_doc = mat3_mul_vec(y2z, params.world_pos_yup);
        n_doc = mat3_mul_vec(y2z, params.world_normal_yup);
    }
    norm3(n_doc);

    std::array<float, 3> local_mount = a.meta.mount_axis;
    if (conv_axes) {
        local_mount = mat3_mul_vec(M_axis, local_mount);
    }
    norm3(local_mount);

    std::array<float, 9> R_doc{1,0,0, 0,1,0, 0,0,1};
    if (params.has_surface_hit) {
        R_doc = rotation_align_vectors(local_mount, n_doc);
    }

    if (params.has_surface_hit && comp_scaled.has_bounds) {
        // Project rotated asset bounding box along world_normal_yup to place BaseCenter / BoundsCenter flush!
        std::array<float, 3> wn = params.world_normal_yup;
        norm3(wn);
        const std::array<float, 9> R_world = dst_doc.z_up_coords ? mat3_mul(z2y, R_doc) : R_doc;
        // Wait: transform bounds corners into world_yup via R_world & find min/max along wn
        float min_proj = 1e30f;
        float max_proj = -1e30f;
        for (int c = 0; c < 8; ++c) {
            std::array<float, 3> p_loc_yup{
                (c & 1) ? comp_scaled.bounds_max[0] : comp_scaled.bounds_min[0],
                (c & 2) ? comp_scaled.bounds_max[1] : comp_scaled.bounds_min[1],
                (c & 4) ? comp_scaled.bounds_max[2] : comp_scaled.bounds_min[2],
            };
            // comp_scaled bounds are already in Y-up around origin with Identity rotation; extract doc-space corner first:
            std::array<float, 3> p_doc_c = dst_doc.z_up_coords ? mat3_mul_vec(y2z, p_loc_yup) : p_loc_yup;
            std::array<float, 3> p_rot_w = mat3_mul_vec(R_world, p_doc_c);
            const float pr = p_rot_w[0] * wn[0] + p_rot_w[1] * wn[1] + p_rot_w[2] * wn[2];
            min_proj = std::min(min_proj, pr);
            max_proj = std::max(max_proj, pr);
        }
        float push_out = 0.0f;
        if (a.meta.pivot_kind == doc::KitbashPivotKind::BaseCenter) {
            push_out = -min_proj;
        } else if (a.meta.pivot_kind == doc::KitbashPivotKind::BoundsCenter) {
            push_out = -0.5f * (min_proj + max_proj);
        }
        const std::array<float, 3> landed_yup{
            params.world_pos_yup[0] + wn[0] * push_out,
            params.world_pos_yup[1] + wn[1] * push_out,
            params.world_pos_yup[2] + wn[2] * push_out,
        };
        pos_doc = dst_doc.z_up_coords ? mat3_mul_vec(y2z, landed_yup) : landed_yup;
    }

    if (params.as_new_object || params.target_object_id == 0u) {
        const uint32_t new_cid = doc::allocate_unique_cid(dst_doc);
        doc::GroupDef g{};
        g.id = dst_doc.allocate_id();
        g.cid = new_cid;
        g.name = a.meta.name.empty() ? "kitbash_grp" : (a.meta.name + "_grp");
        g.ops = std::move(cloned_ops);
        dst_doc.groups.push_back(std::move(g));

        doc::ObjectNode obj{};
        obj.id = dst_doc.allocate_id();
        obj.cid = new_cid;
        obj.type = "csg";
        obj.name = a.meta.name.empty() ? "KitPart" : a.meta.name;
        obj.res = std::max(src_obj.res, 56u);
        obj.mid = mapped_mid;
        obj.mid2 = mapped_mid2;
        obj.scale_policy = a.meta.scale_policy;
        obj.pivot_kind = a.meta.pivot_kind;
        obj.transform.t = pos_doc;
        obj.transform.r = R_doc;
        obj.transform.s = params.bake_scale ? std::array<float, 3>{1.0f, 1.0f, 1.0f} : std::array<float, 3>{k_scale, k_scale, k_scale};
        obj.has_t = true;
        obj.has_r = params.has_surface_hit;
        obj.has_s = !params.bake_scale;
        dst_doc.objects.push_back(obj);

        if (out_object_id) *out_object_id = obj.id;
        if (out_op_id && !dst_doc.groups.back().ops.empty()) {
            *out_op_id = dst_doc.groups.back().ops[0].id;
        }
        return true;
    }

    // Merge into active Object's Group in Shape Mode
    auto* tgt_obj = doc::find_object(dst_doc, params.target_object_id);
    auto* tgt_grp = tgt_obj ? doc::find_group_by_cid(dst_doc, tgt_obj->cid) : nullptr;
    if (!tgt_obj || !tgt_grp) {
        if (out_error) *out_error = "Target object/group not found for merge insert";
        return false;
    }

    // Convert pos_doc / R_doc from object-world doc coords to target object's local coords
    std::array<float, 9> R_obj_inv{};
    // Orthogonal inverse of column-major matrix = transpose
    for (int col = 0; col < 3; ++col) {
        for (int row = 0; row < 3; ++row) {
            R_obj_inv[col * 3 + row] = tgt_obj->transform.r[row * 3 + col];
        }
    }
    const std::array<float, 3> rel{
        pos_doc[0] - tgt_obj->transform.t[0],
        pos_doc[1] - tgt_obj->transform.t[1],
        pos_doc[2] - tgt_obj->transform.t[2],
    };
    const std::array<float, 3> unrot = mat3_mul_vec(R_obj_inv, rel);
    auto safe_signed_scale = [](float v) noexcept {
        return (std::abs(v) < 0.01f) ? (v < 0.0f ? -0.01f : 0.01f) : v;
    };
    const std::array<float, 3> loc_t{
        unrot[0] / safe_signed_scale(tgt_obj->transform.s[0]),
        unrot[1] / safe_signed_scale(tgt_obj->transform.s[1]),
        unrot[2] / safe_signed_scale(tgt_obj->transform.s[2]),
    };
    const std::array<float, 9> loc_R = mat3_mul(R_obj_inv, R_doc);

    const float mean_tgt_s = (std::abs(tgt_obj->transform.s[0]) + std::abs(tgt_obj->transform.s[1]) +
                              std::abs(tgt_obj->transform.s[2])) / 3.0f;
    const float residual_s = (params.bake_scale ? 1.0f : k_scale) / std::max(0.01f, mean_tgt_s);
    if (std::abs(residual_s - 1.0f) > 1e-4f) {
        for (auto& op : cloned_ops) {
            doc::bake_scale_op_tree(op, residual_s);
        }
    }

    uint32_t insert_depth = 0u;
    if (params.after_op_id != 0u) {
        const uint32_t d = find_op_depth_in_list(tgt_grp->ops, params.after_op_id);
        if (d != UINT32_MAX) insert_depth = d;
    }

    doc::CsgOpNode kit_node{};
    if (cloned_ops.size() == 1u && cloned_ops[0].type != "group") {
        kit_node = std::move(cloned_ops[0]);
        const std::array<float, 3> rot_inner_t = mat3_mul_vec(loc_R, kit_node.transform.t);
        kit_node.transform.t = {
            loc_t[0] + rot_inner_t[0],
            loc_t[1] + rot_inner_t[1],
            loc_t[2] + rot_inner_t[2],
        };
        kit_node.transform.r = mat3_mul(loc_R, kit_node.transform.r);
    } else {
        kit_node.id = dst_doc.allocate_id();
        kit_node.type = "group";
        kit_node.name = a.meta.name.empty() ? "KitGroup" : a.meta.name;
        kit_node.transform.t = loc_t;
        kit_node.transform.r = loc_R;
        kit_node.children = std::move(cloned_ops);
        if (insert_depth + 1u + max_group_nesting_depth(kit_node.children) > 7u) {
            const uint32_t allow = (7u > insert_depth + 1u) ? (7u - insert_depth - 1u) : 0u;
            flatten_excess_groups(kit_node.children, 0u, allow);
        }
    }

    const uint32_t ret_op_id = kit_node.id;
    doc::insert_op_after_in_group(*tgt_grp, params.after_op_id, std::move(kit_node));
    if (out_object_id) *out_object_id = tgt_obj->id;
    if (out_op_id) *out_op_id = ret_op_id;
    return true;
}

bool KitbashLibrary::save_selection_as_asset(const doc::SceneDocument& src_doc,
                                             const doc::SelectionState& sel,
                                             bool single_op_mode,
                                             doc::KitbashMeta meta,
                                             std::string* out_saved_id,
                                             std::string* out_error) {
    const doc::ObjectNode* obj = doc::find_object(src_doc, sel.object_id);
    if (!obj) {
        if (out_error) *out_error = "No object selected to save to Kitbash library";
        return false;
    }
    const doc::GroupDef* grp = doc::find_group_by_cid(src_doc, obj->cid);
    if (!grp || grp->ops.empty()) {
        if (out_error) *out_error = "Selected object has no geometry operations";
        return false;
    }

    if (meta.name.empty()) meta.name = obj->name.empty() ? "Custom Part" : obj->name;
    if (meta.category_path.empty()) meta.category_path = "Мои детали";
    meta.is_builtin = false;
    if (meta.id.empty()) {
        meta.id = "usr_" + sanitize_slug(meta.name);
        if (find_by_id(meta.id) != nullptr) {
            meta.id += "_" + std::to_string(src_doc.next_node_id);
        }
    }

    doc::SceneDocument asset_doc = doc::make_blank_studio_document();
    asset_doc.z_up_coords = src_doc.z_up_coords;
    asset_doc.objects.clear();
    asset_doc.groups.clear();
    asset_doc.materials.clear();

    doc::ObjectNode dst_obj = *obj;
    dst_obj.id = 0u;
    dst_obj.cid = 0u;
    dst_obj.name = meta.name;
    dst_obj.bone_id.clear();
    dst_obj.has_array = false;
    dst_obj.scale_policy = meta.scale_policy;
    dst_obj.pivot_kind = meta.pivot_kind;

    std::vector<doc::CsgOpNode> captured_ops;
    if (single_op_mode && sel.op_id != 0u) {
        const doc::CsgOpNode* found = doc::find_op_recursive(grp->ops, sel.op_id);
        if (!found) {
            if (out_error) *out_error = "Selected op not found";
            return false;
        }
        doc::CsgOpNode cp = *found;
        if (cp.mode == "sub" || cp.mode == "intersect" || cp.mode == "inset") cp.mode.clear();
        cp.transform.t = {0.0f, 0.0f, 0.0f};
        cp.transform.r = {1,0,0, 0,1,0, 0,0,1};
        captured_ops.push_back(std::move(cp));
    } else {
        captured_ops = grp->ops;
    }

    // Center & bake object non-default scale into op tree so saved kitbash has s={1,1,1}
    const float obj_s_mean = 0.333333f * (std::abs(obj->transform.s[0]) + std::abs(obj->transform.s[1]) + std::abs(obj->transform.s[2]));
    for (auto& op : captured_ops) {
        if (std::abs(obj_s_mean - 1.0f) > 1e-4f) {
            doc::bake_scale_op_tree(op, obj_s_mean);
        }
    }

    // Collect minimal used MaterialDefs
    std::vector<uint32_t> used_src_mats;
    std::unordered_map<uint32_t, uint32_t> src_to_local;
    auto reg_root_mat = [&](uint32_t m) -> uint32_t {
        if (m >= src_doc.materials.size()) m = 0u;
        if (src_doc.materials.empty()) return 0u;
        const auto it = src_to_local.find(m);
        if (it != src_to_local.end()) return it->second;
        const uint32_t loc = static_cast<uint32_t>(used_src_mats.size());
        used_src_mats.push_back(m);
        src_to_local[m] = loc;
        return loc;
    };
    dst_obj.mid = reg_root_mat(obj->mid);
    dst_obj.mid2 = reg_root_mat(obj->mid2);
    for (auto& op : captured_ops) {
        expand_palette_and_collect_materials(src_doc, obj->mid, obj->mid2, op, used_src_mats, src_to_local);
    }
    if (used_src_mats.empty()) {
        asset_doc.materials.push_back(doc::MaterialDef{});
    } else {
        for (const uint32_t su : used_src_mats) {
            asset_doc.materials.push_back(src_doc.materials[su]);
        }
    }

    doc::GroupDef g{};
    g.id = asset_doc.allocate_id();
    g.cid = 0u;
    g.name = meta.name + "_grp";
    g.ops = std::move(captured_ops);
    for (auto& op : g.ops) doc::reallocate_op_ids(asset_doc, op);

    dst_obj.id = asset_doc.allocate_id();
    dst_obj.transform.t = {0.0f, 0.0f, 0.0f};
    dst_obj.transform.r = {1,0,0, 0,1,0, 0,0,1};
    dst_obj.transform.s = {1.0f, 1.0f, 1.0f};
    dst_obj.has_t = false;
    dst_obj.has_r = false;
    dst_obj.has_s = false;
    asset_doc.groups.push_back(std::move(g));
    asset_doc.objects.push_back(std::move(dst_obj));
    asset_doc.has_kitbash_meta = true;
    asset_doc.kitbash_meta = meta;

    std::filesystem::path rel_cat;
    size_t pos = 0;
    while (pos < meta.category_path.size()) {
        size_t sl = meta.category_path.find('/', pos);
        if (sl == std::string::npos) sl = meta.category_path.size();
        const std::string seg = sanitize_slug(meta.category_path.substr(pos, sl - pos));
        if (!seg.empty()) rel_cat /= seg;
        pos = (sl < meta.category_path.size()) ? (sl + 1u) : sl;
    }
    const std::filesystem::path save_path = user_root_ / rel_cat / (sanitize_slug(meta.id) + ".sdfdoc");
    if (!doc::save_document_file(asset_doc, save_path, true, out_error)) {
        return false;
    }
    refresh_user_assets();
    if (out_saved_id) *out_saved_id = meta.id;
    return true;
}

bool KitbashLibrary::rename_user_asset(const std::string& id,
                                       const std::string& new_name,
                                       std::string* out_error) {
    const int idx = find_index_by_id(id);
    if (idx < 0) {
        if (out_error) *out_error = "Kitbash asset not found";
        return false;
    }
    auto& a = assets_[static_cast<size_t>(idx)];
    if (a.meta.is_builtin) {
        if (out_error) *out_error = "Cannot rename built-in kitbash asset";
        return false;
    }
    a.meta.name = new_name;
    a.asset_doc.kitbash_meta.name = new_name;
    if (!doc::save_document_file(a.asset_doc, a.file_path, true, out_error)) {
        return false;
    }
    refresh_user_assets();
    return true;
}

bool KitbashLibrary::delete_user_asset(const std::string& id, std::string* out_error) {
    const int idx = find_index_by_id(id);
    if (idx < 0) {
        if (out_error) *out_error = "Kitbash asset not found";
        return false;
    }
    const auto& a = assets_[static_cast<size_t>(idx)];
    if (a.meta.is_builtin) {
        if (out_error) *out_error = "Cannot delete built-in kitbash asset";
        return false;
    }
    std::error_code ec;
    const std::filesystem::path cpath = thumb_cache_path(a);
    std::filesystem::remove(cpath, ec);
    if (!std::filesystem::remove(a.file_path, ec)) {
        if (out_error) *out_error = "Failed to delete asset file: " + ec.message();
        return false;
    }
    refresh_user_assets();
    return true;
}

} // namespace sdf_studio::kitbash
