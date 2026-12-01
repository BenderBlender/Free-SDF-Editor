#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "agent/agent_json.h"
#include "agent/agent_session.h"
#include "agent/qa_inspector.h"
#include "doc/mcsg_codec.h"
#include "studio_app.h"
#include "studio_host.h"
#include "studio_live_server.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <future>
#include <string>

using namespace sdf_studio::agent;

namespace {

std::filesystem::path make_temp_agent_dir(const std::string& tag) {
    const std::filesystem::path dir =
        std::filesystem::path(SDF_WORK_TMP_DIR) / ("test_agent_" + tag);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    return dir;
}

std::string http_post_raw(uint16_t port,
                          const std::string& path,
                          const std::string& token,
                          const std::string& extra_hdr,
                          const std::string& body,
                          int& out_code) {
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    addr.sin_port = htons(port);
    REQUIRE(connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0);
    std::string req = "POST " + path + " HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port) + "\r\n";
    if (!token.empty()) req += "X-SDF-Token: " + token + "\r\n";
    req += extra_hdr;
    req += "Content-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
    send(s, req.data(), static_cast<int>(req.size()), 0);
    std::string resp;
    char buf[2048];
    for (;;) {
        const int n = recv(s, buf, sizeof(buf), 0);
        if (n <= 0) break;
        resp.append(buf, static_cast<size_t>(n));
    }
    closesocket(s);
    WSACleanup();
    const size_t sep = resp.find("\r\n\r\n");
    out_code = (sep != std::string::npos) ? std::atoi(resp.c_str() + resp.find(' ') + 1) : 0;
    return (sep != std::string::npos) ? resp.substr(sep + 4u) : resp;
}

} // namespace

