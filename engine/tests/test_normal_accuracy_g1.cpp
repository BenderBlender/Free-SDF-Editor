#include "lod_fp32_render.h"
#include "bench_guard.h"
#include "brick_program.h"
#include "oracle_atlas_fixture.h"
#include "oracle_native_scene.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

sdf_engine::Edit make_edit(sdf_engine::PrimitiveType type,
                           sdf_engine::Operation op,
                           sdf_engine::BlendMode blend,
                           float blend_k,
                           std::array<float, 3> pos,
                           std::array<float, 8> params,
                           std::array<float, 4> rot_xyzw = {0.0f, 0.0f, 0.0f, 1.0f}) {
    sdf_engine::Edit e{};
    e.type = type;
    e.op = op;
    e.blend = blend;
    e.blend_radius_k = blend_k;
    e.transform = sdf::make_transform({pos[0], pos[1], pos[2]},
                                      {rot_xyzw[0], rot_xyzw[1], rot_xyzw[2], rot_xyzw[3]},
                                      1.0f);
    for (int i = 0; i < 8; ++i) e.params[i] = params[i];
    return e;
}

sdf_engine::Edit make_scaled_edit(sdf_engine::PrimitiveType type,
                                  sdf_engine::Operation op,
                                  sdf_engine::BlendMode blend,
                                  float blend_k,
                                  std::array<float, 3> pos,
                                  std::array<float, 8> params,
                                  std::array<float, 4> rot_xyzw,
                                  float scale) {
    sdf_engine::Edit e = make_edit(type, op, blend, blend_k, pos, params, rot_xyzw);
    e.transform = sdf::make_transform({pos[0], pos[1], pos[2]},
                                      {rot_xyzw[0], rot_xyzw[1], rot_xyzw[2], rot_xyzw[3]},
                                      scale);
    return e;
}

std::vector<sdf::BrickInstruction> flat_instructions(const std::vector<sdf_engine::Edit>& edits) {
    std::vector<sdf::BrickInstruction> inst;
    inst.reserve(edits.size());
    for (uint32_t i = 0; i < static_cast<uint32_t>(edits.size()); ++i) {
        inst.push_back({sdf::BrickInstructionKind::Edit, i, edits[i].op, edits[i].blend, edits[i].blend_radius_k});
    }
    return inst;
}

std::vector<uint8_t> make_default_matcap() {
    std::vector<uint8_t> rgba(64u * 64u * 4u, 255u);
    for (uint32_t y = 0; y < 64u; ++y) {
        for (uint32_t x = 0; x < 64u; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / 32.0f - 1.0f;
            const float v = 1.0f - (static_cast<float>(y) + 0.5f) / 32.0f;
            const float r2 = std::min(1.0f, u * u + v * v);
            const float z = std::sqrt(std::max(0.0f, 1.0f - r2));
            const float rim = 0.08f * (u * u + v * v);
            const float spec = std::pow(std::max(0.0f, -0.25f * u + 0.45f * v + 0.85f * z), 24.0f) * 0.25f;
            const float diff = 0.20f + 0.68f * std::max(0.0f, -0.35f * u + 0.55f * v + 0.75f * z);
            const float shade = std::clamp(diff + rim + spec, 0.0f, 1.0f);
            const size_t i = (size_t(y) * 64u + x) * 4u;
            rgba[i + 0] = static_cast<uint8_t>(shade * 225.0f);
            rgba[i + 1] = static_cast<uint8_t>(shade * 205.0f);
            rgba[i + 2] = static_cast<uint8_t>(shade * 195.0f);
            rgba[i + 3] = 255u;
        }
    }
    return rgba;
}

sdf_lod::LodCameraParams make_cam(std::array<float, 3> eye, std::array<float, 3> target, uint32_t w, uint32_t h,
                                  float fov_tan = 0.36397023f) {
    auto norm3 = [](std::array<float, 3> v) {
        const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        return std::array<float, 3>{v[0] / l, v[1] / l, v[2] / l};
    };
    auto cross3 = [](std::array<float, 3> a, std::array<float, 3> b) {
        return std::array<float, 3>{a[1] * b[2] - a[2] * b[1],
                                    a[2] * b[0] - a[0] * b[2],
                                    a[0] * b[1] - a[1] * b[0]};
    };
    const auto fwd = norm3({target[0] - eye[0], target[1] - eye[1], target[2] - eye[2]});
    const auto rgt = norm3(cross3(fwd, {0.0f, 1.0f, 0.0f}));
    const auto up = cross3(rgt, fwd);
    sdf_lod::LodCameraParams cam{};
    cam.eye = eye;
    cam.forward = fwd;
    cam.right = rgt;
    cam.up = up;
    cam.proj_scale_x = fov_tan * (float(w) / float(h));
    cam.proj_scale_y = fov_tan;
    cam.far_t = 2000.0f;
    cam.lod_scale = 1.0f;
    return cam;
}

