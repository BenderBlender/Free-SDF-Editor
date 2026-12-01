#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "agent_session.h"
#include "agent_coords.h"
#include "qa_inspector.h"

#include "../studio_camera.h"
#include "../doc/mcsg_codec.h"
#include "export_obj.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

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

std::array<float, 3> norm3(std::array<float, 3> v) noexcept {
    const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (l > 1e-8f && std::isfinite(l)) return {v[0] / l, v[1] / l, v[2] / l};
    return {0.0f, 0.0f, 1.0f};
}

std::array<float, 3> cross3(const std::array<float, 3>& a, const std::array<float, 3>& b) noexcept {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

sdf_engine::MaterialShaderDesc material_def_to_desc(const doc::MaterialDef& md) {
    sdf_engine::MaterialShaderDesc sd{};
    sd.shader_type = static_cast<sdf_engine::MaterialShaderType>(std::min<uint32_t>(md.shader_type, 7u));
    sd.proc_mode = static_cast<sdf_engine::MaterialProcMode>(std::min<uint32_t>(md.proc_mode, 6u));
    sd.flags = md.flags;
    sd.ior = md.ior;
    sd.roughness = md.rough;
    sd.metallic = md.metal;
    sd.emission = md.emit;
    sd.coat_weight = md.coat_weight;
    sd.coat_roughness = md.coat_rough;
    sd.sss_radius = md.sss_radius;
    sd.proc_scale = md.proc_scale;
    sd.proc_strength = md.proc_strength;
    sd.proc_detail = md.proc_detail;
    sd.bump_strength = md.bump_strength;
    sd.edge_wear = md.edge_wear;
    sd.cavity_strength = md.cavity_strength;
    sd.secondary_rgb = md.secondary_rgb;
    sd.sec_rough_delta = md.sec_rough_delta;
    sd.tint_rgb = md.tint_rgb;
    sd.spec_tint = md.spec_tint;
    sd.proc_offset = md.proc_offset;
    sd.proc_warp = md.proc_warp;
    sd.albedo_rgb = md.albedo_rgb;
    sd.albedo_override = md.albedo_override;
    return sd;
}

std::filesystem::path find_ibl_preset_path(const std::filesystem::path& ws, int preset_idx) {
    const char* name = (preset_idx == 1) ? "venice_sunset_1k.hdr" :
                       (preset_idx == 2) ? "HDR_112_River_Road_2_Env.hdr" : nullptr;
    if (!name) return {};
    std::error_code ec;
    const std::filesystem::path rel = std::filesystem::path("Protoype/Magical/MagicaCSG-Demo/MagicaCSG-Demo/asset/ibl") / name;
    for (const auto& base : {ws, std::filesystem::current_path(ec), std::filesystem::path("M:/Neyrosety/Conept-Art-3D-Modeler")}) {
        if (base.empty()) continue;
        const auto p = base / rel;
        if (std::filesystem::exists(p, ec)) return p;
    }
    return {};
}

sdf_engine::CameraView look_at_camera_view(const std::array<float, 3>& eye,
                                           const std::array<float, 3>& target,
                                           float fov_deg,
                                           bool ortho,
                                           float ortho_half_h,
                                           uint32_t w,
                                           uint32_t h) {
    const std::array<float, 3> fwd = norm3({target[0] - eye[0], target[1] - eye[1], target[2] - eye[2]});
    std::array<float, 3> world_up{0.0f, 1.0f, 0.0f};
    if (std::abs(fwd[1]) > 0.99f) world_up = {0.0f, 0.0f, -1.0f};
    const std::array<float, 3> rgt = norm3(cross3(fwd, world_up));
    const std::array<float, 3> up = norm3(cross3(rgt, fwd));
    const float dist = std::max(1.0f, std::sqrt(
        (target[0] - eye[0]) * (target[0] - eye[0]) +
        (target[1] - eye[1]) * (target[1] - eye[1]) +
        (target[2] - eye[2]) * (target[2] - eye[2])));
    const float aspect = (h > 0u) ? (float(w) / float(h)) : 1.0f;
    const float half_fov = 0.5f * std::clamp(fov_deg, 10.0f, 110.0f) * float(kDegToRad);
    const float th = std::tan(half_fov);
    sdf_engine::CameraView cam{};
    cam.ortho = ortho;
    cam.eye = eye;
    cam.forward = fwd;
    cam.right = rgt;
    cam.up = up;
    cam.near_t = 0.25f;
    cam.far_t = std::max(10000.0f, dist * 5.0f);
    if (ortho) {
        const float hh = (ortho_half_h > 0.5f) ? ortho_half_h : (dist * th);
        cam.proj_scale_y = hh;
        cam.proj_scale_x = hh * aspect;
    } else {
        cam.proj_scale_y = th;
        cam.proj_scale_x = th * aspect;
    }
    return cam;
}

bool http_request_loopback(uint16_t port,
                           const std::string& method,
                           const std::string& path,
                           const std::string& token,
                           const std::string& body,
                           int& out_status,
                           std::string& out_resp_body,
                           std::string& out_err) {
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        out_err = "WSAStartup failed";
        return false;
    }
    struct WsaGuard { ~WsaGuard() { WSACleanup(); } } wg;

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        out_err = "socket() failed";
        return false;
    }
    DWORD to_ms = 6500;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&to_ms), sizeof(to_ms));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&to_ms), sizeof(to_ms));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    addr.sin_port = htons(port);
    if (connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        closesocket(s);
        out_err = "connect 127.0.0.1:" + std::to_string(port) + " refused";
        return false;
    }

    std::ostringstream req;
    req << method << " " << path << " HTTP/1.1\r\n"
        << "Host: 127.0.0.1:" << port << "\r\n";
    if (!token.empty()) req << "X-SDF-Token: " << token << "\r\n";
    if (!body.empty()) {
        req << "Content-Type: application/json\r\n"
            << "Content-Length: " << body.size() << "\r\n";
    }
    req << "Connection: close\r\n\r\n" << body;
    const std::string raw_req = req.str();
    size_t sent = 0;
    while (sent < raw_req.size()) {
        const int r = send(s, raw_req.data() + sent, static_cast<int>(raw_req.size() - sent), 0);
        if (r <= 0) {
            closesocket(s);
            out_err = "HTTP send failed";
            return false;
        }
        sent += static_cast<size_t>(r);
    }

    std::string raw_resp;
    char buf[4096];
    for (;;) {
        const int n = recv(s, buf, sizeof(buf), 0);
        if (n <= 0) break;
        raw_resp.append(buf, static_cast<size_t>(n));
    }
    closesocket(s);

    const size_t sep = raw_resp.find("\r\n\r\n");
    if (sep == std::string::npos) {
        out_err = "Malformed HTTP response";
        return false;
    }
    const std::string hdr = raw_resp.substr(0, sep);
    out_resp_body = raw_resp.substr(sep + 4u);
    const size_t sp = hdr.find(' ');
    out_status = (sp != std::string::npos) ? std::atoi(hdr.c_str() + sp + 1) : 0;
    return out_status > 0;
}

} // namespace

