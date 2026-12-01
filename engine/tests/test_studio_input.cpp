#include "studio_app.h"
#include "doc/mcsg_codec.h"
#include "doc/scene_document.h"
#include "input/pen_stroke_machine.h"
#include "input/space_nav_hid.h"
#include "bench_guard.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <vector>

namespace {

std::array<uint8_t, 7> make_spacenav_i16_report(uint8_t report_id, int16_t a, int16_t b, int16_t c) {
    auto lo = [](int16_t v) -> uint8_t { return static_cast<uint8_t>(static_cast<uint16_t>(v) & 0xffu); };
    auto hi = [](int16_t v) -> uint8_t { return static_cast<uint8_t>((static_cast<uint16_t>(v) >> 8) & 0xffu); };
    return {report_id, lo(a), hi(a), lo(b), hi(b), lo(c), hi(c)};
}

} // namespace

TEST_CASE("P5.3 SpaceNavHid deterministic binary HID decoder, deadzone, focus gate, and camera", "[sdf_studio][input][p53]") {
    using namespace sdf_studio::input;

    // 1) Report ID 1 (Translation int16) + ID 2 (Rotation int16) + ID 3 (Buttons)
    {
        const auto r1 = make_spacenav_i16_report(1u, 350, -175, 0);
        const auto d1 = decode_spacenav_hid_packet(r1, true, 350.0f);
        REQUIRE(d1.valid);
        REQUIRE(d1.has_translation);
        REQUIRE_FALSE(d1.has_rotation);
        REQUIRE(std::abs(d1.tx - 1.0f) < 1e-5f);
        REQUIRE(std::abs(d1.ty + 0.5f) < 1e-5f);
        REQUIRE(std::abs(d1.tz) < 1e-5f);

        const auto r2 = make_spacenav_i16_report(2u, -350, 140, 350);
        const auto d2 = decode_spacenav_hid_packet(r2, true, 350.0f);
        REQUIRE(d2.valid);
        REQUIRE(d2.has_rotation);
        REQUIRE(std::abs(d2.rx + 1.0f) < 1e-5f);
        REQUIRE(std::abs(d2.ry - 0.4f) < 1e-5f);
        REQUIRE(std::abs(d2.rz - 1.0f) < 1e-5f);

        const std::array<uint8_t, 2> r3{3u, 0x03u};
        const auto d3 = decode_spacenav_hid_packet(r3, true, 350.0f);
        REQUIRE(d3.valid);
        REQUIRE(d3.has_buttons);
        REQUIRE(d3.btn_left);
        REQUIRE(d3.btn_right);
    }

    // 2) Combined 13-byte Report ID 1 (T + R) and signed8 compact format (spacemouse.js)
    {
        std::array<uint8_t, 13> comb{1u, 0x5e, 0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0xa2, 0xfe}; // tx=+350, rz=-350
        const auto dc = decode_spacenav_hid_packet(comb, true, 350.0f);
        REQUIRE(dc.valid);
        REQUIRE(dc.has_translation);
        REQUIRE(dc.has_rotation);
        REQUIRE(std::abs(dc.tx - 1.0f) < 1e-5f);
        REQUIRE(std::abs(dc.rz + 1.0f) < 1e-5f);

        const std::array<uint8_t, 7> s8{
            static_cast<uint8_t>(int8_t(50)), static_cast<uint8_t>(int8_t(-100)), 0u,
            0u, 0u, static_cast<uint8_t>(int8_t(75)), 0u};
        const auto ds = decode_spacenav_hid_packet(s8, false);
        REQUIRE(ds.valid);
        REQUIRE(std::abs(ds.tx - 0.50f) < 1e-5f);
        REQUIRE(std::abs(ds.ty + 1.0f) < 1e-5f);
        REQUIRE(std::abs(ds.rz - 0.75f) < 1e-5f);
    }

    // 3) Deadzone (raw=20 -> 0.057 < 0.06 -> 0), focus-loss zeroing, and StudioCamera 6DoF motion
    {
        SpaceNavHid nav;
        constexpr uint64_t kFreq = 1000000ull;
        const auto dz_pkt = make_spacenav_i16_report(1u, 20, -20, 15);
        REQUIRE(nav.feed_hid_report(dz_pkt, true, 1000ull));
        const auto m_dz = nav.update(0.016f, 2000ull, kFreq, true);
        REQUIRE(m_dz.tx == 0.0f);
        REQUIRE(m_dz.ty == 0.0f);
        REQUIRE(m_dz.tz == 0.0f);
        REQUIRE_FALSE(m_dz.active);

        const auto move_t = make_spacenav_i16_report(1u, 350, 0, -350);
        const auto move_r = make_spacenav_i16_report(2u, 0, 0, 350);
        REQUIRE(nav.feed_hid_report(move_t, true, 5000ull));
        REQUIRE(nav.feed_hid_report(move_r, true, 5000ull));
        const auto m_act = nav.update(0.016f, 6000ull, kFreq, true);
        REQUIRE(m_act.active);
        REQUIRE(m_act.tx > 0.5f);
        REQUIRE(m_act.tz < -0.5f);
        REQUIRE(m_act.rz > 0.5f);

        sdf_studio::StudioCamera cam;
        const auto target0 = cam.target();
        const float yaw0 = cam.yaw_rad();
        REQUIRE(cam.apply_spacenav(m_act.tx, m_act.ty, m_act.tz, m_act.rx, m_act.ry, m_act.rz, 0.05f));
        REQUIRE(cam.target()[0] != target0[0]);
        REQUIRE(cam.yaw_rad() < yaw0);

        // Loss of window focus must immediately zero out motion & clear stale state
        const auto m_unfocused = nav.update(0.016f, 7000ull, kFreq, false);
        REQUIRE_FALSE(m_unfocused.active);
        REQUIRE(m_unfocused.tx == 0.0f);
        REQUIRE(m_unfocused.rz == 0.0f);
    }

    // 4) Usage & known 3Dconnexion VID/PID detection
    REQUIRE(SpaceNavHid::is_supported_usage(0x01u, 0x08u));
    REQUIRE_FALSE(SpaceNavHid::is_supported_usage(0x01u, 0x02u));
    REQUIRE(SpaceNavHid::is_known_vid_pid(0x046Du, 0xC626u));
    REQUIRE(SpaceNavHid::is_known_vid_pid(0x256Fu, 0xC635u));
}