std::array<float, 3> eval_oracle_normal(const sdf::BrickProgram& prog, const sdf::Vec3& p, float eps) {
    const float margin = eps * 2.5f + 0.05f;
    const sdf::Bounds3 box{{p.x - margin, p.y - margin, p.z - margin},
                           {p.x + margin, p.y + margin, p.z + margin}};
    const auto sel = prog.select_local(box);
    const float dx = prog.eval_selected_with_band(sel.instructions, sel.evaluation_band, {p.x + eps, p.y, p.z}) -
                     prog.eval_selected_with_band(sel.instructions, sel.evaluation_band, {p.x - eps, p.y, p.z});
    const float dy = prog.eval_selected_with_band(sel.instructions, sel.evaluation_band, {p.x, p.y + eps, p.z}) -
                     prog.eval_selected_with_band(sel.instructions, sel.evaluation_band, {p.x, p.y - eps, p.z});
    const float dz = prog.eval_selected_with_band(sel.instructions, sel.evaluation_band, {p.x, p.y, p.z + eps}) -
                     prog.eval_selected_with_band(sel.instructions, sel.evaluation_band, {p.x, p.y, p.z - eps});
    const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (len > 1e-12f) {
        return {dx / len, dy / len, dz / len};
    }
    return {0.0f, 0.0f, 1.0f};
}

double angle_deg(const std::array<float, 3>& a, const std::array<float, 3>& b) {
    const double d = std::clamp(double(a[0]) * b[0] + double(a[1]) * b[1] + double(a[2]) * b[2], -1.0, 1.0);
    return std::acos(d) * (180.0 / 3.14159265358979323846);
}

void dump_rgba_raw(const std::filesystem::path& path, std::span<const uint8_t> rgba) {
    if (path.empty()) return;
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(rgba.data()), static_cast<std::streamsize>(rgba.size()));
}

struct NormalMetrics {
    size_t smooth_samples = 0;
    double smooth_med_deg = 0.0;
    double smooth_p90_deg = 0.0;
    double smooth_p95_deg = 0.0;
    size_t seam_samples = 0;
    double seam_med_deg = 0.0;
    double seam_p95_deg = 0.0;
    double seam_max_deg = 0.0;
    size_t seam_jumps = 0;
    double seam_jump_p95_deg = 0.0;
    size_t sharp_samples = 0;
    double sharp_med_deg = 0.0;
    size_t solid_faces = 0;
    double pos_within_half_ratio = 0.0;
};

