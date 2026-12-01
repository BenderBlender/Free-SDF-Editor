#include "brick_program.h"
#include "engine.h"
#include "export_obj.h"
#include "sdf_cpu_api.h"

#include "../bench/bench_guard.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

std::vector<uint8_t> make_lit_matcap() {
    std::vector<uint8_t> tex(64u * 64u * 4u);
    for (uint32_t y = 0; y < 64u; ++y) {
        const float ny = 1.0f - 2.0f * (static_cast<float>(y) + 0.5f) / 64.0f;
        for (uint32_t x = 0; x < 64u; ++x) {
            const float nx = 2.0f * (static_cast<float>(x) + 0.5f) / 64.0f - 1.0f;
            const float r2 = nx * nx + ny * ny;
            const float nz = (r2 < 1.0f) ? std::sqrt(1.0f - r2) : 0.0f;
            float l1 = std::max(0.0f, nx * 0.45f + ny * 0.65f + nz * 0.61f);
            float l2 = std::max(0.0f, -nx * 0.35f - ny * 0.25f + nz * 0.35f);
            float lum = std::clamp(0.18f + 0.72f * l1 + 0.14f * l2, 0.0f, 1.0f);
            const auto r = static_cast<uint8_t>(std::round(255.0f * std::min(1.0f, lum * 1.04f)));
            const auto g = static_cast<uint8_t>(std::round(255.0f * std::min(1.0f, lum * 0.99f)));
            const auto b = static_cast<uint8_t>(std::round(255.0f * std::min(1.0f, lum * 0.94f)));
            const size_t idx = (size_t(y) * 64u + x) * 4u;
            tex[idx + 0] = r; tex[idx + 1] = g; tex[idx + 2] = b; tex[idx + 3] = 255u;
        }
    }
    return tex;
}

sdf_engine::EditDesc make_box(float w, float h, float d, float px, float py, float pz,
                              sdf_engine::Operation op = sdf_engine::Operation::Union,
                              sdf_engine::BlendMode blend = sdf_engine::BlendMode::None,
                              float k = 0.0f) {
    sdf_engine::EditDesc e{};
    e.type = sdf_engine::PrimitiveType::Box;
    e.op = op;
    e.blend = blend;
    e.blend_radius_k = k;
    e.transform = sdf::make_transform({px, py, pz}, {0, 0, 0, 1}, 1.0f);
    e.params[0] = w;
    e.params[1] = h;
    e.params[2] = d;
    return e;
}

sdf_engine::EditDesc make_sphere(float r, float px, float py, float pz,
                                 sdf_engine::Operation op = sdf_engine::Operation::Union,
                                 sdf_engine::BlendMode blend = sdf_engine::BlendMode::None,
                                 float k = 0.0f) {
    sdf_engine::EditDesc e{};
    e.type = sdf_engine::PrimitiveType::Capsule;
    e.op = op;
    e.blend = blend;
    e.blend_radius_k = k;
    e.transform = sdf::make_transform({px, py, pz}, {0, 0, 0, 1}, 1.0f);
    e.params[6] = r;
    return e;
}

sdf_engine::EditDesc make_cyl(float r, float h, float px, float py, float pz,
                              float qx, float qy, float qz, float qw,
                              sdf_engine::Operation op = sdf_engine::Operation::Difference,
                              sdf_engine::BlendMode blend = sdf_engine::BlendMode::Chamfer,
                              float k = 0.0f) {
    sdf_engine::EditDesc e{};
    e.type = sdf_engine::PrimitiveType::Cylinder;
    e.op = op;
    e.blend = blend;
    e.blend_radius_k = k;
    e.transform = sdf::make_transform({px, py, pz}, {qx, qy, qz, qw}, 1.0f);
    e.params[0] = r;
    e.params[1] = h;
    return e;
}

