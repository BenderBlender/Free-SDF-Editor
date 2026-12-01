#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "studio_app.h"
#include "studio_host.h"
#include "studio_live_server.h"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

bool write_ppm_rgba(const std::filesystem::path& path, const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h) {
    if (rgba.size() < size_t(w) * h * 4u) return false;
    std::filesystem::create_directories(path.parent_path());
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    char hdr[64];
    const int n = std::snprintf(hdr, sizeof(hdr), "P6\n%u %u\n255\n", w, h);
    f.write(hdr, n);
    std::vector<uint8_t> rgb(size_t(w) * h * 3u);
    for (size_t i = 0; i < size_t(w) * h; ++i) {
        rgb[i * 3 + 0] = rgba[i * 4 + 0];
        rgb[i * 3 + 1] = rgba[i * 4 + 1];
        rgb[i * 3 + 2] = rgba[i * 4 + 2];
    }
    f.write(reinterpret_cast<const char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
    return f.good();
}

} // namespace

int WINAPI WinMain(HINSTANCE /*hInstance*/, HINSTANCE /*hPrevInstance*/, LPSTR /*lpCmdLine*/, int /*nCmdShow*/) {
    try {
        sdf_studio::StudioHostOptions opts{};
        int smoke_frames = 0;
        std::string dump_path;
        std::string load_path;
        std::string creature_name;
        std::string pose_name = "rest";
        sdf_engine::DebugView init_view = sdf_engine::DebugView::Clay;
        int select_obj_idx = -1;
        bool init_shape_mode = false;
        bool init_sculpt = false;
        bool no_dialogs = false;
        bool force_allow_dialogs = false;
        bool no_live_server = false;
        uint16_t live_port = 8795u;
        std::string live_instances_dir;
        sdf_studio::GizmoTool init_gizmo = sdf_studio::GizmoTool::Composite;

        int argc = __argc;
        char** argv = __argv;
        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "--hidden") {
                opts.visible = false;
            } else if (arg == "--debug-d3d") {
                opts.enable_debug_layer = true;
            } else if (arg == "--width" && i + 1 < argc) {
                opts.width = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
            } else if (arg == "--height" && i + 1 < argc) {
                opts.height = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
            } else if (arg == "--smoke-frames" && i + 1 < argc) {
                smoke_frames = std::atoi(argv[++i]);
                opts.vsync = false;
            } else if (arg == "--dump" && i + 1 < argc) {
                dump_path = argv[++i];
            } else if (arg == "--load" && i + 1 < argc) {
                load_path = argv[++i];
            } else if (arg == "--creature" && i + 1 < argc) {
                creature_name = argv[++i];
            } else if (arg == "--pose" && i + 1 < argc) {
                pose_name = argv[++i];
            } else if (arg == "--select-obj" && i + 1 < argc) {
                select_obj_idx = std::atoi(argv[++i]);
            } else if (arg == "--shape-mode") {
                init_shape_mode = true;
            } else if (arg == "--sculpt") {
                init_sculpt = true;
            } else if (arg == "--no-dialogs") {
                no_dialogs = true;
            } else if (arg == "--allow-dialogs") {
                force_allow_dialogs = true;
            } else if (arg == "--no-live-server") {
                no_live_server = true;
            } else if (arg == "--live-port" && i + 1 < argc) {
                live_port = static_cast<uint16_t>(std::strtoul(argv[++i], nullptr, 10));
            } else if (arg == "--live-instances-dir" && i + 1 < argc) {
                live_instances_dir = argv[++i];
            } else if (arg == "--gizmo" && i + 1 < argc) {
                const std::string g = argv[++i];
                if (g == "rotate") init_gizmo = sdf_studio::GizmoTool::Rotate;
                else if (g == "scale") init_gizmo = sdf_studio::GizmoTool::Scale;
                else if (g == "translate" || g == "move") init_gizmo = sdf_studio::GizmoTool::Translate;
                else init_gizmo = sdf_studio::GizmoTool::Composite;
            } else if (arg == "--shaded") {
                init_view = sdf_engine::DebugView::Shaded;
            } else if (arg == "--view" && i + 1 < argc) {
                const std::string v = argv[++i];
                if (v == "normals") init_view = sdf_engine::DebugView::Normals;
                else if (v == "bricks") init_view = sdf_engine::DebugView::Bricks;
                else if (v == "levels") init_view = sdf_engine::DebugView::Levels;
                else if (v == "steps") init_view = sdf_engine::DebugView::Steps;
                else if (v == "framebricks" || v == "baked") init_view = sdf_engine::DebugView::FrameBricks;
                else if (v == "error") init_view = sdf_engine::DebugView::ErrorVsOracle;
                else if (v == "shaded") init_view = sdf_engine::DebugView::Shaded;
            }
        }

        sdf_studio::StudioHost host(opts);
        sdf_studio::StudioApp app(host);
        if (no_dialogs || ((smoke_frames > 0 || !opts.visible) && !force_allow_dialogs)) {
            app.set_os_dialogs_disabled(true);
        }
        if (!load_path.empty()) {
            std::string err;
            if (!app.load_document_file(load_path, &err)) {
                std::fprintf(stderr, "SDF-Studio failed to load '%s': %s\n", load_path.c_str(), err.c_str());
                return 2;
            }
        } else if (!creature_name.empty()) {
            sdf_studio::rig::CreatureTemplate tmpl = sdf_studio::rig::CreatureTemplate::Gibbon;
            if (!sdf_studio::rig::template_from_name(creature_name, &tmpl)) {
                app.build_creature_from_text(creature_name);
            } else {
                app.build_creature_from_template(tmpl, pose_name);
            }
        }
        if (select_obj_idx >= 0 && select_obj_idx < static_cast<int>(app.document().objects.size())) {
            app.select_object(app.document().objects[static_cast<size_t>(select_obj_idx)].id, 0);
        }
        app.set_shape_mode(init_shape_mode);
        app.gizmo().set_tool(init_gizmo);
        app.set_debug_view(init_view);
        if (init_sculpt) {
            app.pen_machine().config().enabled = true;
        }

        sdf_studio::StudioLiveServer live_server;
        if (smoke_frames == 0 && !no_live_server) {
            live_server.start(app, live_port, live_instances_dir);
        }

        int frame_idx = 0;
        while (host.poll_events()) {
            live_server.pump();
            if (init_sculpt && frame_idx == 2) {
                const auto vp = app.last_viewport_rect();
                if (vp.valid()) {
                    std::vector<sdf_studio::input::PenPointerEvent> demo_ev;
                    const float x0 = vp.x + vp.w * 0.44f;
                    const float y0 = vp.y + vp.h * 0.44f;
                    const float x1 = vp.x + vp.w * 0.56f;
                    const float y1 = vp.y + vp.h * 0.52f;
                    for (int k = 0; k <= 32; ++k) {
                        const float u = float(k) / 32.0f;
                        const auto kind = (k == 0)
                            ? sdf_studio::input::PenPointerEvent::Kind::Down
                            : (k == 32 ? sdf_studio::input::PenPointerEvent::Kind::Up
                                       : sdf_studio::input::PenPointerEvent::Kind::Move);
                        const float p = 0.35f + 0.55f * std::sin(3.14159f * u);
                        demo_ev.push_back({kind, 77u, x0 + (x1 - x0) * u,
                                           y0 + (y1 - y0) * u + 10.0f * std::sin(6.28318f * u),
                                           p, false, false, host.qpc_now() + uint64_t(k) * 1000ull});
                    }
                    app.process_pen_events(demo_ev, false);
                }
            }
            const bool want_capture = (smoke_frames > 0 && !dump_path.empty() && frame_idx == smoke_frames - 1);
            std::vector<uint8_t> captured;
            uint32_t cap_w = 0, cap_h = 0;
            if (want_capture) {
                app.tick_frame(true, true, [&](const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h) {
                    captured = rgba;
                    cap_w = w;
                    cap_h = h;
                });
                write_ppm_rgba(dump_path, captured, cap_w, cap_h);
            } else {
                app.tick_frame(smoke_frames > 0, false);
            }

            ++frame_idx;
            if (smoke_frames > 0 && frame_idx >= smoke_frames) {
                break;
            }
        }
        host.wait_gpu_idle();
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "SDF-Studio fatal error: %s\n", e.what());
        return 1;
    }
}