NormalMetrics measure_scene_normals(
    std::span<const sdf_engine::Edit> edits,
    std::span<const sdf::BrickInstruction> inst,
    const sdf_lod::LodSceneConfig& cfg,
    const sdf_lod::LodCameraParams& init_cam,
    uint32_t width,
    uint32_t height,
    BenchGpuBudget& budget,
    const std::filesystem::path& dump_clay_rgba = {},
    const std::filesystem::path& dump_norm_rgba = {},
    bool force_lod_seam = false,
    uint32_t step_px_override = 0u) {
    const auto scene = sdf_lod::build_lod_scene_data(edits, inst, cfg);

    sdf_lod::LodRendererOptions opt{};
    opt.slot_shift_x = 6;
    opt.slot_shift_y = 6;
    opt.slot_count_z = 32;
    opt.meta_pool_cap = 262144;
    opt.hash_table_pow2 = 19;
    opt.max_bake_per_frame = 2048;

    sdf_lod::LodFp32Renderer renderer(width, height, opt);
    renderer.set_matcap(make_default_matcap());
    renderer.set_scene(scene, &budget);

    auto cam = init_cam;
    renderer.converge(cam, 64, nullptr, &budget);

    if (force_lod_seam) {
        renderer.test_only_evict_subset_level_lt(cfg.min_coarse_level + 1u);
        cam.freeze_stream = true;
        renderer.render_step(cam, false, false, nullptr, &budget);
    }

    if (!dump_clay_rgba.empty()) {
        std::vector<uint8_t> rgba;
        renderer.readback_frame(&rgba, nullptr);
        dump_rgba_raw(dump_clay_rgba, rgba);
    }

    cam.freeze_stream = true;
    cam.run_error_pass = true;
    cam.error_full_frame = true;
    const auto st_diag = renderer.render_step(cam, true, false, nullptr, &budget);

    std::vector<sdf_lod::LodDiagPixel> diag;
    renderer.readback_frame(nullptr, &diag);

    if (!dump_norm_rgba.empty()) {
        auto ncam = cam;
        ncam.debug_mode = sdf_lod::lod_debug_normals;
        ncam.run_error_pass = false;
        renderer.render_step(ncam, false, false, nullptr, &budget);
        std::vector<uint8_t> rgba;
        renderer.readback_frame(&rgba, nullptr);
        dump_rgba_raw(dump_norm_rgba, rgba);
    }

    sdf::BrickProgram prog(edits, inst, 8.0f, sdf::CullingMode::ConservativeAll);
    std::vector<double> smooth_errs;
    std::vector<double> seam_errs;
    std::vector<double> seam_jump_errs;
    std::vector<double> sharp_errs;
    size_t solid_faces = 0;

    for (const auto& dp : diag) {
        if (dp.status() == 2u) ++solid_faces;
    }

    const uint32_t step_px = step_px_override > 0u ? step_px_override : ((width >= 1280u) ? 4u : 2u);
    const uint32_t row_count = (height + step_px - 1u) / step_px;
    const uint32_t n_threads = std::min<uint32_t>(
        16u, std::min<uint32_t>(row_count > 0u ? row_count : 1u, std::max<uint32_t>(1u, std::thread::hardware_concurrency())));
    struct ThreadNormBuf {
        std::vector<double> smooth_errs;
        std::vector<double> seam_errs;
        std::vector<double> seam_jump_errs;
        std::vector<double> sharp_errs;
    };
    std::vector<ThreadNormBuf> tbufs(n_threads);
    {
        std::vector<std::thread> workers;
        workers.reserve(n_threads);
        for (uint32_t tid = 0u; tid < n_threads; ++tid) {
            workers.emplace_back([&, tid]() {
                auto& tb = tbufs[tid];
                const uint32_t r0 = (tid * row_count) / n_threads;
                const uint32_t r1 = ((tid + 1u) * row_count) / n_threads;
                for (uint32_t r = r0; r < r1; ++r) {
                    const uint32_t py = r * step_px;
                    const float ny = 1.0f - 2.0f * (static_cast<float>(py) + 0.5f) / static_cast<float>(height);
                    for (uint32_t px = 0u; px < width; px += step_px) {
                        const auto& dp = diag[size_t(py) * width + px];
                        if (dp.status() != 1u || !std::isfinite(dp.hit_t)) continue;

                        const float nx = 2.0f * (static_cast<float>(px) + 0.5f) / static_cast<float>(width) - 1.0f;
                        std::array<float, 3> rayO = cam.eye;
                        std::array<float, 3> rayD = cam.forward;
                        if (cam.ortho_mode != 0u) {
                            for (int a = 0; a < 3; ++a) {
                                rayO[a] += cam.right[a] * (nx * cam.proj_scale_x) + cam.up[a] * (ny * cam.proj_scale_y);
                            }
                        } else {
                            for (int a = 0; a < 3; ++a) {
                                rayD[a] += cam.right[a] * (nx * cam.proj_scale_x) + cam.up[a] * (ny * cam.proj_scale_y);
                            }
                        }

                        const sdf::Vec3 hit_p(
                            rayO[0] + dp.hit_t * rayD[0],
                            rayO[1] + dp.hit_t * rayD[1],
                            rayO[2] + dp.hit_t * rayD[2]);

                        const float h = sdf_lod::lod_base_spacing_mm * static_cast<float>(1u << dp.hit_level());
                        const float D = 7.0f * h;
                        const auto n_fine = eval_oracle_normal(prog, hit_p, std::max(1e-3f, 0.02f * h));
                        const auto n_wide = eval_oracle_normal(prog, hit_p, std::max(5e-3f, 0.35f * h));
                        const double crease_deg = angle_deg(n_fine, n_wide);

                        const auto n_gpu = dp.decode_normal();
                        const double err = angle_deg(n_gpu, n_fine);

                        auto frac_pos = [](float x) -> float { return x - std::floor(x); };
                        const float fx = frac_pos(hit_p.x / D);
                        const float fy = frac_pos(hit_p.y / D);
                        const float fz = frac_pos(hit_p.z / D);
                        const float min_edge = std::min({fx, 1.0f - fx, fy, 1.0f - fy, fz, 1.0f - fz});
                        const bool near_brick_seam = (min_edge < 0.08f);

                        if (crease_deg > 5.0) {
                            tb.sharp_errs.push_back(err);
                        } else {
                            tb.smooth_errs.push_back(err);
                            if (near_brick_seam) {
                                tb.seam_errs.push_back(err);
                                if (px + 1u < width) {
                                    const auto& dp_next = diag[size_t(py) * width + px + 1u];
                                    if (dp_next.status() == 1u && std::isfinite(dp_next.hit_t) && std::abs(dp_next.hit_t - dp.hit_t) < 2.0f * h) {
                                        const double step_jump = angle_deg(n_gpu, dp_next.decode_normal());
                                        tb.seam_jump_errs.push_back(step_jump);
                                    }
                                }
                            }
                        }
                    }
                }
            });
        }
        for (auto& wk : workers) wk.join();
    }
    for (const auto& tb : tbufs) {
        smooth_errs.insert(smooth_errs.end(), tb.smooth_errs.begin(), tb.smooth_errs.end());
        seam_errs.insert(seam_errs.end(), tb.seam_errs.begin(), tb.seam_errs.end());
        seam_jump_errs.insert(seam_jump_errs.end(), tb.seam_jump_errs.begin(), tb.seam_jump_errs.end());
        sharp_errs.insert(sharp_errs.end(), tb.sharp_errs.begin(), tb.sharp_errs.end());
    }

    auto pct = [](std::vector<double>& v, double p) -> double {
        if (v.empty()) return 0.0;
        std::sort(v.begin(), v.end());
        const size_t idx = std::min(v.size() - 1u, static_cast<size_t>(std::floor(p * double(v.size() - 1u))));
        return v[idx];
    };

    NormalMetrics out{};
    out.smooth_samples = smooth_errs.size();
    out.smooth_med_deg = pct(smooth_errs, 0.50);
    out.smooth_p90_deg = pct(smooth_errs, 0.90);
    out.smooth_p95_deg = pct(smooth_errs, 0.95);
    out.seam_samples = seam_errs.size();
    out.seam_med_deg = pct(seam_errs, 0.50);
    out.seam_p95_deg = pct(seam_errs, 0.95);
    out.seam_max_deg = seam_errs.empty() ? 0.0 : seam_errs.back();
    out.seam_jumps = seam_jump_errs.size();
    out.seam_jump_p95_deg = pct(seam_jump_errs, 0.95);
    out.sharp_samples = sharp_errs.size();
    out.sharp_med_deg = pct(sharp_errs, 0.50);
    out.solid_faces = solid_faces;
    out.pos_within_half_ratio = st_diag.error_checked > 0u
        ? double(st_diag.error_within_half) / double(st_diag.error_checked) : 0.0;
    return out;
}