TEST_CASE("P5.3 Simulated 200-sample WM_POINTER Wacom stroke, zero base BVH rebuilds, focus cancel, and 1-step Undo",
          "[sdf_studio][input][p53][hardware]") {
    const int guard_rc = run_guarded_bench([](BenchGpuBudget&) -> int {
        sdf_studio::StudioHostOptions opts{};
        opts.visible = false;
        opts.width = 1280;
        opts.height = 800;
        opts.vsync = false;

        sdf_studio::StudioHost host(opts);
        sdf_studio::StudioApp app(host);

        for (int f = 0; f < 4; ++f) {
            REQUIRE(app.tick_frame(true, true));
        }

        const auto vp = app.last_viewport_rect();
        REQUIRE(vp.valid());
        const size_t base_obj_count = app.document().objects.size();
        const size_t base_op_count = app.document().groups[0].ops.size();
        const size_t base_edits = host.engine().edit_count();
        REQUIRE(base_obj_count >= 1u);
        REQUIRE(base_edits >= 4u);

        // Warm up base BrickProgram once before starting the stroke
        const auto warm_hit = host.engine().pick_surface_fast(
            host.engine().output_width() / 2u, host.engine().output_height() / 2u);
        REQUIRE(warm_hit.ok());
        const uint64_t base_rebuilds_before = host.engine().pick_program_rebuild_count();

        // Enable Sculpt Pen mode & select Chassis [0]
        app.select_object(app.document().objects[0].id, 0);
        auto& pen_cfg = app.pen_machine().config();
        pen_cfg.enabled = true;
        pen_cfg.min_radius_mm = 0.7f;
        pen_cfg.max_radius_mm = 2.4f;
        pen_cfg.blend_k_mm = 1.4f;
        pen_cfg.default_subtract = false;

        std::vector<double> sample_sync_ms;
        sample_sync_ms.reserve(200);

        constexpr int kTotalSamples = 200;
        const float sx0 = vp.x + vp.w * 0.43f;
        const float sy0 = vp.y + vp.h * 0.45f;
        const float sx1 = vp.x + vp.w * 0.57f;
        const float sy1 = vp.y + vp.h * 0.54f;

        for (int i = 0; i < kTotalSamples; ++i) {
            const float u = static_cast<float>(i) / static_cast<float>(kTotalSamples - 1);
            const float cx = sx0 + (sx1 - sx0) * u;
            const float cy = sy0 + (sy1 - sy0) * u + 12.0f * std::sin(6.283185f * u);
            const float pressure = 0.30f + 0.65f * std::sin(3.141592f * std::clamp(u, 0.05f, 0.95f));
            const auto kind = (i == 0)
                ? sdf_studio::input::PenPointerEvent::Kind::Down
                : ((i + 1 == kTotalSamples)
                       ? sdf_studio::input::PenPointerEvent::Kind::Up
                       : sdf_studio::input::PenPointerEvent::Kind::Move);

            sdf_studio::input::PenPointerEvent ev{
                kind, 42u, cx, cy, pressure, false, false,
                host.qpc_now() + static_cast<uint64_t>(i) * 4000ull};
            const auto fin = app.process_pen_events(std::span<const sdf_studio::input::PenPointerEvent>(&ev, 1u), false);

            if (i == 0) {
                REQUIRE(host.engine().has_active_stroke());
                REQUIRE(app.pen_machine().is_capturing());
            }
            if (i > 0 && i + 1 < kTotalSamples) {
                REQUIRE(host.engine().has_active_stroke());
                if (i % 4 == 0) {
                    host.engine().flush();
                    sample_sync_ms.push_back(host.engine().stats().edit_to_ready_ms);
                    REQUIRE(host.engine().pick_program_rebuild_count() == base_rebuilds_before);
                }
            }
            if (i + 1 == kTotalSamples) {
                REQUIRE(fin.finished);
                REQUIRE(fin.committed);
                REQUIRE(fin.engine_segments > 8u);
                REQUIRE_FALSE(host.engine().has_active_stroke());
            }
        }

        // Verify average GPU edit_to_ready_ms during 200-sample stroke <= 3.0 ms and ZERO base BVH rebuilds
        REQUIRE_FALSE(sample_sync_ms.empty());
        const double avg_ms =
            std::accumulate(sample_sync_ms.begin(), sample_sync_ms.end(), 0.0) /
            static_cast<double>(sample_sync_ms.size());
        INFO("200-sample WM_POINTER stroke: avg edit_to_ready_ms=" << avg_ms
             << " rebuilds_before=" << base_rebuilds_before
             << " rebuilds_during_last=" << host.engine().pick_program_rebuild_count());
        REQUIRE(avg_ms <= 3.0);

        // Verify SceneDocument received 1 'stroke' CsgOpNode and round-trips through .sdfdoc
        REQUIRE(app.document().groups[0].ops.size() == base_op_count + 1u);
        const auto& stroke_op = app.document().groups[0].ops.back();
        REQUIRE(stroke_op.type == "stroke");
        REQUIRE(stroke_op.stroke_samples.size() > 8u);
        REQUIRE(app.history().undo_count() == 1u);

        const std::string saved_sdfdoc = sdf_studio::doc::serialize_sdfdoc(app.document());
        auto parsed_res = sdf_studio::doc::parse_mcsg_or_sdfdoc(saved_sdfdoc);
        REQUIRE(parsed_res.ok);
        REQUIRE(parsed_res.doc.groups[0].ops.back().stroke_samples.size() == stroke_op.stroke_samples.size());

        // Single Ctrl+Z Undo removes the entire 200-sample stroke in 1 step!
        REQUIRE(app.undo());
        REQUIRE(app.document().groups[0].ops.size() == base_op_count);
        REQUIRE(host.engine().edit_count() == base_edits);
        REQUIRE(app.history().undo_count() == 0u);
        REQUIRE(app.history().redo_count() == 1u);

        // Interruption / focus-loss test: start subtract stroke (Alt/barrel) and force interrupt via ui_blocking
        for (int k = 0; k < 25; ++k) {
            const float u = static_cast<float>(k) / 24.0f;
            sdf_studio::input::PenPointerEvent ev{
                k == 0 ? sdf_studio::input::PenPointerEvent::Kind::Down
                       : sdf_studio::input::PenPointerEvent::Kind::Move,
                99u,
                sx0 + (sx1 - sx0) * u,
                sy0 + (sy1 - sy0) * 0.5f,
                0.70f,
                true, // eraser / barrel button -> sub
                false,
                host.qpc_now() + static_cast<uint64_t>(k) * 4000ull};
            app.process_pen_events(std::span<const sdf_studio::input::PenPointerEvent>(&ev, 1u), false);
        }
        REQUIRE(host.engine().has_active_stroke());

        // Simulate WM_KILLFOCUS / popup UI stealing capture
        sdf_studio::input::PenPointerEvent cancel_ev{
            sdf_studio::input::PenPointerEvent::Kind::Move, 99u, sx1, sy0, 0.70f, true, false, host.qpc_now()};
        const auto fin_cancel = app.process_pen_events(
            std::span<const sdf_studio::input::PenPointerEvent>(&cancel_ev, 1u), true);
        REQUIRE(fin_cancel.finished);
        REQUIRE(fin_cancel.committed);
        REQUIRE_FALSE(host.engine().has_active_stroke());
        REQUIRE_FALSE(app.pen_machine().is_capturing());
        REQUIRE(app.document().groups[0].ops.back().mode == "sub");
        REQUIRE(app.tick_frame(true, false));
        REQUIRE(host.debug_error_and_warning_count() == 0ull);
        return 0;
    });
    REQUIRE(guard_rc == 0);
}