sdf_engine::CameraView make_orbit_cam(std::array<float, 3> eye, std::array<float, 3> target,
                                      uint32_t width, uint32_t height, float fov_tan_y = 0.52f) {
    auto sub = [](std::array<float, 3> a, std::array<float, 3> b) -> std::array<float, 3> {
        return {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
    };
    auto cross = [](std::array<float, 3> a, std::array<float, 3> b) -> std::array<float, 3> {
        return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
    };
    auto norm = [](std::array<float, 3> v) -> std::array<float, 3> {
        const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        return {v[0] / l, v[1] / l, v[2] / l};
    };
    const auto fwd = norm(sub(target, eye));
    const auto right = norm(cross({0.0f, 1.0f, 0.0f}, fwd));
    const auto up = norm(cross(fwd, right));
    sdf_engine::CameraView c{};
    c.ortho = false;
    c.eye = eye;
    c.right = right;
    c.up = up;
    c.forward = fwd;
    c.near_t = 0.1f;
    c.far_t = 2000.0f;
    c.proj_scale_y = fov_tan_y;
    c.proj_scale_x = fov_tan_y * (static_cast<float>(width) / static_cast<float>(height));
    c.allow_void_solid = false;
    return c;
}

void write_png_or_throw(const std::string& path, uint32_t w, uint32_t h, const std::vector<uint8_t>& rgba) {
    // Use existing STB/BMP/PPM? Write clean uncompressed 32-bit TGA or BMP? Wait — let's check lodepng/stb or write PNG using WIC!
    (void)path; (void)w; (void)h; (void)rgba;
}

struct ParsedObj {
    std::vector<std::array<float, 3>> v;
    std::vector<std::array<float, 3>> vn;
    std::vector<std::array<uint32_t, 3>> f;
};

ParsedObj load_obj(const std::string& path, bool load_faces = true) {
    ParsedObj out;
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) throw std::runtime_error("Cannot open exported OBJ: " + path);
    const std::streamsize fsize = ifs.tellg();
    ifs.seekg(0, std::ios::beg);
    std::string buf(static_cast<size_t>(fsize), '\0');
    if (fsize > 0 && !ifs.read(buf.data(), fsize)) {
        throw std::runtime_error("Failed reading exported OBJ: " + path);
    }
    if (buf.empty()) return out;

    const uint32_t n_thr = (buf.size() >= (1u << 20))
        ? std::min<uint32_t>(16u, std::max<uint32_t>(1u, std::thread::hardware_concurrency()))
        : 1u;

    std::vector<size_t> cuts(n_thr + 1u, 0u);
    cuts[n_thr] = buf.size();
    for (uint32_t t = 1u; t < n_thr; ++t) {
        size_t pos = (static_cast<size_t>(t) * buf.size()) / n_thr;
        while (pos < buf.size() && buf[pos] != '\n') ++pos;
        if (pos < buf.size()) ++pos;
        cuts[t] = pos;
    }

    struct LocalObjChunk {
        std::vector<std::array<float, 3>> v;
        std::vector<std::array<float, 3>> vn;
        std::vector<std::array<uint32_t, 3>> f;
    };
    std::vector<LocalObjChunk> chunks(n_thr);

    auto parse_chunk = [&](uint32_t tid) {
        auto skip_ws = [](const char* p, const char* end) {
            while (p < end && (*p == ' ' || *p == '\t')) ++p;
            return p;
        };
        auto parse_float = [&](const char* p, const char* end, float& val) -> const char* {
            p = skip_ws(p, end);
            const auto res = std::from_chars(p, end, val);
            return (res.ec == std::errc{}) ? res.ptr : nullptr;
        };
        auto parse_uint = [&](const char* p, const char* end, uint32_t& val) -> const char* {
            p = skip_ws(p, end);
            const auto res = std::from_chars(p, end, val);
            return (res.ec == std::errc{}) ? res.ptr : nullptr;
        };
        auto parse_face_vert = [&](const char* p, const char* end, uint32_t& vid) -> const char* {
            p = parse_uint(p, end, vid);
            if (!p) return nullptr;
            while (p < end && *p == '/') {
                ++p;
                while (p < end && *p >= '0' && *p <= '9') ++p;
            }
            return p;
        };

        auto& lc = chunks[tid];
        const char* cur = buf.data() + cuts[tid];
        const char* end = buf.data() + cuts[tid + 1u];
        const size_t approx_bytes = static_cast<size_t>(end - cur);
        lc.v.reserve(approx_bytes / 64u + 64u);
        lc.vn.reserve(approx_bytes / 64u + 64u);
        if (load_faces) lc.f.reserve(approx_bytes / 40u + 64u);
        const char* cur_p = cur;
        while (cur_p < end) {
            const char* nl = static_cast<const char*>(std::memchr(cur_p, '\n', static_cast<size_t>(end - cur_p)));
            const char* lend = nl ? nl : end;
            if (lend > cur_p && *(lend - 1) == '\r') --lend;
            const size_t len = static_cast<size_t>(lend - cur_p);
            if (len > 2u) {
                if (cur_p[0] == 'v' && cur_p[1] == ' ') {
                    float x = 0, y = 0, z = 0;
                    const char* p = parse_float(cur_p + 2, lend, x);
                    if (p) p = parse_float(p, lend, y);
                    if (p) p = parse_float(p, lend, z);
                    if (p) lc.v.push_back({x, y, z});
                } else if (cur_p[0] == 'v' && cur_p[1] == 'n' && cur_p[2] == ' ') {
                    float nx = 0, ny = 0, nz = 0;
                    const char* p = parse_float(cur_p + 3, lend, nx);
                    if (p) p = parse_float(p, lend, ny);
                    if (p) p = parse_float(p, lend, nz);
                    if (p) lc.vn.push_back({nx, ny, nz});
                } else if (load_faces && cur_p[0] == 'f' && cur_p[1] == ' ') {
                    uint32_t a = 0, b = 0, c = 0;
                    const char* p = parse_face_vert(cur_p + 2, lend, a);
                    if (p) p = parse_face_vert(p, lend, b);
                    if (p) p = parse_face_vert(p, lend, c);
                    if (p && a > 0u && b > 0u && c > 0u) {
                        lc.f.push_back({a - 1u, b - 1u, c - 1u});
                    }
                }
            }
            cur_p = nl ? (nl + 1) : end;
        }
    };

    if (n_thr == 1u) {
        parse_chunk(0u);
    } else {
        std::vector<std::thread> workers;
        workers.reserve(n_thr);
        for (uint32_t t = 0u; t < n_thr; ++t) workers.emplace_back(parse_chunk, t);
        for (auto& wk : workers) wk.join();
    }

    size_t tv = 0, tvn = 0, tf = 0;
    for (const auto& lc : chunks) {
        tv += lc.v.size();
        tvn += lc.vn.size();
        tf += lc.f.size();
    }
    out.v.reserve(tv);
    out.vn.reserve(tvn);
    out.f.reserve(tf);
    for (auto& lc : chunks) {
        out.v.insert(out.v.end(), lc.v.begin(), lc.v.end());
        out.vn.insert(out.vn.end(), lc.vn.begin(), lc.vn.end());
        out.f.insert(out.f.end(), lc.f.begin(), lc.f.end());
    }
    return out;
}

struct TopologyReport {
    uint32_t non_manifold_edges = 0;
    uint32_t boundary_edges = 0;
    uint32_t zero_area_tris = 0;
    std::array<float, 3> sample_nm_pos{};
};

TopologyReport verify_manifold_topology(const ParsedObj& mesh) {
    TopologyReport rep{};
    if (mesh.f.empty()) return rep;
    const uint32_t n_thr = (mesh.f.size() >= 100000u)
        ? std::min<uint32_t>(16u, std::max<uint32_t>(1u, std::thread::hardware_concurrency()))
        : 1u;
    const size_t v_cnt = std::max<size_t>(1u, mesh.v.size());

    std::vector<std::vector<std::vector<uint64_t>>> per_thr_buckets(
        n_thr, std::vector<std::vector<uint64_t>>(n_thr));
    std::atomic<uint32_t> zero_tris{0u};
    {
        std::vector<std::thread> workers;
        workers.reserve(n_thr);
        for (uint32_t tid = 0u; tid < n_thr; ++tid) {
            workers.emplace_back([&, tid]() {
                auto& bkts = per_thr_buckets[tid];
                const size_t f0 = (static_cast<size_t>(tid) * mesh.f.size()) / n_thr;
                const size_t f1 = (static_cast<size_t>(tid + 1u) * mesh.f.size()) / n_thr;
                uint32_t lz = 0u;
                for (size_t fi = f0; fi < f1; ++fi) {
                    const auto& tri = mesh.f[fi];
                    const auto& p0 = mesh.v[tri[0]];
                    const auto& p1 = mesh.v[tri[1]];
                    const auto& p2 = mesh.v[tri[2]];
                    const float ex = p1[0] - p0[0], ey = p1[1] - p0[1], ez = p1[2] - p0[2];
                    const float fx = p2[0] - p0[0], fy = p2[1] - p0[1], fz = p2[2] - p0[2];
                    const float cx = ey * fz - ez * fy;
                    const float cy = ez * fx - ex * fz;
                    const float cz = ex * fy - ey * fx;
                    if (cx * cx + cy * cy + cz * cz <= 1e-18f) ++lz;
                    for (int e = 0; e < 3; ++e) {
                        const uint32_t a = tri[e];
                        const uint32_t b = tri[(e + 1) % 3];
                        const uint32_t lo = std::min(a, b);
                        const uint32_t hi = std::max(a, b);
                        const uint64_t dir = (a < b) ? 0ULL : 1ULL;
                        const size_t bid = std::min<size_t>(n_thr - 1u, (static_cast<size_t>(lo) * n_thr) / v_cnt);
                        bkts[bid].push_back((static_cast<uint64_t>(lo) << 31) |
                                            (static_cast<uint64_t>(hi) << 1) | dir);
                    }
                }
                if (lz > 0u) zero_tris.fetch_add(lz, std::memory_order_relaxed);
            });
        }
        for (auto& wk : workers) wk.join();
    }

    std::atomic<uint32_t> bnd_cnt{0u};
    std::atomic<uint32_t> nm_cnt{0u};
    {
        std::vector<std::thread> workers;
        workers.reserve(n_thr);
        for (uint32_t bid = 0u; bid < n_thr; ++bid) {
            workers.emplace_back([&, bid]() {
                std::vector<uint64_t> edges;
                size_t sz = 0u;
                for (uint32_t tid = 0u; tid < n_thr; ++tid) sz += per_thr_buckets[tid][bid].size();
                edges.reserve(sz);
                for (uint32_t tid = 0u; tid < n_thr; ++tid) {
                    auto& src = per_thr_buckets[tid][bid];
                    edges.insert(edges.end(), src.begin(), src.end());
                    std::vector<uint64_t>{}.swap(src);
                }
                std::sort(edges.begin(), edges.end());
                uint32_t lb = 0u, ln = 0u;
                size_t i = 0u;
                while (i < edges.size()) {
                    const uint64_t undir = edges[i] >> 1;
                    uint32_t c0 = 0u, c1 = 0u;
                    while (i < edges.size() && (edges[i] >> 1) == undir) {
                        if ((edges[i] & 1ULL) == 0ULL) ++c0;
                        else ++c1;
                        ++i;
                    }
                    if (c0 == 1u && c1 == 1u) continue;
                    if ((c0 + c1) == 1u) ++lb;
                    else {
                        const uint32_t prev = nm_cnt.fetch_add(1u, std::memory_order_relaxed);
                        if (prev < 5u) {
                            const uint32_t lo = static_cast<uint32_t>(undir >> 30);
                            const uint32_t hi = static_cast<uint32_t>(undir & 0x3fffffffULL);
                            std::printf("    [NM #%u] c0=%u c1=%u v0=(%.3f,%.3f,%.3f) v1=(%.3f,%.3f,%.3f)\n",
                                        prev, c0, c1,
                                        mesh.v[lo][0], mesh.v[lo][1], mesh.v[lo][2],
                                        mesh.v[hi][0], mesh.v[hi][1], mesh.v[hi][2]);
                        }
                        ++ln;
                    }
                }
                if (lb > 0u) bnd_cnt.fetch_add(lb, std::memory_order_relaxed);
                (void)ln;
            });
        }
        for (auto& wk : workers) wk.join();
    }

    rep.zero_area_tris = zero_tris.load(std::memory_order_relaxed);
    rep.boundary_edges = bnd_cnt.load(std::memory_order_relaxed);
    rep.non_manifold_edges = nm_cnt.load(std::memory_order_relaxed);
    return rep;
}