TEST_CASE("AgentSession full CAD CRUD, Tube anchor, Kitbash surface snap, Gear & Undo/Redo", "[agent][cpu]") {
    const auto dir = make_temp_agent_dir("crud");
    const auto doc_path = dir / "test_mech.sdfdoc";

    AgentSession sess;
    {
        JsonValue a = JsonValue::object();
        a.set("path", JsonValue::string(doc_path.generic_string()));
        a.set("preset", JsonValue::string("blank"));
        a.set("empty", JsonValue::boolean(true));
        const auto r = sess.dispatch("studio_doc_create", a);
        REQUIRE(r.flag("ok"));
        REQUIRE(r.i64("object_count") == 0);
    }

    uint32_t base_id = 0, top_id = 0, hose_id = 0, gear_id = 0;
    {
        JsonValue ops = JsonValue::array();
        {
            JsonValue s = JsonValue::object();
            s.set("action", JsonValue::string("create_object"));
            s.set("client_id", JsonValue::string("base"));
            s.set("name", JsonValue::string("BaseFrame"));
            s.set("primitive", JsonValue::string("cube"));
            s.set("size_mm", JsonValue::vec3({80.0f, 20.0f, 60.0f}));
            s.set("pos_yup", JsonValue::vec3({0.0f, 10.0f, 0.0f}));
            ops.push(std::move(s));
        }
        {
            // Subtractive cavity in top center (arch pocket)
            JsonValue s = JsonValue::object();
            s.set("action", JsonValue::string("add_op"));
            s.set("object_ref", JsonValue::string("base"));
            s.set("primitive", JsonValue::string("cube"));
            s.set("mode", JsonValue::string("sub"));
            s.set("paint_cut", JsonValue::boolean(true));
            s.set("rgb", JsonValue::u8_rgb({60, 65, 70}));
            s.set("size_mm", JsonValue::vec3({40.0f, 12.0f, 40.0f}));
            s.set("pos_yup", JsonValue::vec3({0.0f, 16.0f, 0.0f}));
            ops.push(std::move(s));
        }
        {
            JsonValue s = JsonValue::object();
            s.set("action", JsonValue::string("create_object"));
            s.set("client_id", JsonValue::string("turret"));
            s.set("name", JsonValue::string("Turret"));
            s.set("primitive", JsonValue::string("cylinder"));
            s.set("radius_mm", JsonValue::number(18.0));
            s.set("height_mm", JsonValue::number(24.0));
            s.set("pos_yup", JsonValue::vec3({0.0f, 60.0f, 0.0f}));
            ops.push(std::move(s));
        }
        {
            // Align turret neatly on top of base frame with 2 mm seating embed
            JsonValue s = JsonValue::object();
            s.set("action", JsonValue::string("align_to_target"));
            s.set("object_ref", JsonValue::string("turret"));
            s.set("target_ref", JsonValue::string("base"));
            s.set("mode", JsonValue::string("on_top"));
            s.set("gap_mm", JsonValue::number(-2.0));
            ops.push(std::move(s));
        }
        {
            JsonValue s = JsonValue::object();
            s.set("action", JsonValue::string("create_object"));
            s.set("client_id", JsonValue::string("hose"));
            s.set("name", JsonValue::string("HydroHose"));
            s.set("primitive", JsonValue::string("tube"));
            ops.push(std::move(s));
        }
        {
            JsonValue s = JsonValue::object();
            s.set("action", JsonValue::string("create_object"));
            s.set("client_id", JsonValue::string("drive_gear"));
            s.set("name", JsonValue::string("DriveGear"));
            s.set("primitive", JsonValue::string("gear"));
            s.set("pos_yup", JsonValue::vec3({42.0f, 12.0f, 0.0f}));
            s.set("euler_deg_yup", JsonValue::vec3({0.0f, 0.0f, 90.0f}));
            ops.push(std::move(s));
        }
        JsonValue req = JsonValue::object();
        req.set("path", JsonValue::string(doc_path.generic_string()));
        req.set("label", JsonValue::string("Build Base Rig"));
        req.set("operations", std::move(ops));
        const auto r = sess.dispatch("studio_apply_ops", req);
        REQUIRE(r.flag("ok"));
        const auto* idm = r.get("id_map");
        REQUIRE(idm != nullptr);
        base_id = idm->u32("base");
        top_id = idm->u32("turret");
        hose_id = idm->u32("hose");
        gear_id = idm->u32("drive_gear");
        REQUIRE(base_id > 0u);
        REQUIRE(top_id > 0u);
        REQUIRE(hose_id > 0u);
        REQUIRE(gear_id > 0u);
    }

    // Configure GearParams cleanly
    {
        JsonValue req = JsonValue::object();
        req.set("path", JsonValue::string(doc_path.generic_string()));
        req.set("object_id", JsonValue::integer(gear_id));
        JsonValue gp = JsonValue::object();
        gp.set("teeth", JsonValue::integer(14));
        gp.set("pitch_radius_mm", JsonValue::number(11.0));
        gp.set("tooth_height_mm", JsonValue::number(2.2));
        gp.set("thickness_mm", JsonValue::number(6.0));
        gp.set("bore_radius_mm", JsonValue::number(3.0));
        req.set("gear", std::move(gp));
        const auto r = sess.dispatch("studio_op_set_gear", req);
        REQUIRE(r.flag("ok"));
    }

    // Route 3D WireBundle cable with endpoint auto-anchoring onto BaseFrame & Turret
    {
        JsonValue inspect_req = JsonValue::object();
        inspect_req.set("path", JsonValue::string(doc_path.generic_string()));
        inspect_req.set("object_id", JsonValue::integer(hose_id));
        const auto ins = sess.dispatch("studio_doc_open_inspect", inspect_req);
        const uint32_t hose_op = (*ins.get("objects")).arr[0].get("ops")->arr[0].u32("op_id");

        JsonValue pts = JsonValue::array();
        for (const auto& p : {std::array<float,3>{-32.0f, 12.0f, 12.0f},
                              std::array<float,3>{-36.0f, 22.0f, 24.0f},
                              std::array<float,3>{-16.0f, 24.0f, 10.0f}}) {
            JsonValue jp = JsonValue::object();
            jp.set("pos_yup", JsonValue::vec3(p));
            jp.set("radius_mm", JsonValue::number(2.2));
            pts.push(std::move(jp));
        }
        JsonValue a0 = JsonValue::object();
        a0.set("target_object_id", JsonValue::integer(base_id));
        a0.set("hint_world_yup", JsonValue::vec3({-38.0f, 10.0f, 12.0f}));
        a0.set("embed_mm", JsonValue::number(1.2));
        a0.set("auto_fitting_kind", JsonValue::string("HexNut"));

        JsonValue a1 = JsonValue::object();
        a1.set("target_object_id", JsonValue::integer(top_id));
        a1.set("hint_world_yup", JsonValue::vec3({-17.0f, 22.0f, 0.0f}));
        a1.set("embed_mm", JsonValue::number(1.2));
        a1.set("auto_fitting_kind", JsonValue::string("Collar"));

        JsonValue treq = JsonValue::object();
        treq.set("path", JsonValue::string(doc_path.generic_string()));
        treq.set("object_id", JsonValue::integer(hose_id));
        treq.set("op_id", JsonValue::integer(hose_op));
        treq.set("curve_mode", JsonValue::string("CatmullRom"));
        treq.set("struct_mode", JsonValue::string("WireBundle"));
        treq.set("points", std::move(pts));
        treq.set("anchor_start", std::move(a0));
        treq.set("anchor_end", std::move(a1));
        const auto tr = sess.dispatch("studio_tube_edit", treq);
        REQUIRE(tr.flag("ok"));
        REQUIRE(tr.i64("fitting_count") >= 2);
        REQUIRE(tr.flag("curve_is_3d"));
    }

    // List kitbash & insert bolt with CPU SDF surface ray-snap onto BaseFrame side
    std::string bolt_id;
    {
        JsonValue lr = JsonValue::object();
        lr.set("query", JsonValue::string("bolt"));
        const auto lres = sess.dispatch("studio_kitbash_list", lr);
        REQUIRE(lres.flag("ok"));
        REQUIRE(lres.i64("count") >= 1);
        bolt_id = lres.get("assets")->arr[0].str("id");

        JsonValue ireq = JsonValue::object();
        ireq.set("path", JsonValue::string(doc_path.generic_string()));
        ireq.set("asset_id", JsonValue::string(bolt_id));
        ireq.set("placement", JsonValue::string("surface_ray"));
        ireq.set("ray_origin_yup", JsonValue::vec3({0.0f, 10.0f, 80.0f}));
        ireq.set("ray_dir_yup", JsonValue::vec3({0.0f, 0.0f, -1.0f}));
        ireq.set("scale_is_target_mm", JsonValue::boolean(true));
        ireq.set("scale_value", JsonValue::number(8.0));
        ireq.set("embed_mm", JsonValue::number(0.8));
        const auto ires = sess.dispatch("studio_kitbash_insert", ireq);
        REQUIRE(ires.flag("ok"));
        REQUIRE(ires.u32("snapped_target_object_id") == base_id);
    }

    // Run mathematical QA: everything should be grounded & seated with zero floating parts!
    {
        JsonValue qreq = JsonValue::object();
        qreq.set("path", JsonValue::string(doc_path.generic_string()));
        qreq.set("gap_tol_mm", JsonValue::number(2.0));
        const auto qres = sess.dispatch("studio_qa", qreq);
        INFO(dump_json(qres, true));
        REQUIRE(qres.flag("ok"));
        REQUIRE(qres.get("summary")->i64("floating_count") == 0);
        REQUIRE(qres.get("summary")->i64("unseated_tube_endpoint_count") == 0);
        // Verify Turret size matches radius 18 / height 24 (~36x24x36), zero scale leak
        const auto& bodies = qres.get("bodies")->arr;
        REQUIRE(bodies.size() >= 2u);
        for (const auto& b : bodies) {
            if (b.str("label") == "Turret") {
                const auto& bmin = b.get("bounds_min_yup")->arr;
                const auto& bmax = b.get("bounds_max_yup")->arr;
                const double w = bmax[0].as_double() - bmin[0].as_double();
                const double h = bmax[1].as_double() - bmin[1].as_double();
                REQUIRE(w > 34.0);
                REQUIRE(w < 38.0);
                REQUIRE(h > 22.0);
                REQUIRE(h < 26.0);
            }
        }
    }

    // Export OBJ via CPU path (with Contour2D gear)
    {
        const auto obj_out = dir / "test_mech.obj";
        JsonValue ereq = JsonValue::object();
        ereq.set("path", JsonValue::string(doc_path.generic_string()));
        ereq.set("out_obj_path", JsonValue::string(obj_out.generic_string()));
        ereq.set("spacing_mm", JsonValue::number(1.2));
        const auto eres = sess.dispatch("studio_export_obj", ereq);
        REQUIRE(eres.flag("ok"));
        REQUIRE(eres.i64("triangle_count") > 100);
        REQUIRE(std::filesystem::exists(obj_out));
    }
}

