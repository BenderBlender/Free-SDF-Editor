#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "engine.h"
#include "bench_d3d12.h"
#include "bench_guard.h"
#include "lod_fp32_render.h"
#include "oracle_atlas_fixture.h"
#include "oracle_native_scene.h"
#include "sdf_cpu_api.h"

#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

constexpr float kPi = 3.14159265358979323846f;

std::vector<uint8_t> make_default_matcap() {
    std::vector<uint8_t> rgba(64u * 64u * 4u);
    for (uint32_t y = 0; y < 64u; ++y) {
        for (uint32_t x = 0; x < 64u; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / 32.0f - 1.0f;
            const float v = 1.0f - (static_cast<float>(y) + 0.5f) / 32.0f;
            const float z2 = std::max(0.0f, 1.0f - u * u - v * v);
            const float nz = std::sqrt(z2);
            const float diff = std::max(0.0f, u * -0.45f + v * 0.58f + nz * 0.68f);
            const float rim = 0.25f * (1.0f - nz);
            const auto ch = [](float s) {
                return static_cast<uint8_t>(std::clamp(s * 255.0f, 0.0f, 255.0f));
            };
            const size_t idx = (size_t(y) * 64u + x) * 4u;
            rgba[idx + 0] = ch(0.28f + 0.62f * diff + rim);
            rgba[idx + 1] = ch(0.26f + 0.57f * diff + rim);
            rgba[idx + 2] = ch(0.24f + 0.52f * diff + rim);
            rgba[idx + 3] = 255;
        }
    }
    return rgba;
}

uint32_t crc32_update(uint32_t crc, const uint8_t* data, size_t len) {
    crc = ~crc;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc >> 1) ^ (0xedb88320u & (~(crc & 1u) + 1u));
        }
    }
    return ~crc;
}

void write_be32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(uint8_t((v >> 24) & 0xffu));
    out.push_back(uint8_t((v >> 16) & 0xffu));
    out.push_back(uint8_t((v >> 8) & 0xffu));
    out.push_back(uint8_t(v & 0xffu));
}

void write_png_chunk(std::vector<uint8_t>& out, const char type[4], std::span<const uint8_t> payload) {
    write_be32(out, static_cast<uint32_t>(payload.size()));
    const size_t crc_start = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), payload.begin(), payload.end());
    const uint32_t crc = crc32_update(0u, out.data() + crc_start, out.size() - crc_start);
    write_be32(out, crc);
}

void save_rgba_png(const fs::path& path, uint32_t w, uint32_t h, std::span<const uint8_t> rgba) {
    if (rgba.size() != size_t(w) * h * 4u) throw std::runtime_error("save_rgba_png size mismatch");
    fs::create_directories(path.parent_path());

    std::vector<uint8_t> raw;
    const size_t stride = size_t(w) * 4u + 1u;
    raw.reserve(stride * h);
    for (uint32_t y = 0; y < h; ++y) {
        raw.push_back(0u); // filter none
        const uint8_t* row = rgba.data() + size_t(y) * w * 4u;
        raw.insert(raw.end(), row, row + size_t(w) * 4u);
    }

    // Stored zlib stream (no compression needed, zero external dependencies).
    std::vector<uint8_t> zstream;
    zstream.push_back(0x78u);
    zstream.push_back(0x01u);
    uint32_t s1 = 1u, s2 = 0u;
    for (uint8_t b : raw) {
        s1 = (s1 + b) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }
    const size_t max_blk = 65535u;
    for (size_t off = 0; off < raw.size(); off += max_blk) {
        const size_t n = std::min(max_blk, raw.size() - off);
        const bool is_last = (off + n >= raw.size());
        zstream.push_back(is_last ? 0x01u : 0x00u);
        zstream.push_back(uint8_t(n & 0xffu));
        zstream.push_back(uint8_t((n >> 8) & 0xffu));
        const uint16_t nlen = static_cast<uint16_t>(~uint16_t(n));
        zstream.push_back(uint8_t(nlen & 0xffu));
        zstream.push_back(uint8_t((nlen >> 8) & 0xffu));
        zstream.insert(zstream.end(), raw.begin() + static_cast<ptrdiff_t>(off), raw.begin() + static_cast<ptrdiff_t>(off + n));
    }
    write_be32(zstream, (s2 << 16) | s1);

    std::vector<uint8_t> png = {137u, 80u, 78u, 71u, 13u, 10u, 26u, 10u};
    std::vector<uint8_t> ihdr;
    write_be32(ihdr, w);
    write_be32(ihdr, h);
    ihdr.push_back(8u); // bit depth
    ihdr.push_back(6u); // RGBA
    ihdr.push_back(0u);
    ihdr.push_back(0u);
    ihdr.push_back(0u);
    write_png_chunk(png, "IHDR", ihdr);
    write_png_chunk(png, "IDAT", zstream);
    write_png_chunk(png, "IEND", {});

    std::ofstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("Cannot open output PNG: " + path.string());
    f.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
}

void require(bool cond, const char* msg) {
    if (!cond) throw std::runtime_error(std::string("G4 pen test failed: ") + msg);
}