JsonValue AgentSession::cmd_kitbash_list(const JsonValue& args) {
    ensure_kitbash_initialized();
    const std::string cat_prefix = lower_ascii(args.str("category_prefix"));
    const std::string query = lower_ascii(args.str("query"));
    const bool inc_bounds = args.flag("include_bounds", true);

    JsonValue items = JsonValue::array();
    for (const auto& a : kitbash_.assets()) {
        const std::string cat_low = lower_ascii(a.meta.category_path);
        const std::string name_low = lower_ascii(a.meta.name);
        const std::string id_low = lower_ascii(a.meta.id);
        const std::string desc_low = lower_ascii(a.meta.description);
        if (!cat_prefix.empty() && cat_low.find(cat_prefix) == std::string::npos) continue;
        if (!query.empty()) {
            bool match = (name_low.find(query) != std::string::npos) ||
                         (id_low.find(query) != std::string::npos) ||
                         (cat_low.find(query) != std::string::npos) ||
                         (desc_low.find(query) != std::string::npos);
            if (!match) {
                for (const auto& tg : a.meta.tags) {
                    if (lower_ascii(tg).find(query) != std::string::npos) { match = true; break; }
                }
            }
            if (!match) continue;
        }
        JsonValue jo = JsonValue::object();
        jo.set("id", JsonValue::string(a.meta.id));
        jo.set("name", JsonValue::string(a.meta.name));
        jo.set("category_path", JsonValue::string(a.meta.category_path));
        jo.set("description", JsonValue::string(a.meta.description));
        jo.set("is_builtin", JsonValue::boolean(a.meta.is_builtin));
        jo.set("scale_policy", JsonValue::string(a.meta.scale_policy == doc::KitbashScalePolicy::UniformOnly ? "UniformOnly" : "Free"));
        jo.set("pivot_kind", JsonValue::string(
            a.meta.pivot_kind == doc::KitbashPivotKind::BaseCenter ? "BaseCenter" :
            (a.meta.pivot_kind == doc::KitbashPivotKind::BoundsCenter ? "BoundsCenter" : "MountPlane")));
        jo.set("mount_axis", JsonValue::vec3(a.meta.mount_axis));
        if (inc_bounds) {
            const auto comp = doc::compile_document(a.asset_doc);
            if (comp.has_bounds) {
                const std::array<float, 3> sz{
                    comp.bounds_max[0] - comp.bounds_min[0],
                    comp.bounds_max[1] - comp.bounds_min[1],
                    comp.bounds_max[2] - comp.bounds_min[2]};
                jo.set("size_mm_yup", JsonValue::vec3(sz));
            }
        }
        items.push(std::move(jo));
    }
    JsonValue out = JsonValue::object();
    out.set("ok", JsonValue::boolean(true));
    out.set("count", JsonValue::integer(static_cast<int64_t>(items.arr.size())));
    out.set("assets", std::move(items));
    return out;
}