void test_smooth_shapes_and_chamfer_g1(BenchGpuBudget& budget) {
    // Detailed CAD assembly: rounded housing + torus collar + chamfered cylinder bore + smooth RoundCone boss.
    const float h45 = 0.5f * 0.78539816f;
    std::vector<sdf_engine::Edit> edits{
        make_edit(sdf_engine::PrimitiveType::RoundedBox, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f,
                  {0.0f, 0.0f, 0.0f}, {44.0f, 30.0f, 16.0f, 2.5f, 0, 0, 0, 0}),
        make_edit(sdf_engine::PrimitiveType::Torus, sdf_engine::Operation::Union, sdf_engine::BlendMode::Smooth, 1.5f,
                  {-9.0f, 2.0f, -8.0f}, {5.2f, 1.8f, 0, 0, 0, 0, 0, 0}, {std::sin(h45), 0.0f, 0.0f, std::cos(h45)}),
        make_edit(sdf_engine::PrimitiveType::Cylinder, sdf_engine::Operation::Difference, sdf_engine::BlendMode::Chamfer, 1.5f,
                  {10.0f, -1.0f, 0.0f}, {5.5f, 22.0f, 0, 0, 0, 0, 0, 0}, {std::sin(h45), 0.0f, 0.0f, std::cos(h45)}),
        make_edit(sdf_engine::PrimitiveType::RoundCone, sdf_engine::Operation::Union, sdf_engine::BlendMode::Smooth, 2.0f,
                  {0.0f, -8.0f, -8.0f}, {-6.0f, 0.0f, 0.0f, 6.0f, 3.0f, 0.0f, 2.4f, 1.5f}),
    };
    const auto inst = flat_instructions(edits);
    sdf_lod::LodSceneConfig cfg{};
    cfg.min_coarse_level = 4;
    cfg.max_coarse_level = 5;
    const auto cam = make_cam({16.0f, 12.0f, -56.0f}, {0.0f, 0.0f, -2.0f}, 1280, 720);

    const std::filesystem::path dir = "m:/Neyrosety/Conept-Art-3D-Modeler/engine/bench/results/s7-continuous-normals";
    const auto m = measure_scene_normals(
        edits, inst, cfg, cam, 1280, 720, budget,
        dir / "s7_cad_clay_720p.rgba", dir / "s7_cad_normals_720p.rgba");

    std::printf("[S7] smooth_shapes_and_chamfer (720p): smooth=%zu med=%.3f deg p90=%.3f p95=%.3f | seam=%zu med=%.3f p95=%.3f jump_p95=%.3f | sharp=%zu med=%.3f | solid=%zu | pos<=0.5px=%.4f%%\n",
                m.smooth_samples, m.smooth_med_deg, m.smooth_p90_deg, m.smooth_p95_deg,
                m.seam_samples, m.seam_med_deg, m.seam_p95_deg, m.seam_jump_p95_deg,
                m.sharp_samples, m.sharp_med_deg, m.solid_faces, m.pos_within_half_ratio * 100.0);

    if (m.solid_faces != 0u) {
        throw std::runtime_error("Unexpected solid_face hits with allow_void_solid=false");
    }
    if (m.smooth_samples < 5000u || m.smooth_med_deg > 2.0) {
        throw std::runtime_error("S7 G1 normal median exceeded 2.0 deg: " + std::to_string(m.smooth_med_deg));
    }
    if (m.seam_samples < 500u || m.seam_med_deg > 2.0 || m.seam_p95_deg > 3.5) {
        throw std::runtime_error("S7 G1 brick-seam normal exceeded limit: med=" +
                                 std::to_string(m.seam_med_deg) + " p95=" + std::to_string(m.seam_p95_deg));
    }
    if (m.pos_within_half_ratio < 0.99) {
        throw std::runtime_error("S7 G1 positional error <= 0.5px below 99%");
    }
}