TEST_CASE("Studio QA detects cavity floater and unseated tube endpoint", "[agent][qa]") {
    const auto dir = make_temp_agent_dir("qa_fail");
    const auto doc_path = dir / "qa_floater.sdfdoc";

    AgentSession sess;
    {
        JsonValue c = JsonValue::object();
        c.set("path", JsonValue::string(doc_path.generic_string()));
        c.set("preset", JsonValue::string("blank"));
        REQUIRE(sess.dispatch("studio_doc_create", c).flag("ok"));
    }

    JsonValue ops = JsonValue::array();
    {
        // U-shaped hollow shell on floor
        JsonValue s = JsonValue::object();
        s.set("action", JsonValue::string("create_object"));
        s.set("client_id", JsonValue::string("arch"));
        s.set("name", JsonValue::string("ArchShell"));
        s.set("primitive", JsonValue::string("cube"));
        s.set("size_mm", JsonValue::vec3({60.0f, 40.0f, 40.0f}));
        s.set("pos_yup", JsonValue::vec3({0.0f, 20.0f, 0.0f}));
        ops.push(std::move(s));
    }
    {
        JsonValue s = JsonValue::object();
        s.set("action", JsonValue::string("add_op"));
        s.set("object_ref", JsonValue::string("arch"));
        s.set("primitive", JsonValue::string("cube"));
        s.set("mode", JsonValue::string("sub"));
        s.set("size_mm", JsonValue::vec3({42.0f, 28.0f, 50.0f}));
        s.set("pos_yup", JsonValue::vec3({0.0f, 14.0f, 0.0f}));
        ops.push(std::move(s));
    }
    {
        // Small block hovering INSIDE the carved AABB pocket (would look touching by raw AABB, must fail as floating!)
        JsonValue s = JsonValue::object();
        s.set("action", JsonValue::string("create_object"));
        s.set("client_id", JsonValue::string("floater"));
        s.set("name", JsonValue::string("PocketFloater"));
        s.set("primitive", JsonValue::string("cube"));
        s.set("size_mm", JsonValue::vec3({10.0f, 10.0f, 10.0f}));
        s.set("pos_yup", JsonValue::vec3({0.0f, 14.0f, 0.0f}));
        ops.push(std::move(s));
    }

    JsonValue batch = JsonValue::object();
    batch.set("path", JsonValue::string(doc_path.generic_string()));
    batch.set("operations", std::move(ops));
    REQUIRE(sess.dispatch("studio_apply_ops", batch).flag("ok"));

    JsonValue qreq = JsonValue::object();
    qreq.set("path", JsonValue::string(doc_path.generic_string()));
    const auto qres = sess.dispatch("studio_qa", qreq);
    INFO(dump_json(qres, true));
    REQUIRE_FALSE(qres.flag("ok"));
    REQUIRE(qres.get("summary")->i64("floating_count") == 1);
    REQUIRE(qres.get("floating")->arr[0].str("label") == "PocketFloater");
}

