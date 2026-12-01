#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "edit_demo_window.h"
#include "edit_demo_capture.h"
#include "edit_demo_scene.h"
#include "engine.h"

#include <windowsx.h>
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <vector>

namespace edit_demo {
namespace {
using Clock = std::chrono::steady_clock;

using FnGetPointerInfo = BOOL(WINAPI*)(UINT32, POINTER_INFO*);
using FnGetPointerPenInfoHistory = BOOL(WINAPI*)(UINT32, UINT32*, POINTER_PEN_INFO*);

struct PenApi {
    FnGetPointerInfo get_pointer_info = nullptr;
    FnGetPointerPenInfoHistory get_pen_history = nullptr;
    PenApi() {
        if (HMODULE u32 = GetModuleHandleW(L"user32.dll")) {
            get_pointer_info = reinterpret_cast<FnGetPointerInfo>(GetProcAddress(u32, "GetPointerInfo"));
            get_pen_history = reinterpret_cast<FnGetPointerPenInfoHistory>(GetProcAddress(u32, "GetPointerPenInfoHistory"));
        }
    }
};
const PenApi& pen_api() {
    static PenApi api;
    return api;
}

double ms(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

sdf_engine::EditDesc to_desc(const sdf_engine::Edit& e) {
    sdf_engine::EditDesc d{};
    d.type = e.type;
    d.op = e.op;
    d.blend = e.blend;
    d.blend_radius_k = e.blend_radius_k;
    d.transform = e.transform;
    std::memcpy(d.params, e.params, sizeof(d.params));
    return d;
}

struct View {
    EditDemoScene scene;
    std::unique_ptr<sdf_engine::Engine> engine;
    std::vector<sdf_engine::EditID> edit_ids;
    std::vector<sdf_engine::Edit> synced_edits;
    std::vector<uint8_t> matcap = EditDemoScene::matcap();
    uint32_t width = frame_width;
    uint32_t height = frame_height;
    uint32_t debug_mode = static_cast<uint32_t>(sdf_engine::DebugView::Clay);
    bool dirty = true, geometry_changed = true, control = false, rotating = false, dragging = false;
    bool sculpt_mode = false, drawing_stroke = false;
    std::vector<sdf_engine::StrokeSample> pending_stroke_samples;
    float stroke_plane_z = 3.2f;
    int last_x{}, last_y{};
    uint32_t revision{}, index{};
    std::optional<Clock::time_point> input_time, edit_time;

    void set_title(HWND window) const {
        const wchar_t* dbg = L"Clay";
        switch (static_cast<sdf_engine::DebugView>(debug_mode)) {
        case sdf_engine::DebugView::Bricks: dbg = L"Bricks"; break;
        case sdf_engine::DebugView::Levels: dbg = L"Levels"; break;
        case sdf_engine::DebugView::Steps: dbg = L"Steps"; break;
        case sdf_engine::DebugView::ErrorVsOracle: dbg = L"ErrorVsOracle"; break;
        case sdf_engine::DebugView::Normals: dbg = L"Normals"; break;
        case sdf_engine::DebugView::FrameBricks: dbg = L"FrameBricks"; break;
        default: break;
        }
        wchar_t title[256];
        std::swprintf(title, 256,
                      L"SDF-Studio LOD (%ux%u) | %ls | %ls | %ls | ЛКМ/Перо: %ls  ПКМ: орбита  S: кисть  C: фаска  1-7: виды  Ctrl+Z: отмена",
                      width, height,
                      sculpt_mode ? L"Кисть" : (scene.selected() ? L"Вырез" : L"Пластина"),
                      scene.chamfer() ? L"Фаска: ВКЛ" : L"Фаска: ВЫКЛ",
                      dbg,
                      sculpt_mode ? L"лепка" : L"тащить");
        SetWindowTextW(window, title);
    }

    sdf_engine::StrokeSample sample_from_screen(HWND window, float sx, float sy, float radius_mm) const {
        RECT client{};
        GetClientRect(window, &client);
        const unsigned cw = std::max<unsigned>(1u, static_cast<unsigned>(client.right));
        const unsigned ch = std::max<unsigned>(1u, static_cast<unsigned>(client.bottom));
        const float px = sx * (float(width) / float(cw));
        const float py = sy * (float(height) / float(ch));
        const auto basis = scene.camera_basis(width, height);
        const float nx = 2.0f * (px + 0.5f) / float(width) - 1.0f;
        const float ny = 1.0f - 2.0f * (py + 0.5f) / float(height);
        const std::array<float, 3> ro{
            basis.eye[0] + basis.right[0] * (nx * basis.proj_scale_x) + basis.up[0] * (ny * basis.proj_scale_y),
            basis.eye[1] + basis.right[1] * (nx * basis.proj_scale_x) + basis.up[1] * (ny * basis.proj_scale_y),
            basis.eye[2] + basis.right[2] * (nx * basis.proj_scale_x) + basis.up[2] * (ny * basis.proj_scale_y),
        };
        const float denom = std::abs(basis.forward[2]) > 0.05f ? basis.forward[2] : (basis.forward[2] >= 0.0f ? 0.05f : -0.05f);
        const float t = (stroke_plane_z - ro[2]) / denom;
        LARGE_INTEGER qpc{};
        QueryPerformanceCounter(&qpc);
        sdf_engine::StrokeSample s{};
        s.position = sdf_engine::float3(ro[0] + t * basis.forward[0], ro[1] + t * basis.forward[1], stroke_plane_z);
        s.radius_mm = radius_mm;
        s.timestamp_qpc = static_cast<uint64_t>(qpc.QuadPart);
        return s;
    }

    void changed(bool edit, Clock::time_point input) {
        if (!input_time) input_time = input;
        if (edit) {
            if (!edit_time) edit_time = input;
            geometry_changed = true;
            ++revision;
        }
        dirty = true;
    }

    void frame(HWND window, const Display& display, BenchGpuBudget* budget, const std::filesystem::path& capture) {
        const auto start = Clock::now();
        Capture meta{};
        meta.width = width; meta.height = height;
        const bool want_capture = !capture.empty();
        if (!engine) {
            sdf_engine::Engine::CreateParams ep{};
            ep.initial_width = width;
            ep.initial_height = height;
            ep.min_coarse_level = 4;
            ep.max_coarse_level = 5;
            ep.max_coarse_bricks = 16384;
            ep.coarse_domain_pad_mm = 2.0f;
            ep.max_bake_per_frame = 512;
            ep.wait_on_edit_sync = want_capture;
            ep.non_blocking_frames = !want_capture;
            ep.diagnostic_capture = false;
            ep.d3d12_device = display.device;
            ep.d3d12_queue = display.queue;
            ep.dxgi_swapchain = display.swapchain;
            ep.gpu_budget = budget;
            engine = std::make_unique<sdf_engine::Engine>(ep);
            engine->set_matcap(matcap);
            for (const auto& e : scene.edits()) {
                const auto res = engine->add_edit(to_desc(e));
                if (!res.ok()) throw std::runtime_error("EditDemo add_edit failed: " + res.error());
                edit_ids.push_back(res.value());
                synced_edits.push_back(e);
            }
            engine->flush();
            const auto est = engine->stats();
            meta.scene_update_ms = ms(start);
            meta.upload_gpu_ms = est.bake_gpu_ms;
        } else if (geometry_changed) {
            if (!pending_stroke_samples.empty() && engine->has_active_stroke()) {
                engine->add_stroke_samples(pending_stroke_samples);
                pending_stroke_samples.clear();
                engine->flush();
            }
            const auto edits = scene.edits();
            bool patched = false;
            for (size_t i = 0; i < edits.size() && i < edit_ids.size(); ++i) {
                if (std::memcmp(&edits[i], &synced_edits[i], sizeof(sdf_engine::Edit)) != 0) {
                    const auto res = engine->modify_edit(edit_ids[i], to_desc(edits[i]));
                    if (!res.ok()) throw std::runtime_error("EditDemo modify_edit failed: " + res.error());
                    synced_edits[i] = edits[i];
                    patched = true;
                }
            }
            if (patched) {
                engine->flush();
            }
            const auto est = engine->stats();
            meta.scene_update_ms = ms(start);
            meta.upload_gpu_ms = est.invalidate_gpu_ms + est.bake_gpu_ms;
        }

        const auto basis = scene.camera_basis(width, height);
        sdf_engine::CameraView cam{};
        cam.ortho = true;
        cam.eye = basis.eye;
        cam.right = basis.right;
        cam.up = basis.up;
        cam.forward = basis.forward;
        cam.near_t = 0.0f;
        cam.far_t = 128.0f;
        cam.proj_scale_x = basis.proj_scale_x;
        cam.proj_scale_y = basis.proj_scale_y;
        cam.lod_scale = 1.0f;
        cam.allow_void_solid = true;
        const bool is_err_view = (debug_mode == static_cast<uint32_t>(sdf_engine::DebugView::ErrorVsOracle));
        cam.run_error_pass = (!want_capture && is_err_view);
        cam.error_full_frame = false;
        engine->set_camera(cam);
        engine->set_debug_view(static_cast<sdf_engine::DebugView>(debug_mode));

        if (want_capture) {
            engine->converge(width, height, 64);
        }

        engine->render(width, height);
        const auto fstats = engine->stats();
        if (want_capture && is_err_view) {
            engine->run_error_sweep_16();
        }
        if (!want_capture || !is_err_view) {
            engine->present();
        }
        const auto pstats = engine->stats();

        std::vector<uint8_t> pixels;
        if (want_capture) {
            engine->readback_frame(&pixels);
        }

        meta.render_gpu_ms = fstats.evict_gpu_ms + fstats.render_gpu_ms + fstats.stream_gpu_ms +
                             (is_err_view ? pstats.error_gpu_ms : 0.0);
        meta.present_copy_gpu_ms = pstats.present_gpu_ms;
        meta.frame_wall_ms = ms(start);
        if (edit_time) meta.edit_to_ready_ms = ms(*edit_time);
        if (input_time) meta.input_to_ready_ms = ms(*input_time);
        const auto cut = scene.cut_position();
        meta.operation_x = cut[0]; meta.operation_y = cut[1]; meta.selected = scene.selected(); meta.revision = revision;
        meta.yaw = scene.yaw(); meta.pitch = scene.pitch();
        const auto hole = scene.project_on_face(cut[0], cut[1], width, height);
        const auto target = scene.project_on_face(8, 0, width, height);
        meta.hole_pixel_x = int(std::lround(hole[0])); meta.hole_pixel_y = int(std::lround(hole[1]));
        meta.target_pixel_x = int(std::lround(target[0])); meta.target_pixel_y = int(std::lround(target[1]));
        if (want_capture) {
            auto probe = [&](const std::array<float, 2>& point, float& depth, uint32_t& status) {
                const int x = int(std::lround(point[0])), y = int(std::lround(point[1]));
                if (x < 0 || x >= int(width) || y < 0 || y >= int(height)) {
                    status = UINT32_MAX; return;
                }
                const auto pk = engine->pick(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
                if (!pk.ok()) {
                    depth = 0.0f;
                    status = 0u;
                    return;
                }
                const auto& pt = pk.value().point;
                const float vd = (float(pt.x) - basis.eye[0]) * basis.forward[0] +
                                 (float(pt.y) - basis.eye[1]) * basis.forward[1] +
                                 (float(pt.z) - basis.eye[2]) * basis.forward[2];
                depth = vd;
                status = 1u;
            };
            probe(scene.project_on_face(-8, 0, width, height), meta.old_probe_depth, meta.old_probe_status);
            probe(target, meta.target_probe_depth, meta.target_probe_status);
        }
        RECT client{};
        GetClientRect(window, &client);
        meta.viewport_width = client.right; meta.viewport_height = client.bottom;
        if (want_capture) {
            write_capture(capture, index, meta, pixels);
            std::fprintf(stderr,
                         "EDIT_DEMO_FRAME index=%u revision=%u scene_ms=%.3f ready_ms=%.3f gpu_ms=%.3f render_ms=%.3f stream_ms=%.3f evict_ms=%.3f err_ms=%.3f wall_ms=%.3f bakes=%u reqs=%u pend=%u free=%u meta=%u tomb=%u ovf=%u ktop=%u fallback=%d\n",
                         index, revision, meta.scene_update_ms, fstats.edit_to_ready_ms, meta.render_gpu_ms,
                         fstats.render_gpu_ms, fstats.stream_gpu_ms, fstats.evict_gpu_ms,
                         is_err_view ? pstats.error_gpu_ms : 0.0, meta.frame_wall_ms,
                         fstats.accepted_bakes, fstats.raw_requests, fstats.has_pending,
                         fstats.free_slots, fstats.free_meta, fstats.tombstones,
                         fstats.select_overflow, fstats.k_top, fstats.fell_back_to_full ? 1 : 0);
            std::fflush(stderr);
        }
        ++index;
        geometry_changed = false;
        dirty = (!want_capture && (fstats.has_pending != 0u || fstats.accepted_bakes != 0u));
        input_time.reset(); edit_time.reset();
    }
};
}

LRESULT CALLBACK window_proc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_DESTROY) { PostQuitMessage(0); return 0; }
    auto* view = reinterpret_cast<View*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!view) return DefWindowProcW(window, msg, wp, lp);
    const int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
    const auto input = Clock::now();
    RECT area{};
    GetClientRect(window, &area);
    switch (msg) {
    case WM_POINTERDOWN: {
        const UINT32 pid = GET_POINTERID_WPARAM(wp);
        POINTER_INFO pi{};
        if (pen_api().get_pointer_info && pen_api().get_pointer_info(pid, &pi) &&
            pi.pointerType == PT_PEN && view->engine) {
            view->sculpt_mode = true;
            if (!view->engine->has_active_stroke()) {
                sdf_engine::StrokeDesc sd{};
                sd.blend = sdf_engine::BlendMode::Smooth;
                sd.blend_radius_k = 0.6f;
                view->engine->begin_stroke(sd);
            }
            POINT pt = pi.ptPixelLocation;
            ScreenToClient(window, &pt);
            const auto pk = view->engine->pick_surface_fast(
                static_cast<uint32_t>(std::clamp<LONG>(pt.x, 0, std::max<LONG>(1, area.right - 1))),
                static_cast<uint32_t>(std::clamp<LONG>(pt.y, 0, std::max<LONG>(1, area.bottom - 1))));
            view->stroke_plane_z = pk.ok() ? float(pk.value().point.z) : 3.2f;
            float r_mm = 1.2f;
            if (pen_api().get_pen_history) {
                UINT32 hist_cnt = 16;
                std::array<POINTER_PEN_INFO, 16> hist{};
                if (pen_api().get_pen_history(pid, &hist_cnt, hist.data()) && hist_cnt > 0) {
                    for (int i = int(hist_cnt) - 1; i >= 0; --i) {
                        POINT hpt = hist[i].pointerInfo.ptPixelLocation;
                        ScreenToClient(window, &hpt);
                        const float pr = hist[i].pressure > 0 ? (0.35f + 2.5f * (float(hist[i].pressure) / 1024.0f)) : r_mm;
                        view->pending_stroke_samples.push_back(view->sample_from_screen(window, float(hpt.x), float(hpt.y), pr));
                    }
                    view->drawing_stroke = true;
                    view->changed(true, input);
                    SetCapture(window);
                    return 0;
                }
            }
            view->pending_stroke_samples.push_back(view->sample_from_screen(window, float(pt.x), float(pt.y), r_mm));
            view->drawing_stroke = true;
            view->changed(true, input);
            SetCapture(window);
            return 0;
        }
        break;
    }
    case WM_POINTERUPDATE: {
        const UINT32 pid = GET_POINTERID_WPARAM(wp);
        if (view->drawing_stroke && pen_api().get_pen_history) {
            UINT32 hist_cnt = 64;
            std::vector<POINTER_PEN_INFO> hist(hist_cnt);
            if (pen_api().get_pen_history(pid, &hist_cnt, hist.data()) && hist_cnt > 0 &&
                hist[0].pointerInfo.pointerType == PT_PEN) {
                for (int i = int(hist_cnt) - 1; i >= 0; --i) {
                    POINT hpt = hist[i].pointerInfo.ptPixelLocation;
                    ScreenToClient(window, &hpt);
                    const float pr = hist[i].pressure > 0 ? (0.35f + 2.5f * (float(hist[i].pressure) / 1024.0f)) : 1.2f;
                    view->pending_stroke_samples.push_back(view->sample_from_screen(window, float(hpt.x), float(hpt.y), pr));
                }
                view->changed(true, input);
                return 0;
            }
        }
        break;
    }
    case WM_POINTERUP:
        if (view->drawing_stroke && view->engine) {
            if (!view->pending_stroke_samples.empty()) {
                view->engine->add_stroke_samples(view->pending_stroke_samples);
                view->pending_stroke_samples.clear();
            }
            view->engine->end_stroke();
            view->drawing_stroke = false;
            view->changed(true, input);
            if (!view->rotating && GetCapture() == window) ReleaseCapture();
            return 0;
        }
        break;
    case WM_LBUTTONDOWN: {
        if (view->rotating) return 0;
        if (view->sculpt_mode && view->engine) {
            if (!view->engine->has_active_stroke()) {
                sdf_engine::StrokeDesc sd{};
                sd.blend = sdf_engine::BlendMode::Smooth;
                sd.blend_radius_k = 0.6f;
                view->engine->begin_stroke(sd);
            }
            const auto pk = view->engine->pick_surface_fast(
                static_cast<uint32_t>(std::clamp<int>(x, 0, std::max<int>(1, area.right - 1))),
                static_cast<uint32_t>(std::clamp<int>(y, 0, std::max<int>(1, area.bottom - 1))));
            view->stroke_plane_z = pk.ok() ? float(pk.value().point.z) : 3.2f;
            view->pending_stroke_samples.push_back(view->sample_from_screen(window, float(x), float(y), 1.25f));
            view->drawing_stroke = true;
            view->changed(true, input);
            SetCapture(window);
            return 0;
        }
        const bool before = view->scene.selected();
        view->dragging = view->scene.begin_drag(float(x), float(y), area.right, area.bottom);
        if (view->dragging) SetCapture(window);
        if (before != view->scene.selected()) view->set_title(window);
        return 0;
    }
    case WM_RBUTTONDOWN:
        if (!view->dragging && !view->drawing_stroke) {
            view->rotating = true; view->last_x = x; view->last_y = y;
            SetCapture(window);
        }
        return 0;
    case WM_MOUSEMOVE:
        if (view->rotating && (wp & MK_RBUTTON)) {
            if (x != view->last_x || y != view->last_y) {
                view->scene.orbit(x - view->last_x, y - view->last_y);
                view->last_x = x; view->last_y = y; view->changed(false, input);
            }
        } else if (view->drawing_stroke && (wp & MK_LBUTTON)) {
            view->pending_stroke_samples.push_back(view->sample_from_screen(window, float(x), float(y), 1.25f));
            view->changed(true, input);
        } else if (view->dragging && (wp & MK_LBUTTON) && view->scene.drag_to(float(x), float(y), area.right, area.bottom)) {
            view->changed(true, input);
        }
        return 0;
    case WM_LBUTTONUP:
        if (view->drawing_stroke && view->engine) {
            view->pending_stroke_samples.push_back(view->sample_from_screen(window, float(x), float(y), 1.25f));
            view->engine->add_stroke_samples(view->pending_stroke_samples);
            view->pending_stroke_samples.clear();
            view->engine->end_stroke();
            view->drawing_stroke = false;
            view->changed(true, input);
            if (!view->rotating && GetCapture() == window) ReleaseCapture();
            return 0;
        }
        if (view->dragging && view->scene.drag_to(float(x), float(y), area.right, area.bottom)) view->changed(true, input);
        view->scene.end_drag(); view->dragging = false;
        if (!view->rotating && GetCapture() == window) ReleaseCapture();
        return 0;
    case WM_RBUTTONUP:
        view->rotating = false;
        if (!view->dragging && !view->drawing_stroke && GetCapture() == window) ReleaseCapture();
        return 0;
    case WM_CAPTURECHANGED:
        if (view->drawing_stroke && view->engine) {
            view->engine->end_stroke();
            view->pending_stroke_samples.clear();
        }
        view->scene.end_drag(); view->dragging = view->rotating = view->drawing_stroke = false;
        return 0;
    case WM_KILLFOCUS:
        view->control = false; break;
    case WM_KEYDOWN:
        if (wp == VK_CONTROL) view->control = true;
        if (wp == 'Z' && !(lp & (1L << 30)) && (view->control || (GetKeyState(VK_CONTROL) < 0))) {
            if (view->engine && view->engine->can_undo() && view->engine->stroke_count() > 0u) {
                view->engine->undo();
                view->changed(true, input);
                view->set_title(window);
            } else if (view->scene.undo()) {
                view->changed(true, input);
                view->set_title(window);
            }
        }
        if (wp == 'S' && !(lp & (1L << 30))) {
            view->sculpt_mode = !view->sculpt_mode;
            view->set_title(window);
        }
        if (wp == 'C' && !(lp & (1L << 30))) {
            view->scene.toggle_chamfer();
            view->changed(true, input);
            view->set_title(window);
        }
        if (wp >= '1' && wp <= '7' && !(lp & (1L << 30))) {
            view->debug_mode = uint32_t(wp - '1');
            view->changed(false, input);
            view->set_title(window);
        }
        if (wp == VK_ESCAPE) DestroyWindow(window);
        return 0;
    case WM_KEYUP:
        if (wp == VK_CONTROL) view->control = false;
        return 0;
    case WM_PAINT:
        ValidateRect(window, nullptr); return 0;
    }
    return DefWindowProcW(window, msg, wp, lp);
}

int run_window(HWND window, Display display, const std::filesystem::path& capture,
               BenchGpuBudget* capture_budget, const Options& options) {
    if (!capture.empty()) {
        std::filesystem::create_directories(capture);
        if (!std::filesystem::is_empty(capture)) throw std::runtime_error("Capture directory must be empty");
    }
    View view;
    view.width = options.width;
    view.height = options.height;
    if (options.chamfer) view.scene.set_chamfer(true);
    SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&view));
    view.set_title(window);
    ShowWindow(window, SW_SHOWNORMAL);
    UpdateWindow(window);
    for (;;) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) return static_cast<int>(msg.wParam);
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
        if (!view.dirty || IsIconic(window)) { WaitMessage(); continue; }
        view.frame(window, display, capture_budget, capture);
    }
}
}