JsonValue AgentSession::cmd_kitbash_insert(const JsonValue& args) {
    ensure_kitbash_initialized();
    OpenDocEntry* entry = nullptr;
    std::string err;
    if (!get_or_load_doc(args.str("path"), entry, err)) return make_error(err, "not_found");
    const std::string asset_id = args.str("asset_id");
    const int idx = kitbash_.find_index_by_id(asset_id);
    if (idx < 0) return make_error("Unknown kitbash asset_id: " + asset_id, "not_found");

    kitbash::KitbashInsertParams kp{};
    kp.as_new_object = args.flag("as_new_object", true);
    kp.target_object_id = args.u32("target_object_id", 0u);
    kp.after_op_id = args.u32("after_op_id", 0u);
    kp.scale_is_target_mm = args.flag("scale_is_target_mm", false);
    kp.scale_value = args.flt("scale_value", 1.0f);
    kp.bake_scale = args.flag("bake_scale", true);

    const std::string placement = lower_ascii(args.str("placement", "origin"));
    SurfaceProbeHit hit{};
    if (placement == "surface_ray" || placement == "surface_closest") {
        SceneEvalContext eval_ctx;
        eval_ctx.build(entry->doc);
        SurfaceProbeQuery pq{};
        if (const auto* ex = args.get("exclude_object_ids"); ex && ex->is_array()) {
            for (const auto& iv : ex->arr) pq.exclude_object_ids.push_back(iv.as_u32());
        }
        if (placement == "surface_ray") {
            pq.kind = SurfaceProbeQuery::Kind::Ray;
            if (!args.get("ray_origin_yup") || !args.get("ray_origin_yup")->read_vec3(pq.origin_yup) ||
                !args.get("ray_dir_yup") || !args.get("ray_dir_yup")->read_vec3(pq.dir_yup)) {
                return make_error("surface_ray placement requires ray_origin_yup and ray_dir_yup", "invalid_args");
            }
        } else {
            pq.kind = SurfaceProbeQuery::Kind::ClosestPoint;
            if (!args.get("target_hint_yup") || !args.get("target_hint_yup")->read_vec3(pq.point_yup)) {
                return make_error("surface_closest placement requires target_hint_yup", "invalid_args");
            }
        }
        hit = eval_ctx.probe(pq);
        if (!hit.hit) return make_error("Surface probe missed any target surface for kitbash placement", "surface_miss");
        const float embed = args.flt("embed_mm", 0.0f);
        kp.has_surface_hit = true;
        kp.world_normal_yup = hit.normal_yup;
        kp.world_pos_yup = {
            hit.point_yup[0] - hit.normal_yup[0] * embed,
            hit.point_yup[1] - hit.normal_yup[1] * embed,
            hit.point_yup[2] - hit.normal_yup[2] * embed};
    } else if (placement == "world_pose") {
        if (const auto* wp = args.get("world_pos_yup"); wp && wp->read_vec3(kp.world_pos_yup)) {
            if (const auto* wn = args.get("world_normal_yup"); wn && wn->read_vec3(kp.world_normal_yup)) {
                kp.has_surface_hit = true;
            }
        }
    }

    uint32_t out_obj = 0u, out_op = 0u;
    if (!kitbash_.insert_asset(static_cast<size_t>(idx), entry->doc, kp, &out_obj, &out_op, &err)) {
        return make_error(err, "insert_failed");
    }

    if (auto* inserted_obj = doc::find_object(entry->doc, out_obj)) {
        if (kp.as_new_object) {
            if (args.contains("name")) inserted_obj->name = args.str("name");
            if (!kp.has_surface_hit) {
                std::array<float, 3> v{};
                if (const auto* wp = args.get("world_pos_yup"); wp && wp->read_vec3(v)) {
                    inserted_obj->transform.t = yup_to_doc_pos(v, entry->doc.z_up_coords);
                    inserted_obj->has_t = true;
                }
                if (const auto* ev = args.get("euler_deg_yup"); ev && ev->read_vec3(v)) {
                    inserted_obj->transform.r = yup_rot_to_doc(euler_deg_to_basis(v), entry->doc.z_up_coords);
                    inserted_obj->has_r = true;
                }
            }
            if (args.contains("twist_deg")) {
                const float td = args.flt("twist_deg", 0.0f);
                if (std::abs(td) > 1e-4f) {
                    const auto tw = euler_deg_to_basis({0.0f, 0.0f, td});
                    inserted_obj->transform.r = mat3_mul(inserted_obj->transform.r, tw);
                    inserted_obj->has_r = true;
                }
            }
        } else if (args.contains("name")) {
            if (auto* grp = doc::find_group_by_cid(entry->doc, inserted_obj->cid)) {
                if (auto* op = doc::find_op_recursive(grp->ops, out_op)) op->name = args.str("name");
            }
        }
    }

    if (!commit_and_save_doc(*entry, "Insert Kitbash " + asset_id, args.flag("save", true), err)) {
        return make_error(err, "save_error");
    }

    JsonValue out = JsonValue::object();
    out.set("ok", JsonValue::boolean(true));
    out.set("asset_id", JsonValue::string(asset_id));
    out.set("object_id", JsonValue::integer(out_obj));
    out.set("op_id", JsonValue::integer(out_op));
    if (hit.hit) {
        out.set("snapped_pos_yup", JsonValue::vec3(hit.point_yup));
        out.set("snapped_normal_yup", JsonValue::vec3(hit.normal_yup));
        out.set("snapped_target_object_id", JsonValue::integer(hit.object_id));
    }
    return out;
}