TEST_CASE("AgentSession Lazy GPU Render (Shaded + PathRender OIDN) & Live Hot-Reload", "[agent][gpu][live]") {
    const auto dir = make_temp_agent_dir("live_gpu");
    const auto doc_path = dir / "live_scene.sdfdoc";

    AgentSession sess;
    {
        JsonValue c = JsonValue::object();
        c.set("path", JsonValue::string(doc_path.generic_string()));
        c.set("preset", JsonValue::string("probe"));
        REQUIRE(sess.dispatch("studio_doc_create", c).flag("ok"));
    }

    // 1. Render Shaded + PathRender via AgentSession lazy GPU
    {
        JsonValue rr = JsonValue::object();
        rr.set("path", JsonValue::string(doc_path.generic_string()));
        rr.set("out_dir", JsonValue::string((dir / "renders").generic_string()));
        rr.set("debug_view", JsonValue::string("PathRender"));
        rr.set("width", JsonValue::integer(256));
        rr.set("height", JsonValue::integer(256));
        rr.set("target_spp", JsonValue::integer(6));
        rr.set("use_oidn", JsonValue::boolean(true));
        JsonValue views = JsonValue::array();
        views.push(JsonValue::string("iso_front_right"));
        views.push(JsonValue::string("front"));
        rr.set("views", std::move(views));
        const auto res = sess.dispatch("studio_render", rr);
        INFO(dump_json(res, true));
        REQUIRE(res.flag("ok"));
        REQUIRE(res.i64("last_path_spp") >= 6);
        REQUIRE(std::filesystem::exists(dir / "renders" / "iso_front_right.png"));
        REQUIRE(std::filesystem::exists(dir / "renders" / "front.png"));
        REQUIRE(std::filesystem::exists(dir / "renders" / "contact_sheet.png"));
    }
    sess.release_gpu();

    // 2. Test StudioLiveServer hot-reload with CSRF Origin check, Token check, Dirty guard, Camera preservation & Ctrl+Z Undo
    sdf_studio::StudioHostOptions opts{};
    opts.visible = false;
    opts.vsync = false;
    opts.width = 640;
    opts.height = 480;
    sdf_studio::StudioHost host(opts);
    sdf_studio::StudioApp app(host);
    app.set_os_dialogs_disabled(true);
    REQUIRE(app.load_document_file(doc_path));

    sdf_studio::StudioLiveServer srv;
    REQUIRE(srv.start(app, 0u, dir / "live_reg"));
    REQUIRE(std::filesystem::exists(srv.registry_file()));
    const uint16_t port = srv.port();
    const std::string token = srv.token();

    // CSRF Origin rejected (403), invalid token rejected (401)
    int code = 0;
    (void)http_post_raw(port, "/live/reload", token, "Origin: http://evil.local\r\n", "{}", code);
    REQUIRE(code == 403);
    (void)http_post_raw(port, "/live/reload", "bad_token", "", "{}", code);
    REQUIRE(code == 401);

    // Mutate scene on disk externally while GUI has clean camera pose
    const auto cam_before = app.camera();
    app.camera().set_pose({1.0f, 2.0f, 3.0f}, 1.1f, 0.2f, 95.0f);
    const auto saved_cam = app.camera();
    {
        JsonValue ops = JsonValue::array();
        JsonValue s = JsonValue::object();
        s.set("action", JsonValue::string("create_object"));
        s.set("name", JsonValue::string("AddedViaMCP"));
        s.set("primitive", JsonValue::string("sphere"));
        s.set("radius_mm", JsonValue::number(12.0));
        ops.push(std::move(s));
        JsonValue batch = JsonValue::object();
        batch.set("path", JsonValue::string(doc_path.generic_string()));
        batch.set("operations", std::move(ops));
        REQUIRE(sess.dispatch("studio_apply_ops", batch).flag("ok"));
    }

    // Simulate HTTP hot-reload in background while main thread pumps frames
    const size_t obj_before = app.document().objects.size();
    std::string reload_err;
    auto hr_fut = std::async(std::launch::async, [&]() {
        JsonValue hr = JsonValue::object();
        hr.set("path", JsonValue::string(doc_path.generic_string()));
        hr.set("port", JsonValue::integer(port));
        hr.set("token", JsonValue::string(token));
        hr.set("preserve_camera", JsonValue::boolean(true));
        return sess.dispatch("studio_hot_reload", hr);
    });
    for (int f = 0; f < 40; ++f) {
        srv.pump();
        app.tick_frame(false, false);
        if (hr_fut.wait_for(std::chrono::milliseconds(10)) == std::future_status::ready) break;
    }
    const auto hres = hr_fut.get();
    INFO(dump_json(hres, true));
    REQUIRE(hres.flag("ok"));
    REQUIRE(app.document().objects.size() == obj_before + 1u);
    REQUIRE(std::abs(app.camera().distance_mm() - saved_cam.distance_mm()) < 1e-3f);
    REQUIRE(std::abs(app.camera().yaw_rad() - saved_cam.yaw_rad()) < 1e-3f);
    REQUIRE(app.history().can_undo());
    (void)cam_before;

    // Dirty conflict protection (409)
    app.history_mut().commit("Local GUI Move", app.document(), app.selection());
    // Force dirty state by creating new op via history
    auto doc_copy = app.document();
    doc_copy.objects[0].name = "LocallyEdited";
    app.history_mut().commit("Local Edit", doc_copy, app.selection());
    REQUIRE(app.is_dirty());

    auto conflict_fut = std::async(std::launch::async, [&]() {
        JsonValue hr = JsonValue::object();
        hr.set("path", JsonValue::string(doc_path.generic_string()));
        hr.set("port", JsonValue::integer(port));
        hr.set("token", JsonValue::string(token));
        return sess.dispatch("studio_hot_reload", hr);
    });
    for (int f = 0; f < 40; ++f) {
        srv.pump();
        app.tick_frame(false, false);
        if (conflict_fut.wait_for(std::chrono::milliseconds(10)) == std::future_status::ready) break;
    }
    const auto cres = conflict_fut.get();
    REQUIRE_FALSE(cres.flag("ok"));
    REQUIRE(cres.flag("dirty_conflict"));
    REQUIRE(cres.i64("http_status") == 409);

    srv.stop();
}