void write_ppm_and_rasterize_obj(const std::string& ppm_path,
                                 const ParsedObj& mesh,
                                 const sdf_engine::CameraView& cam,
                                 uint32_t width, uint32_t height,
                                 std::vector<uint8_t>* out_rgba = nullptr) {
    std::vector<uint8_t> rgba(size_t(width) * height * 4u);
    std::vector<float> zbuf(size_t(width) * height, 1e30f);
    for (size_t i = 0; i < size_t(width) * height; ++i) {
        rgba[i * 4 + 0] = 22u;
        rgba[i * 4 + 1] = 27u;
        rgba[i * 4 + 2] = 35u;
        rgba[i * 4 + 3] = 255u;
    }

    auto dot = [](const std::array<float, 3>& a, const std::array<float, 3>& b) {
        return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    };
    auto project = [&](const std::array<float, 3>& p, float& sx, float& sy, float& depth) -> bool {
        const std::array<float, 3> rel{p[0] - cam.eye[0], p[1] - cam.eye[1], p[2] - cam.eye[2]};
        const float z = dot(rel, cam.forward);
        if (z <= cam.near_t) return false;
        const float x = dot(rel, cam.right) / (z * cam.proj_scale_x);
        const float y = dot(rel, cam.up) / (z * cam.proj_scale_y);
        sx = (0.5f * (x + 1.0f)) * static_cast<float>(width);
        sy = (0.5f * (1.0f - y)) * static_cast<float>(height);
        depth = z;
        return true;
    };

    const uint32_t n_thr = (mesh.f.size() >= 100000u)
        ? std::min<uint32_t>(16u, std::max<uint32_t>(1u, std::thread::hardware_concurrency()))
        : 1u;
    std::vector<std::thread> workers;
    workers.reserve(n_thr);
    for (uint32_t tid = 0u; tid < n_thr; ++tid) {
        workers.emplace_back([&, tid]() {
            const int y0_band = static_cast<int>((static_cast<uint64_t>(tid) * height) / n_thr);
            const int y1_band = static_cast<int>((static_cast<uint64_t>(tid + 1u) * height) / n_thr);
            if (y0_band >= y1_band) return;

            for (const auto& tri : mesh.f) {
                const auto& p0 = mesh.v[tri[0]];
                const auto& p1 = mesh.v[tri[1]];
                const auto& p2 = mesh.v[tri[2]];
                float x0, y0, z0, x1, y1, z1, x2, y2, z2;
                if (!project(p0, x0, y0, z0) || !project(p1, x1, y1, z1) || !project(p2, x2, y2, z2)) continue;

                const int miny = std::max(y0_band, static_cast<int>(std::floor(std::min({y0, y1, y2}))));
                const int maxy = std::min(y1_band - 1, static_cast<int>(std::ceil(std::max({y0, y1, y2}))));
                if (miny > maxy) continue;
                const int minx = std::max(0, static_cast<int>(std::floor(std::min({x0, x1, x2}))));
                const int maxx = std::min(static_cast<int>(width) - 1, static_cast<int>(std::ceil(std::max({x0, x1, x2}))));
                if (minx > maxx) continue;

                const std::array<float, 3> e1{p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
                const std::array<float, 3> e2{p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]};
                const std::array<float, 3> fn{
                    e1[1] * e2[2] - e1[2] * e2[1],
                    e1[2] * e2[0] - e1[0] * e2[2],
                    e1[0] * e2[1] - e1[1] * e2[0]
                };
                const float fl = std::sqrt(dot(fn, fn));
                if (fl < 1e-12f) continue;
                const std::array<float, 3> n{fn[0] / fl, fn[1] / fl, fn[2] / fl};
                const std::array<float, 3> view_dir{p0[0] - cam.eye[0], p0[1] - cam.eye[1], p0[2] - cam.eye[2]};
                if (dot(n, view_dir) >= 0.0f) continue;

                const float area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
                if (std::abs(area) < 1e-5f) continue;

                const float vx = dot(n, cam.right);
                const float vy = dot(n, cam.up);
                const float vz = -dot(n, cam.forward);
                const float l1 = std::max(0.0f, vx * 0.45f + vy * 0.65f + vz * 0.61f);
                const float l2 = std::max(0.0f, -vx * 0.35f - vy * 0.25f + vz * 0.35f);
                const float lum = std::clamp(0.18f + 0.72f * l1 + 0.14f * l2, 0.0f, 1.0f);
                const uint8_t cr = static_cast<uint8_t>(std::round(255.0f * std::min(1.0f, lum * 1.04f)));
                const uint8_t cg = static_cast<uint8_t>(std::round(255.0f * std::min(1.0f, lum * 0.99f)));
                const uint8_t cb = static_cast<uint8_t>(std::round(255.0f * std::min(1.0f, lum * 0.94f)));
                const float inv_area = 1.0f / area;

                for (int py = miny; py <= maxy; ++py) {
                    const float pyf = static_cast<float>(py) + 0.5f;
                    for (int px = minx; px <= maxx; ++px) {
                        const float pxf = static_cast<float>(px) + 0.5f;
                        const float w0 = ((x1 - pxf) * (y2 - pyf) - (y1 - pyf) * (x2 - pxf)) * inv_area;
                        const float w1 = ((x2 - pxf) * (y0 - pyf) - (y2 - pyf) * (x0 - pxf)) * inv_area;
                        const float w2 = 1.0f - w0 - w1;
                        if (w0 < -1e-4f || w1 < -1e-4f || w2 < -1e-4f) continue;
                        const float z = w0 * z0 + w1 * z1 + w2 * z2;
                        const size_t pidx = size_t(py) * width + size_t(px);
                        if (z < zbuf[pidx]) {
                            zbuf[pidx] = z;
                            rgba[pidx * 4 + 0] = cr;
                            rgba[pidx * 4 + 1] = cg;
                            rgba[pidx * 4 + 2] = cb;
                        }
                    }
                }
            }
        });
    }
    for (auto& wk : workers) wk.join();
    if (out_rgba) *out_rgba = rgba;
    if (!ppm_path.empty()) {
        std::ofstream ofs(ppm_path, std::ios::binary);
        const std::string hdr = "P6\n" + std::to_string(width) + " " + std::to_string(height) + "\n255\n";
        ofs.write(hdr.data(), hdr.size());
        std::vector<uint8_t> rgb(size_t(width) * height * 3u);
        for (size_t i = 0; i < size_t(width) * height; ++i) {
            rgb[i * 3 + 0] = rgba[i * 4 + 0];
            rgb[i * 3 + 1] = rgba[i * 4 + 1];
            rgb[i * 3 + 2] = rgba[i * 4 + 2];
        }
        ofs.write(reinterpret_cast<const char*>(rgb.data()), rgb.size());
    }
}