void test_sphere_and_1440p_seam_continuity_g1(BenchGpuBudget& budget) {
    // Pure sphere R=14 mm centered at origin: intersects 8 bricks at x=0,y=0,z=0 seams + multiple LOD transitions.
    std::vector<sdf_engine::Edit> edits{
        make_edit(sdf_engine::PrimitiveType::RoundedBox, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f,
                  {0.0f, 0.0f, 0.0f}, {28.0f, 28.0f, 28.0f, 14.0f, 0, 0, 0, 0}),
    };
    const auto inst = flat_instructions(edits);
    sdf_lod::LodSceneConfig cfg{};
    cfg.min_coarse_level = 4;
    cfg.max_coarse_level = 5;
    const auto cam = make_cam({18.0f, 12.0f, -40.0f}, {0.0f, 0.0f, 0.0f}, 2560, 1440);

    const std::filesystem::path dir = "m:/Neyrosety/Conept-Art-3D-Modeler/engine/bench/results/s7-continuous-normals";
    const auto m = measure_scene_normals(
        edits, inst, cfg, cam, 2560, 1440, budget,
        dir / "s7_sphere_clay_1440p.rgba", dir / "s7_sphere_normals_1440p.rgba");

    std::printf("[S7] sphere_1440p_seam_continuity: smooth=%zu med=%.3f deg p90=%.3f p95=%.3f | seam=%zu med=%.3f p95=%.3f jump_p95=%.3f | solid=%zu | pos<=0.5px=%.4f%%\n",
                m.smooth_samples, m.smooth_med_deg, m.smooth_p90_deg, m.smooth_p95_deg,
                m.seam_samples, m.seam_med_deg, m.seam_p95_deg, m.seam_jump_p95_deg,
                m.solid_faces, m.pos_within_half_ratio * 100.0);

    if (m.solid_faces != 0u) {
        throw std::runtime_error("Sphere 1440p hit solid_face");
    }
    if (m.smooth_samples < 20000u || m.smooth_med_deg > 1.5) {
        throw std::runtime_error("Sphere 1440p smooth normal median exceeded 1.5 deg: " + std::to_string(m.smooth_med_deg));
    }
    if (m.seam_samples < 2000u || m.seam_med_deg > 2.0 || m.seam_p95_deg > 2.5) {
        throw std::runtime_error("Sphere 1440p brick-seam normal exceeded limit: med=" +
                                 std::to_string(m.seam_med_deg) + " p95=" + std::to_string(m.seam_p95_deg));
    }
    if (m.pos_within_half_ratio < 0.99) {
        throw std::runtime_error("Sphere 1440p positional error <= 0.5px below 99%");
    }

    // Forced k <-> k+1 LOD seam transition check via checkerboard fine eviction
    const auto cam_forced = make_cam({18.0f, 12.0f, -40.0f}, {0.0f, 0.0f, 0.0f}, 1280, 720);
    const auto mf = measure_scene_normals(edits, inst, cfg, cam_forced, 1280, 720, budget, {}, {}, true);
    std::printf("[S7] forced_lod_seam_k_k1 (720p): smooth=%zu med=%.3f p95=%.3f | seam=%zu med=%.3f p95=%.3f jump_p95=%.3f | solid=%zu | pos<=0.5px=%.4f%%\n",
                mf.smooth_samples, mf.smooth_med_deg, mf.smooth_p95_deg,
                mf.seam_samples, mf.seam_med_deg, mf.seam_p95_deg, mf.seam_jump_p95_deg,
                mf.solid_faces, mf.pos_within_half_ratio * 100.0);
    if (mf.solid_faces != 0u || mf.smooth_med_deg > 2.0 || mf.seam_med_deg > 2.0 || mf.seam_p95_deg > 4.0) {
        throw std::runtime_error("Forced LOD k<->k+1 seam normal check failed");
    }
}