TEST_CASE("P-043 Direct Agent Folder Hierarchy, World Transform Composition & QA", "[studio_agent][p043]") {
    using namespace sdf_studio::agent;

    AgentSession sess;
    sess.set_workspace_root(std::filesystem::current_path());
    const auto doc_path = std::filesystem::path(".work/tmp/test_p043_agent_hierarchy.sdfdoc");
    std::error_code ec;
    std::filesystem::remove(doc_path, ec);

    JsonValue cr = JsonValue::object();
    cr.set("path", JsonValue::string(doc_path.generic_string()));
    cr.set("preset", JsonValue::string("blank"));
    cr.set("empty", JsonValue::boolean(true));
    cr.set("z_up", JsonValue::boolean(false));
    REQUIRE(sess.dispatch("studio_doc_create", cr).flag("ok"));

    JsonValue ops = JsonValue::array();
    {
        JsonValue f = JsonValue::object();
        f.set("action", JsonValue::string("create_folder"));
        f.set("client_id", JsonValue::string("fld_arm"));
        f.set("name", JsonValue::string("ArmFolder"));
        f.set("pos_yup", JsonValue::vec3({20.0f, 10.0f, 0.0f}));
        f.set("obj_scale", JsonValue::vec3({2.0f, 2.0f, 2.0f}));
        ops.push(std::move(f));
    }
    {
        JsonValue s = JsonValue::object();
        s.set("action", JsonValue::string("create_object"));
        s.set("client_id", JsonValue::string("part_a"));
        s.set("name", JsonValue::string("Forearm"));
        s.set("primitive", JsonValue::string("cube"));
        s.set("parent_ref", JsonValue::string("fld_arm"));
        s.set("pos_yup", JsonValue::vec3({30.0f, 10.0f, 0.0f})); // world_yup -> stored as local +5 inside 2x scaled folder!
        s.set("size_mm", JsonValue::vec3({8.0f, 8.0f, 8.0f}));
        ops.push(std::move(s));
    }
    JsonValue batch = JsonValue::object();
    batch.set("path", JsonValue::string(doc_path.generic_string()));
    batch.set("operations", std::move(ops));
    const auto bres = sess.dispatch("studio_apply_ops", batch);
    INFO(dump_json(bres, true));
    REQUIRE(bres.flag("ok"));
    REQUIRE(bres.get("id_map")->u32("fld_arm") > 0u);
    REQUIRE(bres.get("id_map")->u32("part_a") > 0u);

    JsonValue insp = JsonValue::object();
    insp.set("path", JsonValue::string(doc_path.generic_string()));
    const auto ires = sess.dispatch("studio_doc_open_inspect", insp);
    REQUIRE(ires.flag("ok"));
    REQUIRE(ires.get("objects")->arr.size() == 2u);
    const auto& part = ires.get("objects")->arr[1];
    REQUIRE(part.flag("is_folder") == false);
    REQUIRE(part.u32("parent_id") == bres.get("id_map")->u32("fld_arm"));
    REQUIRE(part.get("pos_yup")->arr[0].as_float() == Catch::Approx(30.0f).margin(0.05f));
    REQUIRE(part.get("local_pos_yup")->arr[0].as_float() == Catch::Approx(5.0f).margin(0.05f));

    JsonValue qreq = JsonValue::object();
    qreq.set("path", JsonValue::string(doc_path.generic_string()));
    const auto qres = sess.dispatch("studio_qa", qreq);
    INFO(dump_json(qres, true));
    REQUIRE(qres.flag("ok"));
}