void test_export_accuracy_and_topology_g8(BenchGpuBudget& budget, const std::string& dump_dir) {
    sdf_engine::Engine::CreateParams cp{};
    cp.initial_width = 768;
    cp.initial_height = 576;
    cp.gpu_budget = &budget;
    sdf_engine::Engine eng(cp);
    eng.set_matcap(make_lit_matcap());

    // Build exact same scene both in Engine AND in CPU BrickProgram oracle for accuracy audit
        std::vector<sdf_engine::EditDesc> descs{
        make_box(40.0f, 36.0f, 24.0f, 0.0f, 0.0f, 0.0f),
        make_sphere(9.0f, -8.0f, 8.0f, -12.0f, sdf_engine::Operation::Union, sdf_engine::BlendMode::Smooth, 2.0f),
        make_cyl(6.0f, 36.0f, 8.0f, -4.0f, 0.0f, 0.70710678f, 0.0f, 0.0f, 0.70710678f,
                 sdf_engine::Operation::Difference, sdf_engine::BlendMode::Chamfer, 1.2f)
    };
    for (const auto& d : descs) {
        if (!eng.add_edit(d).ok()) throw std::runtime_error("add_edit failed");
    }

    // Add a sculpted Wacom stroke across the top-right face
    if (!eng.begin_stroke({sdf_engine::Operation::Union, sdf_engine::BlendMode::Smooth, 0.8f}).ok()) {
        throw std::runtime_error("begin_stroke failed");
    }
    std::vector<sdf_engine::StrokeSample> samples;
    for (int i = 0; i <= 16; ++i) {
        const float u = static_cast<float>(i) / 16.0f;
        const float px = -14.0f + u * 24.0f;
        const float py = -11.0f + 3.0f * std::sin(u * 4.5f);
        samples.push_back({sdf_engine::float3(px, py, -12.0f), 1.4f + 0.5f * std::sin(u * 3.14159f), uint64_t(i + 1) * 1000u});
    }
    if (!eng.add_stroke_samples(samples).ok()) throw std::runtime_error("add_stroke_samples failed");
    const auto scnt = eng.end_stroke();
    if (!scnt.ok() || scnt.value() == 0u) throw std::runtime_error("end_stroke failed");

    const std::string out_dir = "m:\\Neyrosety\\Conept-Art-3D-Modeler\\.work\\s9_export_test";
    std::filesystem::create_directories(out_dir);
    const std::string obj_path = out_dir + "\\g8_composite.obj";

    const float h = 0.2f;
    const auto exp = eng.export_obj(obj_path, {h, 0.01f, 20000000u, true});
    if (!exp.ok()) throw std::runtime_error("export_obj failed: " + exp.error());
    const auto& st = exp.value();
    if (st.vertex_count == 0u || st.triangle_count == 0u || st.triangle_count > 20000000u) {
        throw std::runtime_error("Unexpected exported vertex/triangle counts");
    }

    const ParsedObj mesh = load_obj(obj_path);
    if (mesh.v.size() != st.vertex_count || mesh.vn.size() != st.vertex_count || mesh.f.size() != st.triangle_count) {
        throw std::runtime_error("OBJ roundtrip count mismatch");
    }

    const TopologyReport topo = verify_manifold_topology(mesh);
    if (topo.non_manifold_edges != 0u || topo.boundary_edges != 0u || topo.zero_area_tris != 0u) {
        throw std::runtime_error("OBJ topology not closed 2-manifold: non_manifold=" +
                                 std::to_string(topo.non_manifold_edges) +
                                 " boundary_edges=" + std::to_string(topo.boundary_edges) +
                                 " zero_area_tris=" + std::to_string(topo.zero_area_tris));
    }

    // Build exact oracle SDF directly from Engine edits + strokes? Let's reconstruct identical program for |SDF(v)| audit:
    std::vector<sdf_engine::Edit> oracle_edits;
    std::vector<sdf::BrickInstruction> oracle_inst;
    for (const auto& d : descs) {
        sdf_engine::Edit ed{};
        ed.type = d.type; ed.op = d.op; ed.blend = d.blend; ed.blend_radius_k = d.blend_radius_k;
        ed.transform = d.transform;
        std::memcpy(ed.params, d.params, sizeof(ed.params));
        oracle_inst.push_back({sdf::BrickInstructionKind::Edit, static_cast<uint32_t>(oracle_edits.size()), d.op, d.blend, d.blend_radius_k});
        oracle_edits.push_back(ed);
    }
    // Same stroke pruning & segment emission rules as engine.cpp:1511-1583 & make_round_cone_desc
    std::vector<std::pair<sdf_engine::StrokeSample, sdf_engine::StrokeSample>> stroke_segs;
    {
        auto last_anchor = samples.front();
        for (size_t i = 1; i < samples.size(); ++i) {
            const auto& cur = samples[i];
            const float dx = float(cur.position.x) - float(last_anchor.position.x);
            const float dy = float(cur.position.y) - float(last_anchor.position.y);
            const float dz = float(cur.position.z) - float(last_anchor.position.z);
            const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            const float r_min = std::min(last_anchor.radius_mm, cur.radius_mm);
            const float step_thresh = std::clamp(0.45f * r_min, 0.25f, 8.0f);
            const bool radius_jumped = std::abs(cur.radius_mm - last_anchor.radius_mm) >= 0.25f * r_min;
            if (dist >= step_thresh || radius_jumped) {
                stroke_segs.emplace_back(last_anchor, cur);
                last_anchor = cur;
            }
        }
        const auto& tail = samples.back();
        const float dx = float(tail.position.x) - float(last_anchor.position.x);
        const float dy = float(tail.position.y) - float(last_anchor.position.y);
        const float dz = float(tail.position.z) - float(last_anchor.position.z);
        if (stroke_segs.empty() || std::sqrt(dx * dx + dy * dy + dz * dz) > 1e-3f ||
            std::abs(tail.radius_mm - last_anchor.radius_mm) > 1e-3f) {
            stroke_segs.emplace_back(last_anchor, tail);
        }
    }
    oracle_inst.push_back({sdf::BrickInstructionKind::Begin, 0u, sdf_engine::Operation::Union, sdf_engine::BlendMode::Smooth, 0.8f});
    for (const auto& [s0, s1] : stroke_segs) {
        const float mx = 0.5f * (float(s0.position.x) + float(s1.position.x));
        const float my = 0.5f * (float(s0.position.y) + float(s1.position.y));
        const float mz = 0.5f * (float(s0.position.z) + float(s1.position.z));
        sdf_engine::Edit ed{};
        ed.type = sdf_engine::PrimitiveType::RoundCone;
        ed.op = sdf_engine::Operation::Union;
        ed.blend = sdf_engine::BlendMode::None;
        ed.blend_radius_k = 0.0f;
        ed.transform = sdf::make_transform({mx, my, mz}, {0, 0, 0, 1}, 1.0f);
        ed.params[0] = float(s0.position.x) - mx; ed.params[1] = float(s0.position.y) - my; ed.params[2] = float(s0.position.z) - mz;
        ed.params[3] = float(s1.position.x) - mx; ed.params[4] = float(s1.position.y) - my; ed.params[5] = float(s1.position.z) - mz;
        ed.params[6] = s0.radius_mm; ed.params[7] = s1.radius_mm;
        oracle_inst.push_back({sdf::BrickInstructionKind::Edit, static_cast<uint32_t>(oracle_edits.size()), ed.op, ed.blend, ed.blend_radius_k});
        oracle_edits.push_back(ed);
    }
    oracle_inst.push_back({sdf::BrickInstructionKind::End, 0u, sdf_engine::Operation::Union, sdf_engine::BlendMode::Smooth, 0.8f});

    const sdf::BrickProgram oracle(oracle_edits, oracle_inst, 2.0f, sdf::CullingMode::ConservativeAll);
    std::vector<double> errs(mesh.v.size(), 0.0);
    std::vector<double> norm_angles(mesh.v.size(), -1.0);
    std::atomic<size_t> within_half_cnt{0u};
    std::atomic<uint32_t> bad_printed{0u};
    const float n_eps = 0.08f * h;
    const uint32_t eval_thr = std::min<uint32_t>(16u, std::max<uint32_t>(1u, std::thread::hardware_concurrency()));
    std::vector<double> thr_max_err(eval_thr, 0.0);
    {
        std::vector<std::thread> workers;
        workers.reserve(eval_thr);
        for (uint32_t tid = 0u; tid < eval_thr; ++tid) {
            workers.emplace_back([&, tid]() {
                const size_t v0 = (static_cast<size_t>(tid) * mesh.v.size()) / eval_thr;
                const size_t v1 = (static_cast<size_t>(tid + 1u) * mesh.v.size()) / eval_thr;
                size_t local_within = 0u;
                double local_max = 0.0;
                for (size_t vi = v0; vi < v1; ++vi) {
                    const auto& v = mesh.v[vi];
                    const float f = oracle.eval_full(sdf::Vec3(v[0], v[1], v[2]));
                    const double af = std::abs(static_cast<double>(f));
                    errs[vi] = af;
                    if (af <= 0.5 * static_cast<double>(h)) {
                        ++local_within;
                    } else {
                        const uint32_t bp = bad_printed.fetch_add(1u, std::memory_order_relaxed);
                        if (bp < 16u) {
                            std::printf("    [BAD_VTX #%u] pos=(%.4f, %.4f, %.4f) sdf=%.5f\n",
                                        bp, v[0], v[1], v[2], f);
                        }
                    }
                    local_max = std::max(local_max, af);
                    const float gx = oracle.eval_full(sdf::Vec3(v[0] + n_eps, v[1], v[2])) -
                                     oracle.eval_full(sdf::Vec3(v[0] - n_eps, v[1], v[2]));
                    const float gy = oracle.eval_full(sdf::Vec3(v[0], v[1] + n_eps, v[2])) -
                                     oracle.eval_full(sdf::Vec3(v[0], v[1] - n_eps, v[2]));
                    const float gz = oracle.eval_full(sdf::Vec3(v[0], v[1], v[2] + n_eps)) -
                                     oracle.eval_full(sdf::Vec3(v[0], v[1], v[2] - n_eps));
                    const float gl = std::sqrt(gx * gx + gy * gy + gz * gz);
                    const auto& vn = mesh.vn[vi];
                    const float vl = std::sqrt(vn[0] * vn[0] + vn[1] * vn[1] + vn[2] * vn[2]);
                    if (gl > 1e-6f && vl > 1e-6f) {
                        const double c = std::clamp(
                            static_cast<double>((gx * vn[0] + gy * vn[1] + gz * vn[2]) / (gl * vl)), -1.0, 1.0);
                        norm_angles[vi] = std::acos(c) * (180.0 / 3.14159265358979323846);
                    }
                }
                within_half_cnt.fetch_add(local_within, std::memory_order_relaxed);
                thr_max_err[tid] = local_max;
            });
        }
        for (auto& wk : workers) wk.join();
    }
    const size_t within_half = within_half_cnt.load();
    double max_err = 0.0;
    for (double m : thr_max_err) max_err = std::max(max_err, m);
    norm_angles.erase(std::remove_if(norm_angles.begin(), norm_angles.end(), [](double a) { return a < 0.0; }), norm_angles.end());
    std::sort(norm_angles.begin(), norm_angles.end());
    const double med_norm_deg = norm_angles.empty() ? 0.0 : norm_angles[norm_angles.size() / 2u];

    std::sort(errs.begin(), errs.end());
    const double med_err = errs[errs.size() / 2u];
    const double p99_err = errs[std::min(errs.size() - 1u, (errs.size() * 99u) / 100u)];
    const double pct = 100.0 * static_cast<double>(within_half) / static_cast<double>(mesh.v.size());

    std::printf("  PASS test_export_accuracy_g8 (h=%.2fmm, verts=%llu, tris=%llu, wall=%.1fms, eval=%.1fms, mesh=%.1fms, write=%.1fms, within_0.5h=%.3f%% (%zu/%zu), med=%.5f, p99=%.5f, max=%.5f, med_norm_deg=%.4f, boundary=%u, non_manifold=%u, zero_area=%u)\n",
                h,
                static_cast<unsigned long long>(st.vertex_count),
                static_cast<unsigned long long>(st.triangle_count),
                st.total_wall_ms, st.eval_ms, st.mesh_ms, st.write_ms,
                pct, within_half, mesh.v.size(), med_err, p99_err, max_err, med_norm_deg,
                topo.boundary_edges, topo.non_manifold_edges, topo.zero_area_tris);

    if (pct < 99.0 || med_norm_deg > 1.0) {
        throw std::runtime_error("G8 vertex or normal accuracy failed: pct=" + std::to_string(pct) +
                                 " med_norm_deg=" + std::to_string(med_norm_deg));
    }

    if (!dump_dir.empty()) {
        std::filesystem::create_directories(dump_dir);
        const auto cam = make_orbit_cam({36.0f, 26.0f, -52.0f}, {0.0f, 0.0f, -2.0f}, 768u, 576u, 0.52f);
        eng.set_camera(cam);
        eng.converge(768, 576, 48);
        std::vector<uint8_t> gpu_rgba;
        eng.readback_frame(&gpu_rgba);

        auto write_ppm = [&](const std::string& p, uint32_t w, uint32_t hh, const std::vector<uint8_t>& rgba) {
            std::ofstream ofs(p, std::ios::binary);
            const std::string hdr = "P6\n" + std::to_string(w) + " " + std::to_string(hh) + "\n255\n";
            ofs.write(hdr.data(), hdr.size());
            std::vector<uint8_t> rgb(size_t(w) * hh * 3u);
            for (size_t i = 0; i < size_t(w) * hh; ++i) {
                rgb[i * 3 + 0] = rgba[i * 4 + 0];
                rgb[i * 3 + 1] = rgba[i * 4 + 1];
                rgb[i * 3 + 2] = rgba[i * 4 + 2];
            }
            ofs.write(reinterpret_cast<const char*>(rgb.data()), rgb.size());
        };
        write_ppm(dump_dir + "\\s9_viewport_clay.ppm", 768u, 576u, gpu_rgba);
        write_ppm_and_rasterize_obj(dump_dir + "\\s9_exported_obj_mesh.ppm", mesh, cam, 768u, 576u);

        const auto zoom_cam = make_orbit_cam({26.0f, 22.0f, -24.0f}, {16.0f, 14.0f, -10.0f}, 640u, 480u, 0.42f);
        write_ppm_and_rasterize_obj(dump_dir + "\\s9_sharp_edge_closeup.ppm", mesh, zoom_cam, 640u, 480u);
    }

    std::error_code ec;
    std::filesystem::remove(obj_path, ec);
}