JsonValue AgentSession::cmd_kitbash_save(const JsonValue& args) {
    ensure_kitbash_initialized();
    OpenDocEntry* entry = nullptr;
    std::string err;
    if (!get_or_load_doc(args.str("path"), entry, err)) return make_error(err, "not_found");

    doc::SelectionState sel{};
    sel.object_id = args.u32("object_id", 0u);
    sel.op_id = args.u32("op_id", 0u);
    const bool single_op = args.flag("single_op_mode", false);

    doc::KitbashMeta meta{};
    const JsonValue& mj = args.get("meta") ? *args.get("meta") : args;
    meta.id = mj.str("id");
    meta.name = mj.str("name", "CustomPart");
    meta.category_path = mj.str("category_path", "Мои детали");
    meta.description = mj.str("description");
    if (const auto* tj = mj.get("tags"); tj && tj->is_array()) {
        for (const auto& s : tj->arr) meta.tags.push_back(s.as_string());
    }
    if (lower_ascii(mj.str("pivot_kind")) == "boundscenter") meta.pivot_kind = doc::KitbashPivotKind::BoundsCenter;
    else if (lower_ascii(mj.str("pivot_kind")) == "mountplane") meta.pivot_kind = doc::KitbashPivotKind::MountPlane;
    else meta.pivot_kind = doc::KitbashPivotKind::BaseCenter;
    meta.scale_policy = (lower_ascii(mj.str("scale_policy")) == "uniformonly")
        ? doc::KitbashScalePolicy::UniformOnly : doc::KitbashScalePolicy::Free;

    std::string saved_id;
    if (!kitbash_.save_selection_as_asset(entry->doc, sel, single_op, std::move(meta), &saved_id, &err)) {
        return make_error(err, "kitbash_save_failed");
    }
    JsonValue out = JsonValue::object();
    out.set("ok", JsonValue::boolean(true));
    out.set("saved_id", JsonValue::string(saved_id));
    return out;
}

JsonValue AgentSession::cmd_surface_probe(const JsonValue& args) {
    OpenDocEntry* entry = nullptr;
    std::string err;
    if (!get_or_load_doc(args.str("path"), entry, err)) return make_error(err, "not_found");

    const auto* qarr = args.get("queries");
    if (!qarr || !qarr->is_array()) return make_error("queries[] array required", "invalid_args");

    SceneEvalContext eval_ctx;
    eval_ctx.build(entry->doc);

    JsonValue results = JsonValue::array();
    for (const auto& qj : qarr->arr) {
        SurfaceProbeQuery q{};
        const std::string kind = lower_ascii(qj.str("kind", "ray"));
        if (kind == "closest_point") q.kind = SurfaceProbeQuery::Kind::ClosestPoint;
        else if (kind == "sdf_eval") q.kind = SurfaceProbeQuery::Kind::SdfEval;
        else q.kind = SurfaceProbeQuery::Kind::Ray;

        if (const auto* ov = qj.get("origin_yup")) ov->read_vec3(q.origin_yup);
        if (const auto* dv = qj.get("dir_yup")) dv->read_vec3(q.dir_yup);
        if (const auto* pv = qj.get("point_yup")) pv->read_vec3(q.point_yup);
        q.max_dist_mm = qj.flt("max_dist_mm", 8000.0f);
        q.exclude_op_id = qj.u32("exclude_op_id", 0u);
        if (const auto* ex = qj.get("exclude_object_ids"); ex && ex->is_array()) {
            for (const auto& iv : ex->arr) q.exclude_object_ids.push_back(iv.as_u32());
        }
        const auto h = eval_ctx.probe(q);
        JsonValue hr = JsonValue::object();
        hr.set("hit", JsonValue::boolean(h.hit));
        hr.set("distance_mm", JsonValue::number(h.distance_mm));
        hr.set("signed_distance_mm", JsonValue::number(h.signed_distance_mm));
        hr.set("point_yup", JsonValue::vec3(h.point_yup));
        hr.set("normal_yup", JsonValue::vec3(h.normal_yup));
        hr.set("object_id", JsonValue::integer(h.object_id));
        hr.set("op_id", JsonValue::integer(h.op_id));
        hr.set("object_name", JsonValue::string(h.object_name));
        results.push(std::move(hr));
    }
    JsonValue out = JsonValue::object();
    out.set("ok", JsonValue::boolean(true));
    out.set("results", std::move(results));
    return out;
}

JsonValue AgentSession::cmd_qa(const JsonValue& args) {
    OpenDocEntry* entry = nullptr;
    std::string err;
    if (!get_or_load_doc(args.str("path"), entry, err)) return make_error(err, "not_found");

    QaOptions qopt{};
    qopt.floor_y_mm = args.flt("floor_y_mm", 0.0f);
    qopt.floor_tol_mm = args.flt("floor_tol_mm", 1.5f);
    qopt.gap_tol_mm = args.flt("gap_tol_mm", 1.5f);
    qopt.collision_tol_mm = args.flt("collision_tol_mm", 8.0f);
    qopt.samples_per_body = std::clamp(args.u32("samples_per_body", 192u), 32u, 512u);
    qopt.check_tube_endpoints = args.flag("check_tube_endpoints", true);
    qopt.check_mirror_seams = args.flag("check_mirror_seams", true);
    if (const auto* go = args.get("grounded_object_ids"); go && go->is_array()) {
        for (const auto& iv : go->arr) qopt.grounded_object_ids.push_back(iv.as_u32());
    }
    const auto rep = run_studio_qa(entry->doc, qopt);
    return rep.to_json();
}