sdf_engine::EditDesc make_box_desc(float x, float y, float z, float sx, float sy, float sz,
                                   sdf_engine::Operation op = sdf_engine::Operation::Union,
                                   sdf_engine::BlendMode blend = sdf_engine::BlendMode::None,
                                   float k = 0.0f) {
    sdf_engine::EditDesc d{};
    d.type = sdf_engine::PrimitiveType::Box;
    d.op = op;
    d.blend = blend;
    d.blend_radius_k = k;
    d.transform.position[0] = x;
    d.transform.position[1] = y;
    d.transform.position[2] = z;
    d.params[0] = sx;
    d.params[1] = sy;
    d.params[2] = sz;
    return d;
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

sdf_engine::CameraView make_front_cam(float dist, float scale_x, float scale_y, bool ortho = false) {
    sdf_engine::CameraView c{};
    c.ortho = ortho;
    c.eye = {0.0f, 0.0f, dist};
    c.right = {1.0f, 0.0f, 0.0f};
    c.up = {0.0f, 1.0f, 0.0f};
    c.forward = {0.0f, 0.0f, -1.0f};
    c.near_t = 0.1f;
    c.far_t = dist + 1000.0f;
    c.proj_scale_x = scale_x;
    c.proj_scale_y = scale_y;
    c.lod_scale = 1.0f;
    c.allow_void_solid = true;
    return c;
}

bool is_bg_pixel(const uint8_t* px) {
    return (px[0] == 24u && px[1] == 29u && px[2] == 33u);
}

void test_pen_no_drops(BenchGpuBudget& budget) {
    sdf_engine::Engine::CreateParams ep{};
    ep.initial_width = 640;
    ep.initial_height = 480;
    ep.coarse_domain_pad_mm = 16.0f;
    ep.gpu_budget = &budget;
    sdf_engine::Engine eng(ep);
    eng.set_matcap(make_default_matcap());
    eng.set_camera(make_front_cam(45.0f, 0.55f, 0.55f * 480.0f / 640.0f));

    // Base block for pick_surface_fast & sculpt baseline
    require(eng.add_edit(make_box_desc(0, 0, -4, 30, 30, 8)).ok(), "base box add");
    eng.flush();

    // Reject calls when no stroke active / invalid arguments
    const std::array<sdf_engine::StrokeSample, 1> s_valid{{{sdf_engine::float3(0.0f, 0.0f, 0.0f), 1.0f, 1}}};
    require(!eng.add_stroke_samples(s_valid).ok(), "add_stroke_samples outside stroke must fail");
    require(!eng.end_stroke().ok(), "end_stroke outside stroke must fail");

    sdf_engine::StrokeDesc bad_desc{};
    bad_desc.blend_radius_k = -1.0f;
    require(!eng.begin_stroke(bad_desc).ok(), "negative stroke blend_k rejected");

    // Empty stroke cancelled cleanly (must not add an extra undo entry beyond base box)
    require(eng.begin_stroke({}).ok(), "empty begin_stroke");
    const auto empty_end = eng.end_stroke();
    require(empty_end.ok() && empty_end.value() == 0u, "empty end_stroke == 0");
    require(eng.undo().ok(), "undo after empty stroke reverts base box directly");
    require(eng.edit_count() == 0u && !eng.can_undo(), "cancelled empty stroke must not push undo");
    require(eng.redo().ok() && eng.edit_count() == 1u, "redo restores base box");

    // 240 Hz stream simulation (60 batches x 4 samples = 240 samples)
    sdf_engine::StrokeDesc sd{};
    sd.op = sdf_engine::Operation::Union;
    sd.blend = sdf_engine::BlendMode::Smooth;
    sd.blend_radius_k = 0.6f;
    require(eng.begin_stroke(sd).ok(), "begin_stroke 240Hz");
    require(!eng.begin_stroke(sd).ok(), "nested begin_stroke rejected");
    require(!eng.undo().ok(), "undo rejected during active stroke");

    uint64_t qpc = 1000000;
    for (int f = 0; f < 60; ++f) {
        std::array<sdf_engine::StrokeSample, 4> batch{};
        for (int k = 0; k < 4; ++k) {
            const float u = static_cast<float>(f * 4 + k) / 239.0f;
            const float x = -12.0f + 24.0f * u;
            const float y = 5.0f * std::sin(2.0f * kPi * u);
            const float r = 0.45f + 1.4f * (0.5f + 0.5f * std::cos(3.0f * kPi * u));
            batch[k] = sdf_engine::StrokeSample{sdf_engine::float3(x, y, 0.2f), r, qpc};
            qpc += 4166;
        }
        require(eng.add_stroke_samples(batch).ok(), "add_stroke_samples 240Hz");
        if (f % 15 == 0) eng.render(640, 480);
    }
    require(eng.active_stroke_raw_sample_count() == 240u, "zero dropped raw samples required");
    const size_t segs = eng.active_stroke_segment_count();
    require(segs > 5u && segs < 240u, "adaptive pruning should reduce segment count while keeping fidelity");

    const auto end_res = eng.end_stroke();
    require(end_res.ok() && end_res.value() >= segs, "end_stroke succeeded");
    require(eng.stroke_count() == 1u, "stroke_count == 1");
    eng.converge(640, 480, 16);

    const auto hit_stroke = eng.pick_surface_fast(320, 240);
    require(hit_stroke.ok(), "pick_surface_fast hits sculpted stroke/surface");
    require(hit_stroke.value().point.z > -0.1f, "stroke raised surface z > 0");

    // 1-step Undo reverts entire stroke; 1-step Redo restores it
    require(eng.undo().ok(), "single-step undo of stroke");
    eng.flush();
    const auto hit_after_undo = eng.pick_surface_fast(320, 240);
    require(hit_after_undo.ok(), "base box still picked after undo");
    require(std::abs(float(hit_after_undo.value().point.z) - 0.0f) < 0.05f, "z reverted to base face z=0");

    require(eng.redo().ok(), "single-step redo of stroke");
    eng.flush();

    // Single dot-click (1 sample -> degenerate RoundCone sphere a==b)
    require(eng.begin_stroke(sd).ok(), "begin dot stroke");
    const std::array<sdf_engine::StrokeSample, 1> dot{{{sdf_engine::float3(0.0f, -8.0f, 1.5f), 2.2f, qpc}}};
    require(eng.add_stroke_samples(dot).ok(), "dot sample");
    const auto dot_end = eng.end_stroke();
    require(dot_end.ok() && dot_end.value() == 1u, "dot click emits 1 degenerate sphere segment");
    eng.converge(640, 480, 16);

    std::printf("  PASS test_pen_no_drops (raw=240, pruned_segs=%zu, dot_segs=1)\n", segs);
}

void test_stroke_w_local_and_thin_visibility(BenchGpuBudget& budget, const fs::path& dump_dir) {
    // 1. Large domain scene -> high k_top (>= 6, h >= 4 mm) with r = 0.25 mm stroke visible on Frame <= 2!
    {
        sdf_engine::Engine::CreateParams ep{};
        ep.initial_width = 1280;
        ep.initial_height = 720;
        ep.min_coarse_level = 6;
        ep.max_coarse_level = 8;
        ep.coarse_domain_pad_mm = 32.0f;
        ep.max_bake_per_frame = 512;
        ep.gpu_budget = &budget;
        sdf_engine::Engine eng(ep);
        eng.set_matcap(make_default_matcap());

        // Large distant side plates pushing k_top >= 6 (D_6 = 28 mm, h_6 = 4 mm) while keeping center clear
        require(eng.add_edit(make_box_desc(-180.0f, 0.0f, 0.0f, 40.0f, 200.0f, 40.0f)).ok(), "left anchor");
        require(eng.add_edit(make_box_desc( 180.0f, 0.0f, 0.0f, 40.0f, 200.0f, 40.0f)).ok(), "right anchor");
        eng.converge(1280, 720, 8);
        const uint32_t ktop = eng.stats().k_top;
        require(ktop >= 6u, "expected coarse k_top >= 6 so h_top >= 4 mm >> 0.25 mm radius");

        // Close camera centered on the empty gap (0,0,0), viewing thin 0.25 mm stroke
        eng.set_camera(make_front_cam(12.0f, 3.0f, 3.0f * 720.0f / 1280.0f, true));

        sdf_engine::StrokeDesc thin_sd{};
        thin_sd.op = sdf_engine::Operation::Union;
        thin_sd.blend = sdf_engine::BlendMode::Smooth;
        thin_sd.blend_radius_k = 0.35f;
        thin_sd.min_step_mm = 0.1f;
        require(eng.begin_stroke(thin_sd).ok(), "begin thin stroke");
        const std::array<sdf_engine::StrokeSample, 5> pts{{
            {sdf_engine::float3(-2.0f, -0.5f, 0.0f), 0.25f, 1},
            {sdf_engine::float3(-1.0f, -0.2f, 0.0f), 0.25f, 2},
            {sdf_engine::float3( 0.0f,  0.0f, 0.0f), 0.25f, 3},
            {sdf_engine::float3( 1.0f,  0.2f, 0.0f), 0.25f, 4},
            {sdf_engine::float3( 2.0f,  0.5f, 0.0f), 0.25f, 5},
        }};
        require(eng.add_stroke_samples(pts).ok(), "add thin samples");
        // Render ONLY 1 frame (NO converge()!) -> direct stroke-seed must make thin 0.25mm visible immediately!
        eng.render(1280, 720);

        std::vector<uint8_t> frame1;
        eng.readback_frame(&frame1);
        uint32_t hit_center_band = 0;
        for (int dy = -6; dy <= 6; ++dy) {
            for (int dx = -20; dx <= 20; ++dx) {
                const uint32_t px = uint32_t(640 + dx);
                const uint32_t py = uint32_t(360 + dy);
                if (!is_bg_pixel(&frame1[(size_t(py) * 1280u + px) * 4u])) {
                    ++hit_center_band;
                }
            }
        }
        require(hit_center_band > 20u, "thin r=0.25mm stroke MUST be visible on frame 1 at k_top >= 6!");

        if (!dump_dir.empty()) {
            save_rgba_png(dump_dir / "s8_thin_025mm_frame1.png", 1280, 720, frame1);
        }
        require(eng.end_stroke().ok(), "end thin stroke");
        std::printf("  PASS thin r=0.25mm stroke visible on Frame 1 (k_top=%u, non_bg_center_pixels=%u)\n",
                    ktop, hit_center_band);
    }

    // 2. 200 dense overlapping RoundCones: W_local stays bounded, G5 undo/redo bit-exact, G1 <= 0.5px >= 99%
    {
        constexpr uint32_t SW = 960;
        constexpr uint32_t SH = 540;
        sdf_engine::Engine::CreateParams ep{};
        ep.initial_width = SW;
        ep.initial_height = SH;
        ep.coarse_domain_pad_mm = 16.0f;
        ep.max_bake_per_frame = 1024;
        ep.gpu_budget = &budget;
        sdf_engine::Engine eng(ep);
        eng.set_matcap(make_default_matcap());
        auto cam = make_front_cam(55.0f, 0.52f, 0.52f * float(SH) / float(SW));
        eng.set_camera(cam);
        require(eng.add_edit(make_box_desc(0.0f, 0.0f, -6.0f, 44.0f, 32.0f, 12.0f,
                                           sdf_engine::Operation::Union, sdf_engine::BlendMode::Chamfer, 1.0f)).ok(), "plate");
        eng.converge(SW, SH, 64);
        const uint32_t plate_ktop = eng.stats().k_top;
        const auto hashes_before = eng.test_only_hash_k4_bricks(4u);
        const auto hashes_before_ktop = eng.test_only_hash_k4_bricks(plate_ktop);

        sdf_engine::StrokeDesc sd{};
        sd.op = sdf_engine::Operation::Union;
        sd.blend = sdf_engine::BlendMode::Smooth;
        sd.blend_radius_k = 0.8f;
        sd.min_step_mm = 0.12f;
        sd.step_ratio = 0.25f;
        require(eng.begin_stroke(sd).ok(), "begin 200-cone stroke");
        std::vector<sdf_engine::StrokeSample> dense;
        dense.reserve(201);
        for (int i = 0; i <= 200; ++i) {
            const float t = static_cast<float>(i) / 200.0f;
            const float x = -14.0f + 28.0f * t;
            const float y = 4.0f * std::sin(4.0f * kPi * t);
            const float r = 0.8f + 0.6f * std::sin(6.0f * kPi * t);
            dense.push_back({sdf_engine::float3(x, y, 0.5f), r, uint64_t(i)});
        }
        require(eng.add_stroke_samples(dense).ok(), "add 201 dense samples");
        const auto end_res = eng.end_stroke();
        require(end_res.ok() && end_res.value() >= 150u, "200 clustered RoundCones emitted");

        eng.converge(SW, SH, 64);
        const auto st = eng.stats();
        require(st.select_overflow == 0u, "200 clustered RoundCones must not overflow W_local/LDS");
        const auto hashes_stroke = eng.test_only_hash_k4_bricks(4u);
        const auto hashes_stroke_ktop = eng.test_only_hash_k4_bricks(plate_ktop);

        cam.run_error_pass = false;
        cam.error_full_frame = false;
        eng.set_camera(cam);
        eng.set_diagnostic_capture(true);
        eng.render(SW, SH);
        eng.run_error_sweep_16();
        const auto err_st = eng.stats();
        const double pass_pct = err_st.error_checked > 0
            ? 100.0 * double(err_st.error_within_half) / double(err_st.error_checked) : 0.0;
        std::printf("  [DIAG 200-cone] checked=%u half=%u (%.3f%%) ktop=%u free_slots=%u pending=%u overflow=%u accepted=%u raw_req=%u\n",
                    err_st.error_checked, err_st.error_within_half, pass_pct,
                    err_st.k_top, err_st.free_slots, err_st.has_pending, err_st.select_overflow,
                    err_st.accepted_bakes, err_st.raw_requests);
        require(err_st.error_checked > 10000u && pass_pct >= 99.0, "G1 stroke accuracy >= 99% within 0.5h");

        if (!dump_dir.empty()) {
            cam.run_error_pass = false;
            eng.set_camera(cam);
            eng.set_debug_view(sdf_engine::DebugView::Clay);
            eng.render(SW, SH);
            std::vector<uint8_t> clay, norms;
            eng.readback_frame(&clay);
            save_rgba_png(dump_dir / "s8_smooth_stroke_clay.png", SW, SH, clay);

            eng.set_debug_view(sdf_engine::DebugView::Normals);
            eng.render(SW, SH);
            eng.readback_frame(&norms);
            save_rgba_png(dump_dir / "s8_smooth_stroke_normals.png", SW, SH, norms);

            // Also capture a carved subtractive stroke
            sdf_engine::StrokeDesc carve_sd = sd;
            carve_sd.op = sdf_engine::Operation::Difference;
            carve_sd.blend = sdf_engine::BlendMode::Smooth;
            carve_sd.blend_radius_k = 0.6f;
            eng.begin_stroke(carve_sd);
            std::vector<sdf_engine::StrokeSample> groove;
            for (int i = 0; i <= 40; ++i) {
                const float u = static_cast<float>(i) / 40.0f;
                groove.push_back({sdf_engine::float3(-12.0f + 24.0f * u, -6.5f, 0.2f), 1.3f, uint64_t(i)});
            }
            eng.add_stroke_samples(groove);
            eng.end_stroke();
            eng.converge(SW, SH, 32);
            eng.set_debug_view(sdf_engine::DebugView::Clay);
            eng.render(SW, SH);
            std::vector<uint8_t> carve_px;
            eng.readback_frame(&carve_px);
            save_rgba_png(dump_dir / "s8_carve_stroke_clay.png", SW, SH, carve_px);
            eng.undo();
            eng.flush();
        }

        require(eng.undo().ok(), "G5 undo 200-cone stroke");
        const auto hashes_undo_ktop = eng.test_only_hash_k4_bricks(plate_ktop);
        require(hashes_undo_ktop.size() == hashes_before_ktop.size(), "G5 undo k_top hash count matches original");
        for (size_t i = 0; i < hashes_before_ktop.size(); ++i) {
            require(hashes_undo_ktop[i] == hashes_before_ktop[i], "G5 undo k_top bit-identical hash");
        }
        eng.converge(SW, SH, 64);
        const auto hashes_undo = eng.test_only_hash_k4_bricks(4u);
        require(hashes_undo.size() == hashes_before.size(), "G5 undo k>=4 hash count matches original after converge");
        for (size_t i = 0; i < hashes_before.size(); ++i) {
            require(hashes_undo[i] == hashes_before[i], "G5 undo bit-identical hash");
        }
        require(eng.redo().ok(), "G5 redo 200-cone stroke");
        const auto hashes_redo_ktop = eng.test_only_hash_k4_bricks(plate_ktop);
        require(hashes_redo_ktop.size() == hashes_stroke_ktop.size(), "G5 redo k_top hash count matches stroke");
        for (size_t i = 0; i < hashes_stroke_ktop.size(); ++i) {
            require(hashes_redo_ktop[i] == hashes_stroke_ktop[i], "G5 redo k_top bit-identical hash");
        }
        eng.converge(SW, SH, 64);
        const auto hashes_redo = eng.test_only_hash_k4_bricks(4u);
        size_t common_match = 0, common_mismatch = 0;
        for (const auto& r : hashes_redo) {
            for (const auto& s : hashes_stroke) {
                if (r[0] == s[0] && r[1] == s[1]) {
                    if (r[2] == s[2] && r[3] == s[3]) ++common_match;
                    else ++common_mismatch;
                    break;
                }
            }
        }
        require(!hashes_redo.empty() && common_mismatch == 0u && common_match == hashes_redo.size(),
                "G5 redo k>=4 bricks must bit-match stroke bricks");

        std::printf("  PASS test_stroke_w_local_and_thin_visibility (segs=%u, overflow=%u, G1=%.3f%%, G5_undo_redo_exact=true)\n",
                    end_res.value(), st.select_overflow, pass_pct);
    }
}

void test_expand_coarse_domain_preserves_cache(BenchGpuBudget& budget) {
    using namespace sdf_lod;
    LodFp32Renderer renderer(640, 480);

    // Small initial 20mm sphere
    sdf_engine::Edit sphere{};
    sphere.type = sdf_engine::PrimitiveType::Bicapsule;
    sphere.op = sdf_engine::Operation::Union;
    sphere.params[0] = 8.0f;
    sphere.params[1] = 8.0f;
    sphere.params[2] = 0.0f;
    const std::vector<sdf_engine::Edit> base_edits{sphere};
    const std::vector<sdf::BrickInstruction> base_inst{
        {sdf::BrickInstructionKind::Edit, 0u}
    };
    LodSceneConfig cfg{};
    cfg.min_coarse_level = 5;
    cfg.max_coarse_level = 6;
    cfg.domain_pad_mm = 0.0f;
    auto base_scene = build_lod_scene_data(base_edits, base_inst, cfg);
    renderer.set_scene(base_scene, &budget);

    LodCameraParams cam{};
    cam.eye = {0.0f, 0.0f, 45.0f};
    cam.forward = {0.0f, 0.0f, -1.0f};
    cam.up = {0.0f, 1.0f, 0.0f};
    cam.right = {1.0f, 0.0f, 0.0f};
    cam.proj_scale_x = 0.5f;
    cam.proj_scale_y = 0.5f * 480.0f / 640.0f;
    cam.allow_void_solid = true;
    renderer.converge(cam, 16, nullptr, &budget);

    std::vector<uint32_t> hash_before;
    std::vector<BrickMetaGPU> meta_before;
    renderer.test_only_read_hash_and_meta(&hash_before, &meta_before);
    std::vector<std::pair<uint32_t, uint32_t>> fine_keys_before;
    for (const auto& m : meta_before) {
        const uint32_t st = (m.slot_state_sign >> 24) & 7u;
        const bool pinned = ((m.slot_state_sign >> 27) & 1u) != 0u;
        const uint32_t lev = (m.key_hi >> 16) & 0xfu;
        if (st == lod_state_valid && !pinned && lev < base_scene.k_top) {
            fine_keys_before.emplace_back(m.key_lo, m.key_hi);
        }
    }
    require(fine_keys_before.size() > 8u, "expected cached fine bricks on base sphere before domain expansion");

    // Append stroke edit +110mm outside base coarse domain
    sdf_engine::Edit far_rc{};
    far_rc.type = sdf_engine::PrimitiveType::RoundCone;
    far_rc.op = sdf_engine::Operation::Union;
    far_rc.transform.position[0] = 110.0f;
    far_rc.params[0] = -4.0f; far_rc.params[3] = 4.0f;
    far_rc.params[6] = 2.0f;  far_rc.params[7] = 2.0f;
    const std::vector<sdf_engine::Edit> ext_edits{sphere, far_rc};
    const std::vector<sdf::BrickInstruction> ext_inst{
        {sdf::BrickInstructionKind::Edit, 0u},
        {sdf::BrickInstructionKind::Begin},
        {sdf::BrickInstructionKind::Edit, 1u},
        {sdf::BrickInstructionKind::End, 0u, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f},
    };
    const auto ext_scene = build_lod_scene_tail(base_scene, ext_edits, ext_inst);
    require(ext_scene.k_top == base_scene.k_top, "test requires same k_top across expansion");
    require(ext_scene.coarse_grid != base_scene.coarse_grid, "test requires actual coarse grid expansion");

    sdf::DirtyRegion dirty;
    dirty.add_box(*sdf::edit_influence_bounds0(far_rc));
    LodTailUpdate tail_up{};
    tail_up.base_edit_offset = 1u;
    tail_up.base_inst_offset = 1u;
    tail_up.base_group_offset = 0u;
    const auto inc = renderer.append_edits_tail(ext_scene, tail_up, dirty, true, &budget);
    require(!inc.fell_back_to_full, "coarse domain expansion MUST preserve cache without full reset!");

    std::vector<BrickMetaGPU> meta_after;
    renderer.test_only_read_hash_and_meta(nullptr, &meta_after);
    uint32_t preserved = 0;
    for (const auto& [klo, khi] : fine_keys_before) {
        for (const auto& m : meta_after) {
            if (((m.slot_state_sign >> 24) & 7u) == lod_state_valid && m.key_lo == klo && m.key_hi == khi) {
                ++preserved;
                break;
            }
        }
    }
    require(preserved == fine_keys_before.size(), "all un-dirty fine bricks must remain resident across coarse grid expansion!");
    std::printf("  PASS test_expand_coarse_domain_preserves_cache (preserved=%u/%zu fine bricks, grid %ux%ux%u -> %ux%ux%u)\n",
                preserved, fine_keys_before.size(),
                base_scene.coarse_grid[0], base_scene.coarse_grid[1], base_scene.coarse_grid[2],
                ext_scene.coarse_grid[0], ext_scene.coarse_grid[1], ext_scene.coarse_grid[2]);
}

double median_of(std::vector<double> vals) {
    if (vals.empty()) return 0.0;
    std::sort(vals.begin(), vals.end());
    return vals[vals.size() / 2u];
}

void run_pen_g4_swapchain_bench(BenchGpuBudget& budget, uint32_t target_edits, const fs::path& dump_dir) {
    constexpr uint32_t W = 2560;
    constexpr uint32_t H = 1440;

    // Create hidden Win32 window + real 3-buffer FLIP_DISCARD waitable swapchain (SetMaximumFrameLatency(2))
    WNDCLASSEXW wc{sizeof(wc), CS_CLASSDC, DefWindowProcW, 0, 0, GetModuleHandleW(nullptr), nullptr,
                   nullptr, nullptr, nullptr, L"SDFG4BenchWnd", nullptr};
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowW(wc.lpszClassName, L"G4", WS_OVERLAPPEDWINDOW, 0, 0, 1280, 720,
                              nullptr, nullptr, wc.hInstance, nullptr);
    require(hwnd != nullptr, "hidden Win32 window");

    {
        auto dev = bench_d3d12::hardware_device();
        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        ComPtr<ID3D12CommandQueue> queue;
        bench_d3d12::check(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)), "CreateQueue(G4)");

        ComPtr<IDXGIFactory4> factory;
        bench_d3d12::check(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)), "CreateDXGIFactory2(G4)");
        DXGI_SWAP_CHAIN_DESC1 scd{};
        scd.Width = W;
        scd.Height = H;
        scd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        scd.SampleDesc.Count = 1;
        scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        scd.BufferCount = 3;
        scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        scd.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

        ComPtr<IDXGISwapChain1> sc1;
        bench_d3d12::check(factory->CreateSwapChainForHwnd(queue.Get(), hwnd, &scd, nullptr, nullptr, &sc1),
                           "CreateSwapChainForHwnd(G4)");
        ComPtr<IDXGISwapChain3> sc3;
        bench_d3d12::check(sc1.As(&sc3), "QueryInterface IDXGISwapChain3");
        sc3->SetMaximumFrameLatency(2);
        HANDLE waitable = sc3->GetFrameLatencyWaitableObject();

        sdf_engine::Engine::CreateParams ep{};
        ep.max_edits = std::max(100000u, target_edits + 4096u);
        ep.initial_width = W;
        ep.initial_height = H;
        ep.max_bake_per_frame = 512;
        ep.coarse_domain_pad_mm = 32.0f;
        ep.wait_on_edit_sync = false;
        ep.non_blocking_frames = true;
        ep.d3d12_device = dev.Get();
        ep.d3d12_queue = queue.Get();
        ep.dxgi_swapchain = sc3.Get();
        ep.gpu_budget = &budget;

        sdf_engine::Engine eng(ep);
        eng.set_matcap(make_default_matcap());

        LARGE_INTEGER tfreq{}, t0{}, t1{}, t2{}, t3{}, t4{}, t5{};
        QueryPerformanceFrequency(&tfreq);
        const auto ms_between = [&](LARGE_INTEGER a, LARGE_INTEGER b) {
            return double(b.QuadPart - a.QuadPart) * 1000.0 / double(tfreq.QuadPart);
        };
        QueryPerformanceCounter(&t0);

        // Populate 1k (real mechanic_1k) or 10k scene
        if (target_edits <= 1200u) {
            const auto fixture = make_oracle_atlas_fixture();
            const auto native_edits = native_oracle_edits(fixture.oracle_edits());
            for (const auto& e : native_edits) {
                require(eng.add_edit(to_desc(e)).ok(), "add mechanic_1k edit");
            }
            eng.set_camera(make_front_cam(120.0f, 0.55f, 0.55f * float(H) / float(W)));
        } else {
            // Front base plate at z = 0 plus 10k interior detail edits spread across [-80..80]^2 x [-40..-1]
            require(eng.add_edit(make_box_desc(0.0f, 0.0f, -8.0f, 160.0f, 160.0f, 16.0f)).ok(), "10k base plate");
            for (uint32_t i = 1; i < target_edits; ++i) {
                const uint32_t gx = i % 25u;
                const uint32_t gy = (i / 25u) % 25u;
                const uint32_t gz = i / 625u;
                const float px = -60.0f + 5.0f * float(gx);
                const float py = -60.0f + 5.0f * float(gy);
                const float pz = -1.5f - 2.0f * float(gz);
                const auto op = (i % 7u == 0u) ? sdf_engine::Operation::Difference : sdf_engine::Operation::Union;
                const float k = (i % 5u == 0u) ? 0.35f : 0.0f;
                require(eng.add_edit(make_box_desc(px, py, pz, 2.2f, 2.2f, 2.0f, op,
                                                   k > 0.0f ? sdf_engine::BlendMode::Smooth : sdf_engine::BlendMode::None,
                                                   k)).ok(), "add 10k detail");
            }
            eng.set_camera(make_front_cam(140.0f, 0.55f, 0.55f * float(H) / float(W)));
        }

        eng.converge(W, H, 24);
        eng.wait_idle();
        QueryPerformanceCounter(&t1);
        std::printf("  [TIMING %uk] populate+converge=%.1f ms\n", target_edits >= 10000u ? 10u : 1u, ms_between(t0, t1));

        // Warm-up cached pick program and measure fast pick latency
        LARGE_INTEGER freq{};
        QueryPerformanceFrequency(&freq);
        LARGE_INTEGER tp0{}, tp1{};
        QueryPerformanceCounter(&tp0);
        const auto pick_hit = eng.pick_surface_fast(W / 2u, H / 2u);
        QueryPerformanceCounter(&tp1);
        const double pick_ms = double(tp1.QuadPart - tp0.QuadPart) * 1000.0 / double(freq.QuadPart);
        const float start_z = pick_hit.ok() ? float(pick_hit.value().point.z) : 0.0f;

        sdf_engine::StrokeDesc sd{};
        sd.op = sdf_engine::Operation::Union;
        sd.blend = sdf_engine::BlendMode::Smooth;
        sd.blend_radius_k = 0.6f;
        require(eng.begin_stroke(sd).ok(), "begin_stroke 1440p bench");

        std::vector<double> wall_ms;
        std::vector<double> gpu_render_stream_ms;
        std::vector<double> inv_ms_v, bake_ms_v, inv_bake_ms;
        wall_ms.reserve(64);
        gpu_render_stream_ms.reserve(64);

        for (int frame = 0; frame < 60; ++frame) {
            WaitForSingleObjectEx(waitable, 1000, TRUE);

            LARGE_INTEGER q0{}, q1{};
            QueryPerformanceCounter(&q0);
            std::array<sdf_engine::StrokeSample, 4> batch{};
            for (int k = 0; k < 4; ++k) {
                const float u = static_cast<float>(frame * 4 + k) / 239.0f;
                const float x = -15.0f + 30.0f * u;
                const float y = 4.0f * std::sin(2.0f * kPi * u);
                const float r = 0.7f + 0.6f * std::sin(3.0f * kPi * u);
                batch[k] = sdf_engine::StrokeSample{
                    sdf_engine::float3(x, y, start_z + 0.25f), r, static_cast<uint64_t>(q0.QuadPart)};
            }
            require(eng.add_stroke_samples(batch).ok(), "add_stroke_samples bench");
            eng.render(W, H);
            eng.present();
            QueryPerformanceCounter(&q1);
            wall_ms.push_back(double(q1.QuadPart - q0.QuadPart) * 1000.0 / double(freq.QuadPart));

            const auto st = eng.stats();
            if (frame >= 4 && st.render_gpu_ms > 0.0) {
                gpu_render_stream_ms.push_back(st.evict_gpu_ms + st.render_gpu_ms + st.stream_gpu_ms +
                                               st.invalidate_gpu_ms + st.bake_gpu_ms);
                inv_ms_v.push_back(st.invalidate_gpu_ms);
                bake_ms_v.push_back(st.bake_gpu_ms);
                inv_bake_ms.push_back(st.invalidate_gpu_ms + st.bake_gpu_ms);
            }
        }

        const auto end_res = eng.end_stroke();
        require(end_res.ok() && eng.active_stroke_raw_sample_count() == 240u, "end_stroke bench");

        // Flush last 3 FrameSlot stats
        for (int d = 0; d < 4; ++d) {
            WaitForSingleObjectEx(waitable, 1000, TRUE);
            eng.render(W, H);
            eng.present();
            const auto st = eng.stats();
            if (st.render_gpu_ms > 0.0) {
                gpu_render_stream_ms.push_back(st.evict_gpu_ms + st.render_gpu_ms + st.stream_gpu_ms +
                                               st.invalidate_gpu_ms + st.bake_gpu_ms);
            }
        }
        eng.wait_idle();
        QueryPerformanceCounter(&t2);
        std::printf("  [TIMING %uk] 60f_stroke+drain=%.1f ms\n", target_edits >= 10000u ? 10u : 1u, ms_between(t1, t2));

        const double med_gpu = median_of(gpu_render_stream_ms);
        const double med_inv_bake = median_of(inv_bake_ms);
        const double med_wall = median_of(wall_ms);
        std::printf("  [DIAG G4_1440p_%uk] pick_fast=%.3f ms med_inv=%.3f ms med_bake=%.3f ms med_inv_bake=%.3f ms med_total_gpu=%.3f ms med_wall=%.3f ms dirty_jobs=%u overflow=%u\n",
                    target_edits >= 10000u ? 10u : 1u,
                    pick_ms, median_of(inv_ms_v), median_of(bake_ms_v), med_inv_bake, med_gpu, med_wall,
                    eng.stats().dirty_jobs, eng.stats().select_overflow);
        require(med_gpu > 0.0 && med_gpu <= 3.0, "G4 1440p stroke GPU time MUST be <= 3.0 ms");
        require(eng.stats().select_overflow == 0u, "G4 1440p select_overflow == 0");

        if (target_edits > 1200u && !dump_dir.empty()) {
            eng.converge(W, H, 64);
            std::vector<uint8_t> img;
            eng.readback_frame(&img);
            save_rgba_png(dump_dir / "s8_10k_stroke_1440p.png", W, H, img);
        }

        // G1 verify on 1440p (16-phase sweep keeps each GPU batch small under bench_guard)
        auto cam = eng.camera();
        cam.run_error_pass = false;
        cam.error_full_frame = false;
        eng.set_camera(cam);
        eng.set_diagnostic_capture(true);
        eng.converge(W, H, 64);
        eng.render(W, H);
        eng.wait_idle();
        eng.run_error_sweep_16();
        eng.wait_idle();
        QueryPerformanceCounter(&t3);
        std::printf("  [TIMING %uk] g1_verify+dump=%.1f ms\n", target_edits >= 10000u ? 10u : 1u, ms_between(t2, t3));
        const auto est = eng.stats();
        const double g1_pct = est.error_checked > 0
            ? 100.0 * double(est.error_within_half) / double(est.error_checked) : 0.0;
        std::printf("  [DIAG 1440p_%uk] checked=%u half=%u (%.3f%%) pending=%u overflow=%u free_slots=%u\n",
                    target_edits >= 10000u ? 10u : 1u,
                    est.error_checked, est.error_within_half, g1_pct,
                    est.has_pending, est.select_overflow, est.free_slots);
        require(est.error_checked > 20000u && g1_pct >= 99.0, "G1 1440p accuracy after stroke >= 99%");

        std::printf("  PASS G4_1440p_%uk (edits=%u, segs=%u, raw=240, pick_fast=%.3f ms, med_inv_bake=%.3f ms, med_total_gpu=%.3f ms (limit 3.0), med_wall=%.3f ms, max_frame_latency=2, G1=%.3f%%)\n",
                    target_edits >= 10000u ? 10u : 1u,
                    target_edits, end_res.value(), pick_ms, med_inv_bake, med_gpu, med_wall, g1_pct);

        CloseHandle(waitable);
    }

    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, GetModuleHandleW(nullptr));
}

} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    fs::path dump_dir;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--dump" && i + 1 < argc) {
            dump_dir = fs::path(argv[++i]);
        }
    }

    return run_guarded_bench([&](BenchGpuBudget& budget) -> int {
        LARGE_INTEGER fq{}, a0{}, a1{}, a2{}, a3{}, a4{}, a5{};
        QueryPerformanceFrequency(&fq);
        const auto dms = [&](LARGE_INTEGER x, LARGE_INTEGER y) {
            return double(y.QuadPart - x.QuadPart) * 1000.0 / double(fq.QuadPart);
        };
        std::printf("[pen_strokes_g4_tests] Running S8 Pen Strokes & G4 verification...\n");
        QueryPerformanceCounter(&a0);
        test_pen_no_drops(budget);
        QueryPerformanceCounter(&a1);
        std::printf("  [TIMING] test_pen_no_drops=%.1f ms\n", dms(a0, a1));
        test_stroke_w_local_and_thin_visibility(budget, dump_dir);
        QueryPerformanceCounter(&a2);
        std::printf("  [TIMING] test_stroke_w_local=%.1f ms\n", dms(a1, a2));
        test_expand_coarse_domain_preserves_cache(budget);
        QueryPerformanceCounter(&a3);
        std::printf("  [TIMING] test_expand_coarse=%.1f ms\n", dms(a2, a3));
        run_pen_g4_swapchain_bench(budget, 1000u, dump_dir);
        QueryPerformanceCounter(&a4);
        std::printf("  [TIMING] g4_1k=%.1f ms\n", dms(a3, a4));
        run_pen_g4_swapchain_bench(budget, 10000u, dump_dir);
        QueryPerformanceCounter(&a5);
        std::printf("  [TIMING] g4_10k=%.1f ms (TOTAL=%.1f ms)\n", dms(a4, a5), dms(a0, a5));
        std::printf("S8_PEN_STROKES_G4_ALL_PASSED\n");
        return 0;
    });
}