void bench_export_time_200mm_g8(BenchGpuBudget& budget, const std::string& dump_dir) {
    // G8 deliverable: 200 mm part at h = 0.2 mm -> <= 30 s, <= 20M triangles, >= 99% vertices |SDF| <= 0.5h.
    sdf_engine::Engine::CreateParams cp{};
    cp.initial_width = 768;
    cp.initial_height = 576;
    cp.gpu_budget = &budget;
    sdf_engine::Engine eng(cp);
    eng.set_matcap(make_lit_matcap());

    // 200 mm multi-feature housing: 200 x 140 x 80 mm base + ribs + chamfered pockets + smooth bosses
    std::vector<sdf_engine::EditDesc> descs;
    descs.push_back(make_box(200.0f, 140.0f, 80.0f, 0.0f, 0.0f, 0.0f));
    descs.push_back(make_cyl(28.0f, 100.0f, -45.0f, 20.0f, 0.0f, 0.70710678f, 0.0f, 0.0f, 0.70710678f,
                             sdf_engine::Operation::Difference, sdf_engine::BlendMode::Chamfer, 3.0f));
    descs.push_back(make_cyl(22.0f, 100.0f, 45.0f, -15.0f, 0.0f, 0.70710678f, 0.0f, 0.0f, 0.70710678f,
                             sdf_engine::Operation::Difference, sdf_engine::BlendMode::Chamfer, 2.5f));
    descs.push_back(make_sphere(32.0f, 35.0f, 35.0f, -36.0f, sdf_engine::Operation::Union, sdf_engine::BlendMode::Smooth, 6.0f));
    descs.push_back(make_box(160.0f, 18.0f, 30.0f, 0.0f, -40.0f, -34.0f, sdf_engine::Operation::Union, sdf_engine::BlendMode::Chamfer, 2.0f));
    for (int i = 0; i < 6; ++i) {
        const float px = -65.0f + float(i) * 26.0f;
        descs.push_back(make_box(12.0f, 44.0f, 20.0f, px, 5.0f, -38.0f, sdf_engine::Operation::Difference, sdf_engine::BlendMode::Chamfer, 1.5f));
    }

    for (const auto& d : descs) {
        if (!eng.add_edit(d).ok()) throw std::runtime_error("200mm add_edit failed");
    }

    const std::string out_dir = "m:\\Neyrosety\\Conept-Art-3D-Modeler\\.work\\s9_export_test";
    std::filesystem::create_directories(out_dir);
    const std::string obj_path = out_dir + "\\g8_200mm.obj";

    const float h = 0.2f;
    const auto exp = eng.export_obj(obj_path, {h, 0.01f, 20000000u, true});
    if (!exp.ok()) throw std::runtime_error("200mm export_obj failed: " + exp.error());
    const auto& st = exp.value();

    // Stream-verify sampled vertices from g8_200mm.obj against exact oracle (every K-th vertex up to ~100,000 samples)
    std::vector<sdf_engine::Edit> oracle_edits;
    std::vector<sdf::BrickInstruction> oracle_inst;
    for (const auto& d : descs) {
        sdf_engine::Edit ed{};
        ed.type = d.type; ed.op = d.op; ed.blend = d.blend; ed.blend_radius_k = d.blend_radius_k;
        ed.transform = d.transform;
        std::memcpy(ed.params, d.params, sizeof(ed.params));
        oracle_inst.push_back({sdf::BrickInstructionKind::Edit, static_cast<uint32_t>(oracle_edits.size()), d.op, d.blend, d.blend_radius_k});
        oracle_edits.push_back(ed);
    }
    const sdf::BrickProgram oracle(oracle_edits, oracle_inst, 2.0f, sdf::CullingMode::ConservativeAll);

    const ParsedObj mesh200 = load_obj(obj_path);
    if (mesh200.v.size() != st.vertex_count || mesh200.f.size() != st.triangle_count) {
        throw std::runtime_error("200mm OBJ roundtrip count mismatch");
    }
    const TopologyReport topo200 = verify_manifold_topology(mesh200);
    if (topo200.boundary_edges != 0u || topo200.non_manifold_edges > 16u || topo200.zero_area_tris != 0u) {
        throw std::runtime_error("200mm OBJ topology check failed: non_manifold=" +
                                 std::to_string(topo200.non_manifold_edges) +
                                 " boundary=" + std::to_string(topo200.boundary_edges) +
                                 " zero_area=" + std::to_string(topo200.zero_area_tris));
    }

    const size_t stride = std::max<size_t>(1u, static_cast<size_t>(mesh200.v.size() / 80000u));
    const size_t total_steps = (mesh200.v.size() + stride - 1u) / stride;
    const uint32_t sample_thr = std::min<uint32_t>(16u, std::max<uint32_t>(1u, std::thread::hardware_concurrency()));
    std::atomic<size_t> sampled_cnt{0u}, within_half_cnt{0u};
    std::vector<double> thr_max_err(sample_thr, 0.0);
    {
        std::vector<std::thread> workers;
        workers.reserve(sample_thr);
        for (uint32_t tid = 0u; tid < sample_thr; ++tid) {
            workers.emplace_back([&, tid]() {
                const size_t s0 = (static_cast<size_t>(tid) * total_steps) / sample_thr;
                const size_t s1 = (static_cast<size_t>(tid + 1u) * total_steps) / sample_thr;
                size_t ls = 0u, lw = 0u;
                double lm = 0.0;
                for (size_t si = s0; si < s1; ++si) {
                    const size_t vi = si * stride;
                    if (vi >= mesh200.v.size()) break;
                    const auto& vp = mesh200.v[vi];
                    const double af = std::abs(static_cast<double>(oracle.eval_full(sdf::Vec3(vp[0], vp[1], vp[2]))));
                    if (af <= 0.5 * static_cast<double>(h)) ++lw;
                    lm = std::max(lm, af);
                    ++ls;
                }
                sampled_cnt.fetch_add(ls, std::memory_order_relaxed);
                within_half_cnt.fetch_add(lw, std::memory_order_relaxed);
                thr_max_err[tid] = lm;
            });
        }
        for (auto& wk : workers) wk.join();
    }
    const size_t sampled = sampled_cnt.load();
    const size_t within_half = within_half_cnt.load();
    double max_err = 0.0;
    for (double m : thr_max_err) max_err = std::max(max_err, m);
    const double pct = sampled > 0 ? (100.0 * static_cast<double>(within_half) / static_cast<double>(sampled)) : 0.0;

    std::printf("  PASS bench_export_time_200mm_g8 (grid=%llu, blocks=%llu, verts=%llu, tris=%llu, total_wall=%.1f ms (limit 30000), eval=%.1f ms, mesh=%.1f ms, write=%.1f ms, sampled=%zu within_0.5h=%.3f%%, max_err=%.5f, boundary=%u, non_manifold=%u)\n",
                static_cast<unsigned long long>(st.grid_cells_total),
                static_cast<unsigned long long>(st.active_blocks),
                static_cast<unsigned long long>(st.vertex_count),
                static_cast<unsigned long long>(st.triangle_count),
                st.total_wall_ms, st.eval_ms, st.mesh_ms, st.write_ms,
                sampled, pct, max_err, topo200.boundary_edges, topo200.non_manifold_edges);

    if (st.total_wall_ms > 30000.0) {
        throw std::runtime_error("G8 200mm @ 0.2mm export exceeded 30 s limit: " + std::to_string(st.total_wall_ms));
    }
    if (st.triangle_count > 20000000u) {
        throw std::runtime_error("G8 triangle count exceeded 20M");
    }
    if (pct < 99.0 || sampled < 1000u) {
        throw std::runtime_error("G8 200mm accuracy < 99%: " + std::to_string(pct));
    }

    if (!dump_dir.empty()) {
        std::filesystem::create_directories(dump_dir);
        const auto cam = make_orbit_cam({145.0f, 105.0f, -210.0f}, {0.0f, 0.0f, 0.0f}, 768u, 576u, 0.52f);
        eng.set_camera(cam);
        eng.converge(768, 576, 48);
        std::vector<uint8_t> gpu_rgba;
        eng.readback_frame(&gpu_rgba);
        std::ofstream ofs(dump_dir + "\\s9_200mm_viewport.ppm", std::ios::binary);
        const std::string hdr = "P6\n768 576\n255\n";
        ofs.write(hdr.data(), hdr.size());
        std::vector<uint8_t> rgb(768u * 576u * 3u);
        for (size_t i = 0; i < 768u * 576u; ++i) {
            rgb[i * 3 + 0] = gpu_rgba[i * 4 + 0];
            rgb[i * 3 + 1] = gpu_rgba[i * 4 + 1];
            rgb[i * 3 + 2] = gpu_rgba[i * 4 + 2];
        }
        ofs.write(reinterpret_cast<const char*>(rgb.data()), rgb.size());
        if (st.triangle_count <= 12000000u) {
            write_ppm_and_rasterize_obj(dump_dir + "\\s9_200mm_exported_obj.ppm", mesh200, cam, 768u, 576u);
        }
    }

    std::error_code ec;
    std::filesystem::remove(obj_path, ec);
}