JsonValue AgentSession::cmd_render(const JsonValue& args) {
    OpenDocEntry* entry = nullptr;
    std::string err;
    if (!get_or_load_doc(args.str("path"), entry, err)) return make_error(err, "not_found");
    const std::string out_dir_str = args.str("out_dir");
    if (out_dir_str.empty()) return make_error("out_dir is required", "invalid_args");
    const auto out_dir = resolve_output_path(out_dir_str);
    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);

    const uint32_t w = std::clamp(args.u32("width", 1024u), 128u, 2048u);
    const uint32_t h = std::clamp(args.u32("height", 1024u), 128u, 2048u);
    const std::string dv_str = lower_ascii(args.str("debug_view", "Shaded"));
    sdf_engine::DebugView dv = sdf_engine::DebugView::Shaded;
    if (dv_str == "clay") dv = sdf_engine::DebugView::Clay;
    else if (dv_str == "normals") dv = sdf_engine::DebugView::Normals;
    else if (dv_str == "pathrender" || dv_str == "path") dv = sdf_engine::DebugView::PathRender;

    const auto compiled = doc::compile_document(entry->doc);
    if (!compiled.has_bounds || compiled.world_edits.empty()) {
        return make_error("Cannot render empty scene", "empty_scene");
    }

    auto& engine = ensure_gpu_engine(w, h);
    const auto sync = engine.apply_compiled_scene(compiled.as_engine_input());
    if (!sync.ok()) return make_error("Engine apply_compiled_scene failed: " + sync.error(), "engine_error");

    std::vector<sdf_engine::MaterialShaderDesc> mdescs;
    mdescs.reserve(entry->doc.materials.size());
    for (const auto& md : entry->doc.materials) mdescs.push_back(material_def_to_desc(md));
    engine.set_materials(mdescs);
    engine.set_debug_view(dv);

    sdf_engine::RenderEnvDesc renv{};
    renv.ground_axis = 1u; // Studio World Y-up
    renv.enable_ground = args.flag("enable_ground", true) ? 1u : 0u;
    renv.auto_ground_z = 0u;
    renv.ground_z_mm = args.flt("floor_y_mm", 0.0f);
    const uint32_t target_spp = std::clamp(args.u32("target_spp", 32u), 1u, 512u);
    const bool want_oidn = args.flag("use_oidn", true);
    renv.target_spp = target_spp;
    renv.use_oidn = want_oidn ? 1u : 0u;
    if (const auto* re = args.get("render_env"); re && re->is_object()) {
        if (re->contains("exposure_ev")) renv.exposure_ev = re->flt("exposure_ev");
        if (re->contains("sun_elevation_deg")) renv.sun_elevation_deg = re->flt("sun_elevation_deg");
        if (re->contains("sun_azimuth_deg")) renv.sun_azimuth_deg = re->flt("sun_azimuth_deg");
        if (re->contains("sun_intensity")) renv.sun_intensity = re->flt("sun_intensity");
        if (re->contains("sky_intensity")) renv.sky_intensity = re->flt("sky_intensity");
        if (re->contains("ibl_intensity")) renv.ibl_intensity = re->flt("ibl_intensity");
        if (re->contains("ibl_rotation_deg")) renv.ibl_rotation_deg = re->flt("ibl_rotation_deg");
        if (re->contains("bounce_gi")) renv.bounce_gi = re->flt("bounce_gi");
        if (re->contains("ground_rough")) renv.ground_rough = re->flt("ground_rough");
        if (const auto* ga = re->get("ground_albedo")) ga->read_vec3(renv.ground_albedo);
    }

    const int ibl_preset = args.int_val("ibl_preset", 0);
    const std::string ibl_custom = args.str("ibl_path");
    std::string ibl_key = ibl_custom.empty() ? ("preset:" + std::to_string(ibl_preset)) : ("file:" + ibl_custom);
    if (ibl_preset > 0 || !ibl_custom.empty()) {
        const auto hp = ibl_custom.empty() ? find_ibl_preset_path(workspace_root_, ibl_preset) : resolve_doc_path(ibl_custom);
        if (!hp.empty() && std::filesystem::exists(hp, ec)) {
            if (gpu_ibl_key_ != hp.generic_string()) {
                std::string ierr;
                if (engine.load_ibl_hdr(hp, &ierr)) gpu_ibl_key_ = hp.generic_string();
            }
            renv.env_mode = 1u;
        }
    }
    engine.set_render_env(renv);

    // Precompute per-object bounds for focus_object_id views
    std::unordered_map<uint32_t, std::pair<std::array<float, 3>, std::array<float, 3>>> obj_bounds;
    for (size_t i = 0; i < compiled.world_edits.size() && i < compiled.pick_map.size(); ++i) {
        const auto& we = compiled.world_edits[i];
        const uint32_t oid = compiled.pick_map[i].object_id;
        if (we.op == sdf_engine::Operation::Difference || we.op == sdf_engine::Operation::Replace) continue;
        try {
            const auto gb = sdf::primitive_bounds(we.type, we.transform, we.params);
            const auto eb = sdf::conservative_influence_bounds(we, gb, 0.0f);
            if (!eb) continue;
            auto it = obj_bounds.find(oid);
            if (it == obj_bounds.end()) {
                obj_bounds[oid] = {{eb->lower[0], eb->lower[1], eb->lower[2]}, {eb->upper[0], eb->upper[1], eb->upper[2]}};
            } else {
                for (int k = 0; k < 3; ++k) {
                    it->second.first[k] = std::min(it->second.first[k], eb->lower[k]);
                    it->second.second[k] = std::max(it->second.second[k], eb->upper[k]);
                }
            }
        } catch (...) {
        }
    }

    struct RenderJob { std::string name; sdf_engine::CameraView cam; };
    std::vector<RenderJob> jobs;
    auto push_preset = [&](const std::string& vname) {
        StudioCamera cam;
        cam.focus_bounds(compiled.bounds_min, compiled.bounds_max);
        if (vname == "turntable_360" || vname == "turntable_6") {
            for (int i = 0; i < 6; ++i) {
                cam.set_pose(cam.target(), float(i) * (2.0f * float(kPi) / 6.0f), 0.30f, cam.distance_mm());
                cam.set_ortho(false);
                jobs.push_back({"turn_" + std::to_string(i * 60) + "deg", cam.to_camera_view(w, h)});
            }
            return;
        }
        const auto tgt = cam.target();
        const float dist = cam.distance_mm();
        if (vname == "front") { cam.set_pose(tgt, 0.0f, 0.0f, dist); cam.set_ortho(true); }
        else if (vname == "back") { cam.set_pose(tgt, float(kPi), 0.0f, dist); cam.set_ortho(true); }
        else if (vname == "right") { cam.set_pose(tgt, 0.5f * float(kPi), 0.0f, dist); cam.set_ortho(true); }
        else if (vname == "left") { cam.set_pose(tgt, -0.5f * float(kPi), 0.0f, dist); cam.set_ortho(true); }
        else if (vname == "top") { cam.set_pose(tgt, 0.0f, 1.52f, dist); cam.set_ortho(true); }
        else if (vname == "bottom") { cam.set_pose(tgt, 0.0f, -1.52f, dist); cam.set_ortho(true); }
        else if (vname == "iso_front_left") { cam.set_pose(tgt, -0.68f, 0.38f, dist); }
        else if (vname == "iso_back_left") { cam.set_pose(tgt, -2.46f, 0.36f, dist); }
        else if (vname == "iso_back_right") { cam.set_pose(tgt, 2.46f, 0.36f, dist); }
        else { cam.set_pose(tgt, 0.68f, 0.38f, dist); }
        jobs.push_back({vname, cam.to_camera_view(w, h)});
    };

    if (const auto* va = args.get("views"); va && va->is_array() && !va->arr.empty()) {
        for (size_t vi = 0; vi < va->arr.size(); ++vi) {
            const auto& v = va->arr[vi];
            if (v.is_string()) {
                push_preset(lower_ascii(v.as_string()));
            } else if (v.is_object()) {
                const std::string jname = v.str("name", "view_" + std::to_string(vi));
                if (v.contains("focus_object_id")) {
                    const uint32_t foid = v.u32("focus_object_id");
                    auto it = obj_bounds.find(foid);
                    auto bpair = (it != obj_bounds.end()) ? it->second : std::make_pair(compiled.bounds_min, compiled.bounds_max);
                    StudioCamera cam;
                    cam.focus_bounds(bpair.first, bpair.second);
                    const float yaw = v.flt("yaw_deg", 35.0f) * float(kDegToRad);
                    const float pitch = v.flt("pitch_deg", 20.0f) * float(kDegToRad);
                    const float ds = std::clamp(v.flt("dist_scale", 1.15f), 0.35f, 5.0f);
                    cam.set_pose(cam.target(), yaw, pitch, cam.distance_mm() * ds);
                    cam.set_ortho(v.flag("ortho", false));
                    jobs.push_back({jname, cam.to_camera_view(w, h)});
                } else if (v.contains("eye_yup") && v.contains("target_yup")) {
                    std::array<float, 3> eye{}, tgt{};
                    v.get("eye_yup")->read_vec3(eye);
                    v.get("target_yup")->read_vec3(tgt);
                    jobs.push_back({jname, look_at_camera_view(
                        eye, tgt, v.flt("fov_deg", 40.0f), v.flag("ortho", false), v.flt("ortho_half_h", 0.0f), w, h)});
                } else {
                    push_preset(jname);
                }
            }
        }
    } else {
        push_preset("iso_front_right");
    }

    JsonValue renders = JsonValue::array();
    std::vector<std::vector<uint8_t>> captured_frames;
    bool oidn_ran = false;
    bool oidn_avail = engine.oidn_available();
    std::string oidn_stat = engine.oidn_status();
    uint32_t last_spp = 0u;

    for (const auto& job : jobs) {
        engine.set_camera(job.cam);
        engine.reset_path_accumulation();
        engine.render(w, h);
        engine.converge(w, h, 48);
        if (dv == sdf_engine::DebugView::PathRender) {
            uint32_t guard = 0u;
            while (engine.path_sample_count() < target_spp && guard < target_spp + 64u) {
                engine.render(w, h);
                ++guard;
            }
            if (want_oidn && oidn_avail) {
                std::string oerr;
                oidn_ran = engine.run_oidn_denoise(&oerr) || oidn_ran;
            }
        } else {
            engine.render(w, h);
        }
        engine.wait_idle();
        std::vector<uint8_t> rgba;
        engine.readback_frame(&rgba);
        const auto st = engine.stats();
        last_spp = st.path_spp;

        const auto fpath = out_dir / (job.name + ".png");
        if (!write_rgba_png_file(fpath, w, h, rgba, &err)) return make_error(err, "png_write_failed");
        captured_frames.push_back(std::move(rgba));

        JsonValue jr = JsonValue::object();
        jr.set("name", JsonValue::string(job.name));
        jr.set("path", JsonValue::string(fpath.generic_string()));
        jr.set("width", JsonValue::integer(w));
        jr.set("height", JsonValue::integer(h));
        jr.set("path_spp", JsonValue::integer(st.path_spp));
        jr.set("oidn_applied", JsonValue::boolean(st.oidn_applied));
        jr.set("render_gpu_ms", JsonValue::number(st.render_gpu_ms));
        renders.push(std::move(jr));
    }

    std::string sheet_path;
    if (args.flag("make_contact_sheet", true) && captured_frames.size() > 1u) {
        const size_t n = captured_frames.size();
        const size_t cols = (n <= 2u) ? n : ((n <= 4u) ? 2u : 3u);
        const size_t rows = (n + cols - 1u) / cols;
        const uint32_t tw = std::min<uint32_t>(w, 512u);
        const uint32_t th = (tw * h) / w;
        const uint32_t pad = 8u;
        const uint32_t sw = static_cast<uint32_t>(cols) * (tw + pad) + pad;
        const uint32_t sh = static_cast<uint32_t>(rows) * (th + pad) + pad;
        std::vector<uint8_t> sheet(size_t(sw) * sh * 4u, 22u);
        for (size_t idx = 0; idx < size_t(sw) * sh; ++idx) sheet[idx * 4u + 3u] = 255u;

        for (size_t vi = 0; vi < n; ++vi) {
            const size_t c = vi % cols;
            const size_t r = vi / cols;
            const uint32_t ox = pad + static_cast<uint32_t>(c) * (tw + pad);
            const uint32_t oy = pad + static_cast<uint32_t>(r) * (th + pad);
            const auto& src = captured_frames[vi];
            for (uint32_t y = 0; y < th; ++y) {
                const uint32_t sy = (y * h) / th;
                for (uint32_t x = 0; x < tw; ++x) {
                    const uint32_t sx = (x * w) / tw;
                    const size_t si = (size_t(sy) * w + sx) * 4u;
                    const size_t di = (size_t(oy + y) * sw + (ox + x)) * 4u;
                    sheet[di + 0u] = src[si + 0u];
                    sheet[di + 1u] = src[si + 1u];
                    sheet[di + 2u] = src[si + 2u];
                    sheet[di + 3u] = 255u;
                }
            }
        }
        const auto sp = out_dir / "contact_sheet.png";
        if (write_rgba_png_file(sp, sw, sh, sheet, &err)) sheet_path = sp.generic_string();
    }

    JsonValue out = JsonValue::object();
    out.set("ok", JsonValue::boolean(true));
    out.set("debug_view", JsonValue::string(dv_str));
    out.set("oidn_available", JsonValue::boolean(oidn_avail));
    out.set("oidn_status", JsonValue::string(oidn_stat));
    out.set("oidn_applied", JsonValue::boolean(oidn_ran));
    out.set("last_path_spp", JsonValue::integer(last_spp));
    out.set("renders", std::move(renders));
    if (!sheet_path.empty()) out.set("contact_sheet_path", JsonValue::string(sheet_path));
    return out;
}