void test_s7_ops_inverted_intersect_inset_and_scale(BenchGpuBudget& budget) {
    // Ortho view + uniform_scale != 1 + BlendMode::InvertedRound + Operation::Inset + Operation::Intersect + small k = 0.25mm
    const float h30 = 0.5f * 0.52359878f;
    std::vector<sdf_engine::Edit> edits{
        make_scaled_edit(sdf_engine::PrimitiveType::RoundedBox, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f,
                         {0.0f, 0.0f, 0.0f}, {32.0f, 22.0f, 12.0f, 2.0f, 0, 0, 0, 0}, {0, 0, 0, 1}, 1.35f),
        make_edit(sdf_engine::PrimitiveType::Cylinder, sdf_engine::Operation::Difference, sdf_engine::BlendMode::InvertedRound, 1.5f,
                  {-10.0f, 0.0f, 0.0f}, {5.0f, 24.0f, 0, 0, 0, 0, 0, 0}, {std::sin(h30), 0.0f, 0.0f, std::cos(h30)}),
        make_edit(sdf_engine::PrimitiveType::RoundedBox, sdf_engine::Operation::Inset, sdf_engine::BlendMode::Chamfer, 1.5f,
                  {10.0f, 0.0f, -7.0f}, {12.0f, 12.0f, 10.0f, 2.0f, 0, 0, 0, 0}),
        make_edit(sdf_engine::PrimitiveType::RoundCone, sdf_engine::Operation::Union, sdf_engine::BlendMode::Smooth, 0.25f,
                  {0.0f, -6.0f, -7.5f}, {-5.0f, 0.0f, 0.0f, 5.0f, 2.0f, 0.0f, 2.2f, 1.4f}),
        make_edit(sdf_engine::PrimitiveType::Box, sdf_engine::Operation::Intersect, sdf_engine::BlendMode::None, 0.0f,
                  {0.0f, 0.0f, 0.0f}, {42.0f, 28.0f, 30.0f, 0, 0, 0, 0, 0}),
    };
    std::vector<sdf::BrickInstruction> inst{
        {sdf::BrickInstructionKind::Begin},
        {sdf::BrickInstructionKind::Edit, 0u, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f},
        {sdf::BrickInstructionKind::Edit, 1u, sdf_engine::Operation::Difference, sdf_engine::BlendMode::InvertedRound, 1.5f},
        {sdf::BrickInstructionKind::Edit, 2u, sdf_engine::Operation::Inset, sdf_engine::BlendMode::Chamfer, 1.5f},
        {sdf::BrickInstructionKind::Edit, 3u, sdf_engine::Operation::Union, sdf_engine::BlendMode::Smooth, 0.25f},
        {sdf::BrickInstructionKind::Edit, 4u, sdf_engine::Operation::Intersect, sdf_engine::BlendMode::None, 0.0f},
        {sdf::BrickInstructionKind::End, 0u, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f},
    };
    sdf_lod::LodSceneConfig cfg{};
    cfg.min_coarse_level = 4;
    cfg.max_coarse_level = 5;

    auto cam = make_cam({10.0f, 8.0f, -60.0f}, {0.0f, 0.0f, -2.0f}, 640, 360);
    cam.ortho_mode = 1u;
    cam.proj_scale_x = 32.0f;
    cam.proj_scale_y = 18.0f;
    cam.allow_void_solid = false;

    const auto m = measure_scene_normals(edits, inst, cfg, cam, 640, 360, budget);
    std::printf("[S7] ops_inverted_intersect_inset_ortho: smooth=%zu med=%.3f p95=%.3f | seam=%zu med=%.3f p95=%.3f | sharp=%zu med=%.3f | solid=%zu | pos<=0.5px=%.4f%%\n",
                m.smooth_samples, m.smooth_med_deg, m.smooth_p95_deg,
                m.seam_samples, m.seam_med_deg, m.seam_p95_deg,
                m.sharp_samples, m.sharp_med_deg, m.solid_faces, m.pos_within_half_ratio * 100.0);
    if (m.solid_faces != 0u || m.smooth_samples < 2000u || m.smooth_med_deg > 2.0 || m.seam_med_deg > 2.0 || m.pos_within_half_ratio < 0.99) {
        throw std::runtime_error("S7 InvertedRound/Intersect/Inset/scale/ortho check failed");
    }
}