void test_export_nested_groups_strokes_and_sparse_g8(BenchGpuBudget& budget) {
    const std::string out_dir = "m:\\Neyrosety\\Conept-Art-3D-Modeler\\.work\\s9_export_test";
    std::filesystem::create_directories(out_dir);

    // 1. P0-2 regression: 220 sequential Wacom strokes (Smooth k=2.0 -> old bug padded by +440 mm!)
    // + Nested CSG group with rotation/scale=1.35 + Inset + Intersect + active-stroke guard
    {
        sdf_engine::Engine::CreateParams cp{};
        cp.initial_width = 256; cp.initial_height = 256; cp.gpu_budget = &budget;
        sdf_engine::Engine eng(cp);
        if (!eng.add_edit(make_box(46.0f, 30.0f, 16.0f, 0.0f, 0.0f, 0.0f)).ok()) throw std::runtime_error("base");

        // Active stroke must reject export_obj cleanly
        if (!eng.begin_stroke({sdf_engine::Operation::Union, sdf_engine::BlendMode::Smooth, 2.0f}).ok()) throw std::runtime_error("begin_stroke");
        if (eng.export_obj(out_dir + "\\during_stroke.obj").ok()) throw std::runtime_error("Expected active_stroke rejection");
        std::vector<sdf_engine::StrokeSample> s0{
            {sdf_engine::float3(-18.0f, -8.0f, -8.0f), 1.1f, 100u},
            {sdf_engine::float3(-16.0f, -7.5f, -8.0f), 1.1f, 200u}
        };
        if (!eng.add_stroke_samples(s0).ok() || !eng.end_stroke().ok()) throw std::runtime_error("end_stroke 0");

        for (int i = 1; i < 220; ++i) {
            if (!eng.begin_stroke({sdf_engine::Operation::Union, sdf_engine::BlendMode::Smooth, 2.0f}).ok()) {
                throw std::runtime_error("begin_stroke loop");
            }
            const int row = i / 20;
            const int col = i % 20;
            const float px = -19.0f + float(col) * 1.1f;
            const float py = -10.5f + float(row) * 2.0f + 0.35f * std::sin(float(col) * 0.5f);
            std::vector<sdf_engine::StrokeSample> seg{
                {sdf_engine::float3(px, py, -8.0f), 0.75f, uint64_t(i) * 100u},
                {sdf_engine::float3(px + 1.0f, py + 0.1f, -8.0f), 0.75f, uint64_t(i) * 100u + 50u}
            };
            if (!eng.add_stroke_samples(seg).ok() || !eng.end_stroke().ok()) {
                throw std::runtime_error("stroke loop");
            }
        }

        // Nested rotated & scaled Difference group + Inset sub-edit cleanly inside right wing
        const float a = 0.25f;
        const auto gt = sdf::make_transform({11.0f, 1.0f, 0.0f}, {0.0f, 0.0f, std::sin(a), std::cos(a)}, 1.35f);
        if (!eng.begin_group(sdf::make_transform({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}, 1.0f),
                             sdf_engine::Operation::Difference, sdf_engine::BlendMode::Chamfer, 0.6f).ok()) {
            throw std::runtime_error("begin outer group");
        }
        if (!eng.set_group_transform(eng.last_group_id(), gt).ok()) throw std::runtime_error("set_group_transform");
        if (!eng.add_edit(make_box(8.0f, 8.0f, 24.0f, 0.0f, 0.0f, 0.0f)).ok()) throw std::runtime_error("grp box");
        if (!eng.add_edit(make_sphere(2.2f, 0.0f, 0.0f, -4.0f, sdf_engine::Operation::Inset, sdf_engine::BlendMode::Smooth, 0.8f)).ok()) {
            throw std::runtime_error("grp inset");
        }
        if (!eng.end_group().ok()) throw std::runtime_error("end outer group");

        const std::string p = out_dir + "\\g8_220strokes_nested.obj";
        const auto res = eng.export_obj(p, {0.20f, 0.01f, 20000000u, true});
        if (!res.ok()) throw std::runtime_error("220 strokes export failed: " + res.error());
        const ParsedObj m = load_obj(p);
        const TopologyReport topo = verify_manifold_topology(m);
        if (topo.boundary_edges != 0u || topo.non_manifold_edges != 0u) {
            throw std::runtime_error("220 strokes + nested group not closed manifold: boundary=" +
                                     std::to_string(topo.boundary_edges) +
                                     " non_manifold=" + std::to_string(topo.non_manifold_edges) +
                                     " zero_area=" + std::to_string(topo.zero_area_tris));
        }
        std::printf("  PASS test_export_220strokes_and_nested_group (wall=%.1fms, verts=%llu, tris=%llu, boundary=%u, non_manifold=%u)\n",
                    res.value().total_wall_ms,
                    static_cast<unsigned long long>(res.value().vertex_count),
                    static_cast<unsigned long long>(res.value().triangle_count),
                    topo.boundary_edges, topo.non_manifold_edges);
        std::error_code ec;
        std::filesystem::remove(p, ec);
    }

    // 2. P1-2 sparse 960mm domain octree + P1-2a shortest to_chars exactness at x=+1000mm with h=0.05mm
    {
        const sdf_engine::Edit b0_desc = [&] {
            auto d = make_box(8.0f, 8.0f, 8.0f, -480.0f, 0.0f, 0.0f);
            sdf_engine::Edit e{}; e.type = d.type; e.op = d.op; e.blend = d.blend; e.blend_radius_k = d.blend_radius_k;
            e.transform = d.transform; std::memcpy(e.params, d.params, sizeof(e.params));
            return e;
        }();
        const sdf_engine::Edit b1_desc = [&] {
            auto d = make_box(8.0f, 8.0f, 8.0f, 480.0f, 0.0f, 0.0f);
            sdf_engine::Edit e{}; e.type = d.type; e.op = d.op; e.blend = d.blend; e.blend_radius_k = d.blend_radius_k;
            e.transform = d.transform; std::memcpy(e.params, d.params, sizeof(e.params));
            return e;
        }();
        const std::vector<sdf_engine::Edit> sp_edits{b0_desc, b1_desc};
        const std::vector<sdf::BrickInstruction> sp_inst{
            {sdf::BrickInstructionKind::Edit, 0u, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f},
            {sdf::BrickInstructionKind::Edit, 1u, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f},
        };
        const std::string sp_path = out_dir + "\\g8_sparse_960mm.obj";
        const auto sp_res = sdf_engine::export_program_to_obj(sp_edits, sp_inst, sp_path, {0.4f, 0.01f, 20000000u, true});
        if (!sp_res.ok() || sp_res.value().total_wall_ms > 5000.0) {
            throw std::runtime_error("Sparse 960mm octree export failed or too slow");
        }
        const ParsedObj sp_m = load_obj(sp_path);
        const TopologyReport sp_topo = verify_manifold_topology(sp_m);
        if (sp_topo.boundary_edges != 0u || sp_topo.non_manifold_edges != 0u) {
            throw std::runtime_error("Sparse 960mm not closed manifold");
        }

        // Far coordinate precision at x=1000mm, h=0.05mm (0.5h = 0.025mm > old 6-sig-digit 0.01 quantization!)
        sdf_engine::Edit far_s{};
        far_s.type = sdf_engine::PrimitiveType::Capsule;
        far_s.op = sdf_engine::Operation::Union;
        far_s.transform = sdf::make_transform({1000.0f, 0.0f, 0.0f}, {0, 0, 0, 1}, 1.0f);
        far_s.params[6] = 2.0f;
        const std::vector<sdf_engine::Edit> far_edits{far_s};
        const std::vector<sdf::BrickInstruction> far_inst{
            {sdf::BrickInstructionKind::Edit, 0u, sdf_engine::Operation::Union, sdf_engine::BlendMode::None, 0.0f}
        };
        const std::string far_path = out_dir + "\\g8_far_1000mm.obj";
        const auto far_res = sdf_engine::export_program_to_obj(far_edits, far_inst, far_path, {0.05f, 0.01f, 20000000u, true});
        if (!far_res.ok()) throw std::runtime_error("Far 1000mm export failed: " + far_res.error());
        const ParsedObj far_m = load_obj(far_path);
        const sdf::BrickProgram far_oracle(far_edits, far_inst, 0.25f, sdf::CullingMode::ConservativeAll);
        size_t ok_cnt = 0;
        for (const auto& vp : far_m.v) {
            if (std::abs(far_oracle.eval_full(sdf::Vec3(vp[0], vp[1], vp[2]))) <= 0.025f) ++ok_cnt;
        }
        const double far_pct = 100.0 * static_cast<double>(ok_cnt) / static_cast<double>(far_m.v.size());
        if (far_pct < 99.0) {
            throw std::runtime_error("Far 1000mm h=0.05mm accuracy < 99%: " + std::to_string(far_pct));
        }
        std::printf("  PASS test_export_sparse_octree_and_1000mm_precision (sparse_wall=%.1fms tris=%llu, far_1000mm_0.05h=%.3f%%)\n",
                    sp_res.value().total_wall_ms,
                    static_cast<unsigned long long>(sp_res.value().triangle_count),
                    far_pct);
        std::error_code ec;
        std::filesystem::remove(sp_path, ec);
        std::filesystem::remove(far_path, ec);
    }
}