JsonValue AgentSession::cmd_export_obj(const JsonValue& args) {
    OpenDocEntry* entry = nullptr;
    std::string err;
    if (!get_or_load_doc(args.str("path"), entry, err)) return make_error(err, "not_found");
    const std::string obj_str = args.str("out_obj_path");
    if (obj_str.empty()) return make_error("out_obj_path is required", "invalid_args");
    const auto out_obj = resolve_output_path(obj_str);
    std::error_code ec;
    if (out_obj.has_parent_path()) std::filesystem::create_directories(out_obj.parent_path(), ec);

    const auto comp = doc::compile_document(entry->doc);
    sdf_engine::ExportObjOptions opts{};
    opts.spacing_mm = std::clamp(args.flt("spacing_mm", 0.35f), 0.05f, 5.0f);
    opts.qef_lambda = std::clamp(args.flt("qef_lambda", 0.01f), 0.0f, 10.0f);
    opts.max_triangles = std::clamp(args.u32("max_triangles", 20000000u), 1000u, 20000000u);
    opts.write_normals = args.flag("write_normals", true);

    const auto res = sdf_engine::export_program_to_obj(
        comp.world_edits, comp.instructions, out_obj.string(), opts, comp.contours);
    if (!res.ok()) return make_error(res.error(), "export_obj_failed");

    const auto& st = res.value();
    JsonValue out = JsonValue::object();
    out.set("ok", JsonValue::boolean(true));
    out.set("out_obj_path", JsonValue::string(out_obj.generic_string()));
    out.set("vertex_count", JsonValue::integer(static_cast<int64_t>(st.vertex_count)));
    out.set("triangle_count", JsonValue::integer(static_cast<int64_t>(st.triangle_count)));
    out.set("total_wall_ms", JsonValue::number(st.total_wall_ms));
    return out;
}