TEST_CASE("P-039 Pen air-click guard, allow_air_sculpt toggle and paint hit requirement",
          "[sdf_studio][input][p039][hardware]") {
    const int guard_rc = run_guarded_bench([](BenchGpuBudget&) -> int {
        sdf_studio::StudioHostOptions opts{};
        opts.visible = false;
        opts.width = 1280;
        opts.height = 800;
        opts.vsync = false;

        sdf_studio::StudioHost host(opts);
        sdf_studio::StudioApp app(host);
        for (int f = 0; f < 4; ++f) {
            REQUIRE(app.tick_frame(true, true));
        }

        const auto vp = app.last_viewport_rect();
        REQUIRE(vp.valid());
        const size_t base_op_count = app.document().groups[0].ops.size();

        // Pick a guaranteed empty-sky pixel near top-left of viewport (away from BaseBlock & HUD)
        const float sky_x = vp.x + 24.0f;
        const float sky_y = vp.y + 90.0f;
        uint32_t sky_px = 0u, sky_py = 0u;
        REQUIRE(sdf_studio::viewport_to_engine_pixel(
            vp, host.engine().output_width(), host.engine().output_height(), sky_x, sky_y, sky_px, sky_py));
        REQUIRE_FALSE(host.engine().pick_surface_fast(sky_px, sky_py).ok());

        app.select_object(app.document().objects[0].id, 0);
        auto& pc = app.pen_machine().config();
        pc.enabled = true;
        pc.allow_air_sculpt = false;
        pc.paint_only = false;

        // 1) Accidental single click (or even drag) starting in empty sky with allow_air_sculpt == false -> rejected
        sdf_studio::input::PenPointerEvent air_down{
            sdf_studio::input::PenPointerEvent::Kind::Down, 201u, sky_x, sky_y, 0.65f, false, false, host.qpc_now()};
        const auto fin_d = app.process_pen_events(std::span<const sdf_studio::input::PenPointerEvent>(&air_down, 1u), false);
        REQUIRE(fin_d.missed_surface);
        REQUIRE_FALSE(fin_d.committed);
        REQUIRE_FALSE(host.engine().has_active_stroke());
        REQUIRE_FALSE(app.pen_machine().is_capturing());
        sdf_studio::input::PenPointerEvent air_up{
            sdf_studio::input::PenPointerEvent::Kind::Up, 201u, sky_x + 2.0f, sky_y + 2.0f, 0.65f, false, false, host.qpc_now()};
        const auto fin_u = app.process_pen_events(std::span<const sdf_studio::input::PenPointerEvent>(&air_up, 1u), false);
        REQUIRE_FALSE(fin_u.committed);
        REQUIRE(app.document().groups[0].ops.size() == base_op_count);

        // 2) Even with allow_air_sculpt == true, a single mid-air tap without drag (<4px) is canceled cleanly
        pc.allow_air_sculpt = true;
        sdf_studio::input::PenPointerEvent tap_ev[2] = {
            {sdf_studio::input::PenPointerEvent::Kind::Down, 202u, sky_x, sky_y, 0.65f, false, false, host.qpc_now()},
            {sdf_studio::input::PenPointerEvent::Kind::Up, 202u, sky_x + 1.0f, sky_y + 1.0f, 0.65f, false, false, host.qpc_now() + 2000ull},
        };
        const auto fin_tap = app.process_pen_events(tap_ev, false);
        REQUIRE(fin_tap.finished);
        REQUIRE_FALSE(fin_tap.committed);
        REQUIRE(fin_tap.missed_surface);
        REQUIRE_FALSE(host.engine().has_active_stroke());
        REQUIRE(app.document().groups[0].ops.size() == base_op_count);

        // 3) With allow_air_sculpt == true and intentional drag (>= 24px), free-air stroke commits
        std::vector<sdf_studio::input::PenPointerEvent> air_drag;
        for (int i = 0; i <= 10; ++i) {
            const float u = static_cast<float>(i) / 10.0f;
            const auto k = (i == 0) ? sdf_studio::input::PenPointerEvent::Kind::Down
                         : (i == 10 ? sdf_studio::input::PenPointerEvent::Kind::Up
                                    : sdf_studio::input::PenPointerEvent::Kind::Move);
            air_drag.push_back({k, 203u, sky_x + 32.0f * u, sky_y + 12.0f * u, 0.65f, false, false,
                                host.qpc_now() + static_cast<uint64_t>(i) * 2000ull});
        }
        const auto fin_drag = app.process_pen_events(air_drag, false);
        REQUIRE(fin_drag.committed);
        REQUIRE(app.document().groups[0].ops.size() == base_op_count + 1u);

        // 4) Paint-only mode ALWAYS ignores empty-air clicks even if allow_air_sculpt == true
        // Use a fresh empty-sky coordinate away from the free-air stroke deposited in step 3
        const float sky2_x = vp.x + 24.0f;
        const float sky2_y = vp.y + 220.0f;
        uint32_t sky2_px = 0u, sky2_py = 0u;
        REQUIRE(sdf_studio::viewport_to_engine_pixel(
            vp, host.engine().output_width(), host.engine().output_height(), sky2_x, sky2_y, sky2_px, sky2_py));
        REQUIRE_FALSE(host.engine().pick_surface_fast(sky2_px, sky2_py).ok());

        pc.paint_only = true;
        const uint32_t stamps_before = host.engine().paint_stamp_count();
        sdf_studio::input::PenPointerEvent p_ev[2] = {
            {sdf_studio::input::PenPointerEvent::Kind::Down, 204u, sky2_x, sky2_y, 0.70f, false, false, host.qpc_now()},
            {sdf_studio::input::PenPointerEvent::Kind::Up, 204u, sky2_x + 25.0f, sky2_y, 0.70f, false, false, host.qpc_now() + 2000ull},
        };
        const auto fin_p = app.process_pen_events(p_ev, false);
        REQUIRE_FALSE(fin_p.committed);
        REQUIRE(fin_p.missed_surface);
        REQUIRE(host.engine().paint_stamp_count() == stamps_before);

        REQUIRE(host.debug_error_and_warning_count() == 0ull);
        return 0;
    });
    REQUIRE(guard_rc == 0);
}