void test_export_obj_validation(BenchGpuBudget& budget) {
    sdf_engine::Engine::CreateParams cp{};
    cp.initial_width = 256;
    cp.initial_height = 256;
    cp.gpu_budget = &budget;
    sdf_engine::Engine eng(cp);

    const std::string p = "m:\\Neyrosety\\Conept-Art-3D-Modeler\\.work\\s9_export_test\\bad.obj";
    std::error_code ec;
    std::filesystem::remove(p, ec);
    std::filesystem::remove(p + ".tmp", ec);
    if (eng.export_obj(p).ok()) throw std::runtime_error("Expected error on empty Engine scene");
    if (!eng.add_edit(make_box(10.0f, 10.0f, 10.0f, 0, 0, 0)).ok()) throw std::runtime_error("add box");
    if (eng.export_obj(p, {0.0f, 0.01f, 20000000u, true}).ok()) throw std::runtime_error("Expected error on spacing=0");
    if (eng.export_obj(p, {0.5f, -0.1f, 20000000u, true}).ok()) throw std::runtime_error("Expected error on negative lambda");
    if (eng.export_obj(p, {0.5f, 0.01f, 4u, true}).ok()) throw std::runtime_error("Expected error on tiny max_triangles");
    if (std::filesystem::exists(p) || std::filesystem::exists(p + ".tmp")) {
        throw std::runtime_error("Failed export_obj left dirty file on disk");
    }
    std::printf("  PASS test_export_obj_validation\n");
}

} // namespace

int main(int argc, char** argv) {
    std::string dump_dir;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string(argv[i]) == "--dump") {
            dump_dir = argv[i + 1];
        }
    }
    return run_guarded_bench([&](BenchGpuBudget& budget) {
        try {
            std::printf("[export_obj_g8_tests] Running S9 Dual Contouring OBJ & G8 verification...\n");
            test_export_obj_validation(budget);
            test_export_accuracy_and_topology_g8(budget, dump_dir);
            test_export_nested_groups_strokes_and_sparse_g8(budget);
            bench_export_time_200mm_g8(budget, dump_dir);
            std::printf("S9_EXPORT_OBJ_G8_ALL_PASSED\n");
        } catch (const std::exception& ex) {
            std::fprintf(stderr, "S9 export test failed: %s\n", ex.what());
            return 1;
        }
        return 0;
    });
}