JsonValue AgentSession::cmd_hot_reload(const JsonValue& args) {
    const std::string raw_path = args.str("path");
    if (raw_path.empty()) return make_error("path is required", "invalid_args");
    const auto doc_path = resolve_doc_path(raw_path);

    uint16_t port = static_cast<uint16_t>(args.u32("port", 0u));
    uint32_t target_pid = args.u32("pid", 0u);
    std::string token = args.str("token");

    const auto inst_dir = [&]() -> std::filesystem::path {
        if (const char* env_d = std::getenv("SDF_LIVE_INSTANCES_DIR")) {
            if (env_d[0] != '\0') return std::filesystem::path(env_d);
        }
        return workspace_root_ / ".work" / "live_instances";
    }();

    if (port == 0u || token.empty()) {
        std::error_code ec;
        struct LiveCandidate { std::filesystem::path reg_path; uint32_t pid = 0; uint16_t port = 0; std::string token; std::string doc_path; };
        std::vector<LiveCandidate> cands;
        if (std::filesystem::exists(inst_dir, ec)) {
            for (const auto& de : std::filesystem::directory_iterator(inst_dir, ec)) {
                if (!de.is_regular_file() || de.path().extension() != ".json") continue;
                std::ifstream f(de.path(), std::ios::binary);
                if (!f) continue;
                std::string txt((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
                JsonValue rj;
                if (!parse_json(txt, rj)) continue;
                LiveCandidate lc{};
                lc.reg_path = de.path();
                lc.pid = rj.u32("pid", 0u);
                lc.port = static_cast<uint16_t>(rj.u32("port", 0u));
                lc.token = rj.str("token");
                lc.doc_path = rj.str("doc_path");
                if (lc.port == 0u || lc.token.empty()) continue;
                if (target_pid != 0u && lc.pid != target_pid) continue;
                cands.push_back(std::move(lc));
            }
        }
        if (cands.empty()) {
            return make_error("No running SDF-Studio live instance found in " + inst_dir.string(), "no_live_studio");
        }
        // Prefer instance matching this doc_path if multiple are running, else probe status to prune stale ones
        const std::string want_norm = lower_ascii(doc_path.generic_string());
        std::sort(cands.begin(), cands.end(), [&](const LiveCandidate& a, const LiveCandidate& b) {
            return (lower_ascii(a.doc_path) == want_norm) > (lower_ascii(b.doc_path) == want_norm);
        });
        for (const auto& c : cands) {
            int st_code = 0;
            std::string rb, serr;
            if (http_request_loopback(c.port, "GET", "/live/status", "", "", st_code, rb, serr) && st_code == 200) {
                port = c.port;
                token = c.token;
                target_pid = c.pid;
                break;
            } else {
                std::filesystem::remove(c.reg_path, ec);
            }
        }
    }
    if (port == 0u) return make_error("Found only stale SDF-Studio registry files; no live GUI listening", "no_live_studio");

    JsonValue req = JsonValue::object();
    req.set("path", JsonValue::string(doc_path.generic_string()));
    req.set("preserve_camera", JsonValue::boolean(!args.flag("refocus_camera", false)));
    req.set("preserve_selection", JsonValue::boolean(args.flag("preserve_selection", true)));
    req.set("force_if_dirty", JsonValue::boolean(args.flag("force_if_dirty", false)));

    int http_code = 0;
    std::string resp_body, herr;
    if (!http_request_loopback(port, "POST", "/live/reload", token, dump_json(req), http_code, resp_body, herr)) {
        return make_error("Hot reload request failed: " + herr, "ipc_error");
    }
    JsonValue rj;
    if (parse_json(resp_body, rj)) {
        rj.set("http_status", JsonValue::integer(http_code));
        rj.set("studio_pid", JsonValue::integer(target_pid));
        rj.set("studio_port", JsonValue::integer(port));
        return rj;
    }
    JsonValue out = JsonValue::object();
    out.set("ok", JsonValue::boolean(http_code == 200));
    out.set("http_status", JsonValue::integer(http_code));
    out.set("raw_response", JsonValue::string(resp_body));
    return out;
}

JsonValue AgentSession::cmd_worker_control(const JsonValue& args) {
    const std::string act = lower_ascii(args.str("action", "status"));
    if (act == "release_gpu") release_gpu();
    JsonValue out = JsonValue::object();
    out.set("ok", JsonValue::boolean(true));
    out.set("action", JsonValue::string(act));
    out.set("gpu_initialized", JsonValue::boolean(gpu_engine_ != nullptr));
    out.set("cached_doc_count", JsonValue::integer(static_cast<int64_t>(docs_.size())));
    out.set("kitbash_ready", JsonValue::boolean(kitbash_ready_));
    if (act == "shutdown") out.set("should_exit", JsonValue::boolean(true));
    return out;
}

} // namespace sdf_studio::agent