void test_mechanic1k_g2_budget_with_s7_normals(BenchGpuBudget& budget) {
    const auto fixture = make_oracle_atlas_fixture();
    const auto edits = native_oracle_edits(fixture.oracle_edits());
    const auto inst = flat_instructions(edits);

    sdf_lod::LodSceneConfig scene_cfg{};
    scene_cfg.min_coarse_level = 4;
    scene_cfg.max_coarse_level = 8;
    scene_cfg.max_coarse_bricks = 8192;
    const auto scene = sdf_lod::build_lod_scene_data(edits, inst, scene_cfg);

    auto run_res = [&](uint32_t w, uint32_t h, double limit_ms, const char* label,
                       const std::filesystem::path& dump_rgba, bool check_normals) {
        sdf_lod::LodRendererOptions opt{};
        opt.max_bake_per_frame = 4096;
        sdf_lod::LodFp32Renderer renderer(w, h, opt);
        renderer.set_matcap(make_default_matcap());
        renderer.set_scene(scene, &budget);

        // Same perspective view as render_bench mechanic_1k
        auto cam = make_cam({145.0f, 105.0f, 180.0f}, {0.0f, 0.0f, 0.0f}, w, h);
        sdf_lod::LodStepStats conv{};
        renderer.converge(cam, 96, &conv, &budget);

        std::vector<double> samples;
        for (int i = 0; i < 16; ++i) {
            const auto st = renderer.render_step(cam, false, false, nullptr, &budget);
            if (i >= 2) samples.push_back(st.render_gpu_ms);
        }
        std::sort(samples.begin(), samples.end());
        const double med = samples[samples.size() / 2];

        if (!dump_rgba.empty()) {
            std::vector<uint8_t> rgba;
            renderer.readback_frame(&rgba, nullptr);
            dump_rgba_raw(dump_rgba, rgba);
        }

        cam.freeze_stream = true;
        cam.run_error_pass = true;
        cam.error_full_frame = true;
        const auto st_err = renderer.render_step(cam, true, false, nullptr, &budget);
        const double err_ratio = st_err.error_checked > 0u
            ? double(st_err.error_within_half) / double(st_err.error_checked) : 0.0;

        if (check_normals) {
            std::vector<sdf_lod::LodDiagPixel> diag;
            renderer.readback_frame(nullptr, &diag);
            sdf::BrickProgram prog(edits, inst, 8.0f, sdf::CullingMode::ConservativeAll);
            std::vector<double> errs;
            size_t solid_faces = 0;
            for (const auto& dp : diag) if (dp.status() == 2u) ++solid_faces;
            const uint32_t row_cnt = (h + 15u) / 16u;
            const uint32_t n_thr = std::min<uint32_t>(
                16u, std::min<uint32_t>(row_cnt > 0u ? row_cnt : 1u, std::max<uint32_t>(1u, std::thread::hardware_concurrency())));
            std::vector<std::vector<double>> per_thr(n_thr);
            {
                std::vector<std::thread> workers;
                workers.reserve(n_thr);
                for (uint32_t tid = 0u; tid < n_thr; ++tid) {
                    workers.emplace_back([&, tid]() {
                        auto& out_e = per_thr[tid];
                        const uint32_t r0 = (tid * row_cnt) / n_thr;
                        const uint32_t r1 = ((tid + 1u) * row_cnt) / n_thr;
                        for (uint32_t r = r0; r < r1; ++r) {
                            const uint32_t py = r * 16u;
                            const float ny = 1.0f - 2.0f * (static_cast<float>(py) + 0.5f) / static_cast<float>(h);
                            for (uint32_t px = 0u; px < w; px += 16u) {
                                const auto& dp = diag[size_t(py) * w + px];
                                if (dp.status() != 1u || !std::isfinite(dp.hit_t)) continue;
                                const float nx = 2.0f * (static_cast<float>(px) + 0.5f) / static_cast<float>(w) - 1.0f;
                                const sdf::Vec3 dir(
                                    cam.forward[0] + cam.right[0] * (nx * cam.proj_scale_x) + cam.up[0] * (ny * cam.proj_scale_y),
                                    cam.forward[1] + cam.right[1] * (nx * cam.proj_scale_x) + cam.up[1] * (ny * cam.proj_scale_y),
                                    cam.forward[2] + cam.right[2] * (nx * cam.proj_scale_x) + cam.up[2] * (ny * cam.proj_scale_y));
                                const sdf::Vec3 hp(cam.eye[0] + dp.hit_t * dir.x, cam.eye[1] + dp.hit_t * dir.y, cam.eye[2] + dp.hit_t * dir.z);
                                const float hs = sdf_lod::lod_base_spacing_mm * static_cast<float>(1u << dp.hit_level());
                                const auto nf = eval_oracle_normal(prog, hp, std::max(1e-3f, 0.02f * hs));
                                const auto nw = eval_oracle_normal(prog, hp, std::max(5e-3f, 0.35f * hs));
                                if (angle_deg(nf, nw) <= 5.0) out_e.push_back(angle_deg(dp.decode_normal(), nf));
                            }
                        }
                    });
                }
                for (auto& wk : workers) wk.join();
            }
            for (const auto& te : per_thr) errs.insert(errs.end(), te.begin(), te.end());
            std::sort(errs.begin(), errs.end());
            const double m_deg = errs.empty() ? 0.0 : errs[errs.size() / 2];
            const double p95_deg = errs.empty() ? 0.0 : errs[size_t(0.95 * double(errs.size() - 1))];
            std::printf("[S7-G1] %s normals (%ux%u, step16): smooth=%zu med=%.3f deg p95=%.3f deg solid=%zu\n",
                        label, w, h, errs.size(), m_deg, p95_deg, solid_faces);
            if (solid_faces != 0u || errs.size() < 1500u || m_deg > 2.0) {
                throw std::runtime_error(std::string(label) + " S7 normal accuracy check failed: med=" + std::to_string(m_deg));
            }
        }

        std::printf("[S7-G2] %s (%ux%u): med_render_gpu=%.3f ms (limit %.1f ms), pos<=0.5px=%u/%u (%.4f%%)\n",
                    label, w, h, med, limit_ms, st_err.error_within_half, st_err.error_checked, err_ratio * 100.0);

        if (st_err.error_checked < 400000u) {
            throw std::runtime_error(std::string(label) + " too few checked pixels: " + std::to_string(st_err.error_checked));
        }
        if (med > limit_ms) {
            throw std::runtime_error(std::string(label) + " exceeded G2 budget: " + std::to_string(med) + " ms");
        }
        if (err_ratio < 0.99) {
            throw std::runtime_error(std::string(label) + " positional accuracy below 99%");
        }
    };

    const std::filesystem::path dir = "m:/Neyrosety/Conept-Art-3D-Modeler/engine/bench/results/s7-continuous-normals";
    run_res(2560, 1440, 4.0, "mechanic1k_1440p", dir / "s7_mechanic1k_1440p.rgba", true);
    run_res(3840, 2160, 8.0, "mechanic1k_4k", dir / "s7_mechanic1k_4k.rgba", false);
}

} // namespace

int main() {
    return run_guarded_bench([](BenchGpuBudget& budget) {
        try {
            test_smooth_shapes_and_chamfer_g1(budget);
            test_sphere_and_1440p_seam_continuity_g1(budget);
            test_s7_ops_inverted_intersect_inset_and_scale(budget);
            test_mechanic1k_g2_budget_with_s7_normals(budget);
            std::printf("S7_NORMAL_ACCURACY_G1_ALL_PASSED\n");
            return 0;
        } catch (const std::exception& ex) {
            std::fprintf(stderr, "S7_NORMAL_TEST_FAILED: %s\n", ex.what());
            return 1;
        }
    });
}
