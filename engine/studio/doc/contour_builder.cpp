#include "contour_builder.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <string_view>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>
#endif

namespace sdf_studio::doc {
namespace {

constexpr double kPi = 3.14159265358979323846;

struct Pt2 {
    double x = 0.0;
    double y = 0.0;
};

const ExtraField* find_extra(const CsgOpNode& node, std::string_view key) noexcept {
    for (const auto& ef : node.extra_fields) {
        if (ef.key == key) return &ef;
    }
    return nullptr;
}

float parse_ef_float(const CsgOpNode& node, std::string_view key, float fallback) noexcept {
    const auto* ef = find_extra(node, key);
    if (!ef || ef->value.empty()) return fallback;
    char* endp = nullptr;
    const double v = std::strtod(ef->value.c_str(), &endp);
    return (endp != ef->value.c_str() && std::isfinite(v)) ? static_cast<float>(v) : fallback;
}

std::vector<double> parse_number_list(std::string_view s) {
    std::vector<double> vals;
    const char* p = s.data();
    const char* end = p + s.size();
    while (p < end) {
        while (p < end && (std::isspace(static_cast<unsigned char>(*p)) || *p == ',' || *p == '[' || *p == ']')) {
            ++p;
        }
        if (p >= end) break;
        char* endp = nullptr;
        const double v = std::strtod(p, &endp);
        if (endp == p) {
            ++p;
            continue;
        }
        if (std::isfinite(v)) vals.push_back(v);
        p = endp;
    }
    return vals;
}

void append_loop_segments(const std::vector<Pt2>& pts, std::vector<sdf_engine::ContourSegGPU>& out) {
    if (pts.size() < 3u) return;
    for (size_t i = 0; i < pts.size(); ++i) {
        const Pt2& a = pts[i];
        const Pt2& b = pts[(i + 1u) % pts.size()];
        const double dx = b.x - a.x;
        const double dy = b.y - a.y;
        if (dx * dx + dy * dy <= 1e-10) continue;
        out.push_back(sdf_engine::ContourSegGPU{
            static_cast<float>(a.x), static_cast<float>(a.y),
            static_cast<float>(b.x), static_cast<float>(b.y)});
    }
}

void append_cubic_flatten(Pt2 p0, Pt2 p1, Pt2 p2, Pt2 p3, double tol, std::vector<Pt2>& loop, int depth = 0) {
    const double d1x = p1.x - p0.x, d1y = p1.y - p0.y;
    const double d2x = p2.x - p3.x, d2y = p2.y - p3.y;
    const double vx = p3.x - p0.x, vy = p3.y - p0.y;
    const double v2 = vx * vx + vy * vy;
    double err = 0.0;
    if (v2 > 1e-10) {
        const double inv_v = 1.0 / std::sqrt(v2);
        const double e1 = std::abs(d1x * vy - d1y * vx) * inv_v;
        const double e2 = std::abs(d2x * vy - d2y * vx) * inv_v;
        err = std::max(e1, e2);
    } else {
        err = std::max(std::hypot(d1x, d1y), std::hypot(p2.x - p0.x, p2.y - p0.y));
    }
    if (depth >= 6 || err <= tol) {
        loop.push_back(p3);
        return;
    }
    const Pt2 m01{0.5 * (p0.x + p1.x), 0.5 * (p0.y + p1.y)};
    const Pt2 m12{0.5 * (p1.x + p2.x), 0.5 * (p1.y + p2.y)};
    const Pt2 m23{0.5 * (p2.x + p3.x), 0.5 * (p2.y + p3.y)};
    const Pt2 m012{0.5 * (m01.x + m12.x), 0.5 * (m01.y + m12.y)};
    const Pt2 m123{0.5 * (m12.x + m23.x), 0.5 * (m12.y + m23.y)};
    const Pt2 mid{0.5 * (m012.x + m123.x), 0.5 * (m012.y + m123.y)};
    append_cubic_flatten(p0, m01, m012, mid, tol, loop, depth + 1);
    append_cubic_flatten(mid, m123, m23, p3, tol, loop, depth + 1);
}

void append_quad_flatten(Pt2 p0, Pt2 p1, Pt2 p2, double tol, std::vector<Pt2>& loop, int depth = 0) {
    const Pt2 c1{p0.x + (2.0 / 3.0) * (p1.x - p0.x), p0.y + (2.0 / 3.0) * (p1.y - p0.y)};
    const Pt2 c2{p2.x + (2.0 / 3.0) * (p1.x - p2.x), p2.y + (2.0 / 3.0) * (p1.y - p2.y)};
    append_cubic_flatten(p0, c1, c2, p2, tol, loop, depth);
}

std::vector<Pt2> fillet_closed_loop(const std::vector<Pt2>& poly, const std::vector<double>& vr) {
    const size_t n = poly.size();
    if (n < 3u) return poly;
    bool any_fillet = false;
    for (size_t i = 0; i < n && i < vr.size(); ++i) {
        if (vr[i] > 1e-4) {
            any_fillet = true;
            break;
        }
    }
    if (!any_fillet) return poly;

    std::vector<double> t_req(n, 0.0);
    std::vector<double> half_ang(n, 0.5 * kPi);
    std::vector<Pt2> u_vec(n), w_vec(n);
    std::vector<double> edge_len(n, 0.0);

    for (size_t i = 0; i < n; ++i) {
        const Pt2& A = poly[(i + n - 1u) % n];
        const Pt2& P = poly[i];
        const Pt2& B = poly[(i + 1u) % n];
        const double ux = A.x - P.x, uy = A.y - P.y;
        const double wx = B.x - P.x, wy = B.y - P.y;
        const double lu = std::hypot(ux, uy);
        const double lw = std::hypot(wx, wy);
        edge_len[i] = lw;
        if (lu <= 1e-6 || lw <= 1e-6) continue;
        u_vec[i] = {ux / lu, uy / lu};
        w_vec[i] = {wx / lw, wy / lw};
        const double dot_uw = std::clamp(u_vec[i].x * w_vec[i].x + u_vec[i].y * w_vec[i].y, -1.0, 1.0);
        const double theta = std::acos(dot_uw);
        half_ang[i] = 0.5 * theta;
        const double r_i = (i < vr.size()) ? std::max(0.0, vr[i]) : 0.0;
        if (r_i <= 1e-4 || theta >= kPi - 1e-3 || theta <= 1e-3) continue;
        t_req[i] = r_i / std::tan(0.5 * theta);
    }

    // Prevent adjacent fillets from overlapping on any edge
    for (size_t i = 0; i < n; ++i) {
        const size_t j = (i + 1u) % n;
        const double L = edge_len[i];
        if (L <= 1e-6) {
            t_req[i] = 0.0;
            t_req[j] = 0.0;
            continue;
        }
        const double sum_t = t_req[i] + t_req[j];
        if (sum_t > 0.94 * L) {
            const double scale = (0.94 * L) / sum_t;
            t_req[i] *= scale;
            t_req[j] *= scale;
        }
    }

    std::vector<Pt2> out;
    out.reserve(n * 8u);
    for (size_t i = 0; i < n; ++i) {
        const double t = t_req[i];
        if (t <= 1e-4) {
            out.push_back(poly[i]);
            continue;
        }
        const double ha = half_ang[i];
        const double sin_ha = std::sin(ha);
        const double tan_ha = std::tan(ha);
        if (sin_ha <= 1e-4 || tan_ha <= 1e-4) {
            out.push_back(poly[i]);
            continue;
        }
        const double r_eff = t * tan_ha;
        const Pt2 t1{poly[i].x + u_vec[i].x * t, poly[i].y + u_vec[i].y * t};
        const Pt2 t2{poly[i].x + w_vec[i].x * t, poly[i].y + w_vec[i].y * t};
        double bx = u_vec[i].x + w_vec[i].x;
        double by = u_vec[i].y + w_vec[i].y;
        const double bl = std::hypot(bx, by);
        if (bl <= 1e-6) {
            out.push_back(poly[i]);
            continue;
        }
        bx /= bl;
        by /= bl;
        const double d_c = r_eff / sin_ha;
        const Pt2 cen{poly[i].x + bx * d_c, poly[i].y + by * d_c};
        const double a1 = std::atan2(t1.y - cen.y, t1.x - cen.x);
        const double a2 = std::atan2(t2.y - cen.y, t2.x - cen.x);
        double da = a2 - a1;
        while (da > kPi) da -= 2.0 * kPi;
        while (da < -kPi) da += 2.0 * kPi;
        const int segs = std::clamp(static_cast<int>(std::ceil(std::abs(da) * 8.0 / kPi)), 3, 14);
        for (int s = 0; s <= segs; ++s) {
            const double ang = a1 + da * (static_cast<double>(s) / static_cast<double>(segs));
            out.push_back(Pt2{cen.x + r_eff * std::cos(ang), cen.y + r_eff * std::sin(ang)});
        }
    }
    return out;
}

ContourBuildResult finalize_loops_fit(std::vector<std::vector<Pt2>>& loops,
                                      double target_hx,
                                      double target_hy,
                                      bool center_and_fit) {
    ContourBuildResult res{};
    double min_x = 1e30, min_y = 1e30, max_x = -1e30, max_y = -1e30;
    size_t valid_pts = 0u;
    for (const auto& lp : loops) {
        if (lp.size() < 3u) continue;
        for (const auto& pt : lp) {
            min_x = std::min(min_x, pt.x);
            min_y = std::min(min_y, pt.y);
            max_x = std::max(max_x, pt.x);
            max_y = std::max(max_y, pt.y);
            ++valid_pts;
        }
    }
    if (valid_pts < 3u || !(max_x > min_x - 1e-6) || !(max_y > min_y - 1e-6)) {
        return res;
    }

    if (center_and_fit) {
        const double cx = 0.5 * (min_x + max_x);
        const double cy = 0.5 * (min_y + max_y);
        const double raw_w = std::max(1e-4, max_x - min_x);
        const double raw_h = std::max(1e-4, max_y - min_y);
        const double dst_w = std::max(0.1, 2.0 * target_hx);
        const double dst_h = std::max(0.1, 2.0 * target_hy);
        const double uni = std::min(dst_w / raw_w, dst_h / raw_h);
        min_x = 1e30; min_y = 1e30; max_x = -1e30; max_y = -1e30;
        for (auto& lp : loops) {
            if (lp.size() < 3u) continue;
            for (auto& pt : lp) {
                pt.x = (pt.x - cx) * uni;
                pt.y = (pt.y - cy) * uni;
                min_x = std::min(min_x, pt.x);
                min_y = std::min(min_y, pt.y);
                max_x = std::max(max_x, pt.x);
                max_y = std::max(max_y, pt.y);
            }
        }
    }

    for (const auto& lp : loops) {
        append_loop_segments(lp, res.segments);
    }
    if (res.segments.empty()) return res;

    const double half_w = std::max(0.05, std::max(std::abs(min_x), std::abs(max_x)));
    const double half_h = std::max(0.05, std::max(std::abs(min_y), std::abs(max_y)));
    res.bbox_w = static_cast<float>(2.0 * half_w);
    res.bbox_h = static_cast<float>(2.0 * half_h);
    res.valid = true;
    return res;
}

std::vector<Pt2> parse_single_vertex_list(std::string_view text, double sx, double sy) {
    std::vector<double> vals = parse_number_list(text);
    std::vector<Pt2> pts;
    if (vals.size() >= 6u && (vals.size() % 3u == 0u)) {
        for (size_t i = 0; i + 2u < vals.size(); i += 3u) {
            pts.push_back(Pt2{vals[i] * sx, vals[i + 1u] * sy});
        }
    } else {
        for (size_t i = 0; i + 1u < vals.size(); i += 2u) {
            pts.push_back(Pt2{vals[i] * sx, vals[i + 1u] * sy});
        }
    }
    return pts;
}

void split_semicolon_loops(const std::string& text,
                           double sx,
                           double sy,
                           std::vector<std::vector<Pt2>>& out_loops) {
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t semi = text.find(';', pos);
        if (semi == std::string::npos) semi = text.size();
        auto lp = parse_single_vertex_list(std::string_view(text).substr(pos, semi - pos), sx, sy);
        if (lp.size() >= 3u) out_loops.push_back(std::move(lp));
        pos = semi + 1u;
    }
}

#ifdef _WIN32
std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

class DWriteOutlineSink final : public IDWriteGeometrySink {
public:
    explicit DWriteOutlineSink(double tol) : tol_(tol) {}

    void set_offset(double ox, double oy) noexcept {
        ox_ = ox;
        oy_ = oy;
    }

    const std::vector<std::vector<Pt2>>& loops() const noexcept { return loops_; }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ID2D1SimplifiedGeometrySink) ||
            riid == __uuidof(IDWriteGeometrySink)) {
            *ppv = static_cast<IDWriteGeometrySink*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override { return --ref_; }

    void STDMETHODCALLTYPE SetFillMode(D2D1_FILL_MODE) override {}
    void STDMETHODCALLTYPE SetSegmentFlags(D2D1_PATH_SEGMENT) override {}

    void STDMETHODCALLTYPE BeginFigure(D2D1_POINT_2F startPoint, D2D1_FIGURE_BEGIN) override {
        cur_loop_.clear();
        cur_ = {ox_ + startPoint.x, oy_ - startPoint.y}; // Flip Y-down -> Y-up
        cur_loop_.push_back(cur_);
    }

    void STDMETHODCALLTYPE AddLines(const D2D1_POINT_2F* points, UINT32 pointsCount) override {
        for (UINT32 i = 0; i < pointsCount; ++i) {
            cur_ = {ox_ + points[i].x, oy_ - points[i].y};
            cur_loop_.push_back(cur_);
        }
    }

    void STDMETHODCALLTYPE AddBeziers(const D2D1_BEZIER_SEGMENT* beziers, UINT32 beziersCount) override {
        for (UINT32 i = 0; i < beziersCount; ++i) {
            const Pt2 p1{ox_ + beziers[i].point1.x, oy_ - beziers[i].point1.y};
            const Pt2 p2{ox_ + beziers[i].point2.x, oy_ - beziers[i].point2.y};
            const Pt2 p3{ox_ + beziers[i].point3.x, oy_ - beziers[i].point3.y};
            append_cubic_flatten(cur_, p1, p2, p3, tol_, cur_loop_);
            cur_ = p3;
        }
    }

    void STDMETHODCALLTYPE EndFigure(D2D1_FIGURE_END) override {
        if (cur_loop_.size() >= 3u) {
            loops_.push_back(std::move(cur_loop_));
        }
        cur_loop_.clear();
    }

    HRESULT STDMETHODCALLTYPE Close() override { return S_OK; }

private:
    std::atomic<ULONG> ref_{1};
    double tol_ = 0.25;
    double ox_ = 0.0;
    double oy_ = 0.0;
    Pt2 cur_{};
    std::vector<Pt2> cur_loop_;
    std::vector<std::vector<Pt2>> loops_;
};
#endif

// Converts SVG elliptical arc endpoint parameters (x0,y0)->(x1,y1) into flattened polyline in Y-down space
void append_svg_arc(Pt2 p0,
                    double rx,
                    double ry,
                    double x_axis_rot_deg,
                    bool large_arc,
                    bool sweep,
                    Pt2 p1,
                    double tol,
                    std::vector<Pt2>& loop) {
    if (std::hypot(p1.x - p0.x, p1.y - p0.y) <= 1e-6) return;
    rx = std::abs(rx);
    ry = std::abs(ry);
    if (rx <= 1e-6 || ry <= 1e-6) {
        loop.push_back(p1);
        return;
    }
    const double phi = x_axis_rot_deg * (kPi / 180.0);
    const double cphi = std::cos(phi);
    const double sphi = std::sin(phi);
    const double dx2 = 0.5 * (p0.x - p1.x);
    const double dy2 = 0.5 * (p0.y - p1.y);
    const double x1p = cphi * dx2 + sphi * dy2;
    const double y1p = -sphi * dx2 + cphi * dy2;

    double rx2 = rx * rx;
    double ry2 = ry * ry;
    const double x1p2 = x1p * x1p;
    const double y1p2 = y1p * y1p;
    const double lam = x1p2 / rx2 + y1p2 / ry2;
    if (lam > 1.0) {
        const double sl = std::sqrt(lam);
        rx *= sl;
        ry *= sl;
        rx2 = rx * rx;
        ry2 = ry * ry;
    }
    const double num = std::max(0.0, rx2 * ry2 - rx2 * y1p2 - ry2 * x1p2);
    const double den = std::max(1e-12, rx2 * y1p2 + ry2 * x1p2);
    const double sign = (large_arc == sweep) ? -1.0 : 1.0;
    const double coef = sign * std::sqrt(num / den);
    const double cxp = coef * ((rx * y1p) / ry);
    const double cyp = coef * (-(ry * x1p) / rx);

    const double cx = cphi * cxp - sphi * cyp + 0.5 * (p0.x + p1.x);
    const double cy = sphi * cxp + cphi * cyp + 0.5 * (p0.y + p1.y);

    auto angle_vec = [](double ux, double uy, double vx, double vy) -> double {
        const double n = std::sqrt((ux * ux + uy * uy) * (vx * vx + vy * vy));
        if (n <= 1e-12) return 0.0;
        const double c = std::clamp((ux * vx + uy * vy) / n, -1.0, 1.0);
        const double s = ux * vy - uy * vx;
        return (s < 0.0) ? -std::acos(c) : std::acos(c);
    };

    const double ux = (x1p - cxp) / rx;
    const double uy = (y1p - cyp) / ry;
    const double vx = (-x1p - cxp) / rx;
    const double vy = (-y1p - cyp) / ry;
    const double th1 = angle_vec(1.0, 0.0, ux, uy);
    double dth = angle_vec(ux, uy, vx, vy);
    if (!sweep && dth > 0.0) dth -= 2.0 * kPi;
    if (sweep && dth < 0.0) dth += 2.0 * kPi;

    const double err_step = std::clamp(std::sqrt(2.0 * tol / std::max({rx, ry, 1.0})), 0.04, 0.28);
    const int n_steps = std::clamp(static_cast<int>(std::ceil(std::abs(dth) / err_step)), 4, 48);
    for (int i = 1; i <= n_steps; ++i) {
        const double th = th1 + dth * (static_cast<double>(i) / static_cast<double>(n_steps));
        const double ct = std::cos(th), st = std::sin(th);
        const double ex = rx * ct, ey = ry * st;
        loop.push_back(Pt2{cx + cphi * ex - sphi * ey, cy + sphi * ex + cphi * ey});
    }
}

void parse_svg_path_into_loops(std::string_view d, std::vector<std::vector<Pt2>>& loops) {
    const char* p = d.data();
    const char* end = p + d.size();
    auto skip_sep = [&]() {
        while (p < end && (std::isspace(static_cast<unsigned char>(*p)) || *p == ',')) ++p;
    };
    auto has_num = [&]() -> bool {
        skip_sep();
        if (p >= end) return false;
        return std::isdigit(static_cast<unsigned char>(*p)) || *p == '+' || *p == '-' || *p == '.';
    };
    auto read_num = [&](double& val) -> bool {
        skip_sep();
        if (p >= end) return false;
        char* endp = nullptr;
        const double v = std::strtod(p, &endp);
        if (endp == p) return false;
        p = endp;
        val = std::isfinite(v) ? v : 0.0;
        return true;
    };
    auto read_flag = [&](bool& val) -> bool {
        skip_sep();
        if (p >= end) return false;
        if (*p == '0' || *p == '1') {
            val = (*p == '1');
            ++p;
            return true;
        }
        return false;
    };

    char cmd = '\0';
    Pt2 cur{0.0, 0.0};
    Pt2 sub_start{0.0, 0.0};
    Pt2 last_c2{0.0, 0.0};
    Pt2 last_q1{0.0, 0.0};
    char prev_cmd = '\0';
    std::vector<Pt2> cur_loop;

    auto flush_loop = [&]() {
        if (cur_loop.size() >= 3u) {
            loops.push_back(std::move(cur_loop));
        }
        cur_loop.clear();
    };

    const double tol = 0.25;
    while (p < end) {
        skip_sep();
        if (p >= end) break;
        if (std::isalpha(static_cast<unsigned char>(*p))) {
            cmd = *p++;
        } else if (cmd == '\0') {
            ++p;
            continue;
        }

        if (cmd == 'Z' || cmd == 'z') {
            flush_loop();
            cur = sub_start;
            prev_cmd = cmd;
            cmd = '\0';
            continue;
        }

        if (!has_num()) {
            cmd = '\0';
            continue;
        }

        if (cmd == 'M' || cmd == 'm') {
            double x = 0.0, y = 0.0;
            if (!read_num(x) || !read_num(y)) break;
            flush_loop();
            cur = (cmd == 'm') ? Pt2{cur.x + x, cur.y + y} : Pt2{x, y};
            sub_start = cur;
            cur_loop.push_back(cur);
            prev_cmd = cmd;
            cmd = (cmd == 'm') ? 'l' : 'L';
            continue;
        }

        if (cmd == 'L' || cmd == 'l') {
            double x = 0.0, y = 0.0;
            if (!read_num(x) || !read_num(y)) break;
            cur = (cmd == 'l') ? Pt2{cur.x + x, cur.y + y} : Pt2{x, y};
            cur_loop.push_back(cur);
            prev_cmd = cmd;
        } else if (cmd == 'H' || cmd == 'h') {
            double x = 0.0;
            if (!read_num(x)) break;
            cur.x = (cmd == 'h') ? (cur.x + x) : x;
            cur_loop.push_back(cur);
            prev_cmd = cmd;
        } else if (cmd == 'V' || cmd == 'v') {
            double y = 0.0;
            if (!read_num(y)) break;
            cur.y = (cmd == 'v') ? (cur.y + y) : y;
            cur_loop.push_back(cur);
            prev_cmd = cmd;
        } else if (cmd == 'C' || cmd == 'c') {
            double x1 = 0, y1 = 0, x2 = 0, y2 = 0, x = 0, y = 0;
            if (!read_num(x1) || !read_num(y1) || !read_num(x2) || !read_num(y2) || !read_num(x) || !read_num(y)) break;
            const bool rel = (cmd == 'c');
            const Pt2 c1{rel ? cur.x + x1 : x1, rel ? cur.y + y1 : y1};
            const Pt2 c2{rel ? cur.x + x2 : x2, rel ? cur.y + y2 : y2};
            const Pt2 p3{rel ? cur.x + x : x, rel ? cur.y + y : y};
            append_cubic_flatten(cur, c1, c2, p3, tol, cur_loop);
            last_c2 = c2;
            cur = p3;
            prev_cmd = cmd;
        } else if (cmd == 'S' || cmd == 's') {
            double x2 = 0, y2 = 0, x = 0, y = 0;
            if (!read_num(x2) || !read_num(y2) || !read_num(x) || !read_num(y)) break;
            const bool rel = (cmd == 's');
            const bool ref_ok = (prev_cmd == 'C' || prev_cmd == 'c' || prev_cmd == 'S' || prev_cmd == 's');
            const Pt2 c1 = ref_ok ? Pt2{2.0 * cur.x - last_c2.x, 2.0 * cur.y - last_c2.y} : cur;
            const Pt2 c2{rel ? cur.x + x2 : x2, rel ? cur.y + y2 : y2};
            const Pt2 p3{rel ? cur.x + x : x, rel ? cur.y + y : y};
            append_cubic_flatten(cur, c1, c2, p3, tol, cur_loop);
            last_c2 = c2;
            cur = p3;
            prev_cmd = cmd;
        } else if (cmd == 'Q' || cmd == 'q') {
            double x1 = 0, y1 = 0, x = 0, y = 0;
            if (!read_num(x1) || !read_num(y1) || !read_num(x) || !read_num(y)) break;
            const bool rel = (cmd == 'q');
            const Pt2 q1{rel ? cur.x + x1 : x1, rel ? cur.y + y1 : y1};
            const Pt2 p2{rel ? cur.x + x : x, rel ? cur.y + y : y};
            append_quad_flatten(cur, q1, p2, tol, cur_loop);
            last_q1 = q1;
            cur = p2;
            prev_cmd = cmd;
        } else if (cmd == 'T' || cmd == 't') {
            double x = 0, y = 0;
            if (!read_num(x) || !read_num(y)) break;
            const bool rel = (cmd == 't');
            const bool ref_ok = (prev_cmd == 'Q' || prev_cmd == 'q' || prev_cmd == 'T' || prev_cmd == 't');
            const Pt2 q1 = ref_ok ? Pt2{2.0 * cur.x - last_q1.x, 2.0 * cur.y - last_q1.y} : cur;
            const Pt2 p2{rel ? cur.x + x : x, rel ? cur.y + y : y};
            append_quad_flatten(cur, q1, p2, tol, cur_loop);
            last_q1 = q1;
            cur = p2;
            prev_cmd = cmd;
        } else if (cmd == 'A' || cmd == 'a') {
            double rx = 0, ry = 0, rot = 0, x = 0, y = 0;
            bool la = false, sw = false;
            if (!read_num(rx) || !read_num(ry) || !read_num(rot) || !read_flag(la) || !read_flag(sw) ||
                !read_num(x) || !read_num(y)) {
                break;
            }
            const bool rel = (cmd == 'a');
            const Pt2 p1{rel ? cur.x + x : x, rel ? cur.y + y : y};
            append_svg_arc(cur, rx, ry, rot, la, sw, p1, tol, cur_loop);
            cur = p1;
            prev_cmd = cmd;
        } else {
            break;
        }
    }
    flush_loop();
}

std::string find_xml_attr(std::string_view tag, std::string_view attr) {
    size_t pos = 0;
    while (pos < tag.size()) {
        const size_t hit = tag.find(attr, pos);
        if (hit == std::string_view::npos) return {};
        if (hit > 0 && (std::isalnum(static_cast<unsigned char>(tag[hit - 1])) || tag[hit - 1] == '-' || tag[hit - 1] == '_')) {
            pos = hit + attr.size();
            continue;
        }
        size_t q = hit + attr.size();
        while (q < tag.size() && std::isspace(static_cast<unsigned char>(tag[q]))) ++q;
        if (q >= tag.size() || tag[q] != '=') {
            pos = hit + attr.size();
            continue;
        }
        ++q;
        while (q < tag.size() && std::isspace(static_cast<unsigned char>(tag[q]))) ++q;
        if (q >= tag.size() || (tag[q] != '"' && tag[q] != '\'')) {
            pos = hit + attr.size();
            continue;
        }
        const char quote = tag[q++];
        const size_t endq = tag.find(quote, q);
        if (endq == std::string_view::npos) return {};
        return std::string(tag.substr(q, endq - q));
    }
    return {};
}

double attr_num(std::string_view tag, std::string_view attr, double fallback = 0.0) {
    const std::string s = find_xml_attr(tag, attr);
    if (s.empty()) return fallback;
    char* endp = nullptr;
    const double v = std::strtod(s.c_str(), &endp);
    return (endp != s.c_str() && std::isfinite(v)) ? v : fallback;
}

} // namespace

std::string extract_svg_path_spec_from_xml(const std::string& svg_text) {
    if (svg_text.find('<') == std::string::npos) return svg_text;
    std::string combined;
    size_t pos = 0;
    while (pos < svg_text.size()) {
        const size_t lt = svg_text.find('<', pos);
        if (lt == std::string::npos) break;
        const size_t gt = svg_text.find('>', lt + 1u);
        if (gt == std::string::npos) break;
        const std::string_view tag(svg_text.data() + lt + 1u, gt - lt - 1u);
        pos = gt + 1u;
        if (tag.empty() || tag[0] == '/' || tag[0] == '?' || tag[0] == '!') continue;

        auto append_path = [&](const std::string& part) {
            if (part.empty()) return;
            if (!combined.empty()) combined += ' ';
            combined += part;
        };

        if (tag.rfind("path", 0) == 0 && (tag.size() == 4 || std::isspace(static_cast<unsigned char>(tag[4])))) {
            append_path(find_xml_attr(tag, "d"));
        } else if ((tag.rfind("polygon", 0) == 0 || tag.rfind("polyline", 0) == 0)) {
            const auto nums = parse_number_list(find_xml_attr(tag, "points"));
            if (nums.size() >= 4u) {
                std::string poly = "M " + std::to_string(nums[0]) + " " + std::to_string(nums[1]);
                for (size_t i = 2u; i + 1u < nums.size(); i += 2u) {
                    poly += " L " + std::to_string(nums[i]) + " " + std::to_string(nums[i + 1u]);
                }
                if (tag.rfind("polygon", 0) == 0) poly += " Z";
                append_path(poly);
            }
        } else if (tag.rfind("rect", 0) == 0 && (tag.size() == 4 || std::isspace(static_cast<unsigned char>(tag[4])))) {
            const double x = attr_num(tag, "x", 0.0), y = attr_num(tag, "y", 0.0);
            const double w = attr_num(tag, "width", 0.0), h = attr_num(tag, "height", 0.0);
            if (w > 0.0 && h > 0.0) {
                append_path("M " + std::to_string(x) + " " + std::to_string(y) +
                            " L " + std::to_string(x + w) + " " + std::to_string(y) +
                            " L " + std::to_string(x + w) + " " + std::to_string(y + h) +
                            " L " + std::to_string(x) + " " + std::to_string(y + h) + " Z");
            }
        } else if (tag.rfind("circle", 0) == 0 && (tag.size() == 6 || std::isspace(static_cast<unsigned char>(tag[6])))) {
            const double cx = attr_num(tag, "cx", 0.0), cy = attr_num(tag, "cy", 0.0);
            const double r = attr_num(tag, "r", 0.0);
            if (r > 0.0) {
                append_path("M " + std::to_string(cx + r) + " " + std::to_string(cy) +
                            " A " + std::to_string(r) + " " + std::to_string(r) + " 0 1 0 " +
                            std::to_string(cx - r) + " " + std::to_string(cy) +
                            " A " + std::to_string(r) + " " + std::to_string(r) + " 0 1 0 " +
                            std::to_string(cx + r) + " " + std::to_string(cy) + " Z");
            }
        } else if (tag.rfind("ellipse", 0) == 0 && (tag.size() == 7 || std::isspace(static_cast<unsigned char>(tag[7])))) {
            const double cx = attr_num(tag, "cx", 0.0), cy = attr_num(tag, "cy", 0.0);
            const double rx = attr_num(tag, "rx", 0.0), ry = attr_num(tag, "ry", 0.0);
            if (rx > 0.0 && ry > 0.0) {
                append_path("M " + std::to_string(cx + rx) + " " + std::to_string(cy) +
                            " A " + std::to_string(rx) + " " + std::to_string(ry) + " 0 1 0 " +
                            std::to_string(cx - rx) + " " + std::to_string(cy) +
                            " A " + std::to_string(rx) + " " + std::to_string(ry) + " 0 1 0 " +
                            std::to_string(cx + rx) + " " + std::to_string(cy) + " Z");
            }
        }
    }
    return combined;
}

ContourBuildResult build_bpoly_contour(const CsgOpNode& node,
                                         double sx_obj,
                                         double sy_obj,
                                         bool axis_revolve_mirror) {
    ContourBuildResult res{};
    std::vector<std::vector<Pt2>> raw_loops;
    if (const auto* vf = find_extra(node, "v")) {
        split_semicolon_loops(vf->value, sx_obj, sy_obj, raw_loops);
    }
    if (const auto* hf = find_extra(node, "v_holes")) {
        split_semicolon_loops(hf->value, sx_obj, sy_obj, raw_loops);
    }
    if (raw_loops.empty()) return res;

    std::vector<double> vr_vals;
    if (const auto* vrf = find_extra(node, "v_r")) {
        vr_vals = parse_number_list(vrf->value);
    }
    const double mean_s = 0.5 * (std::abs(sx_obj) + std::abs(sy_obj));
    for (double& r : vr_vals) r *= mean_s;

    std::vector<double> vsmooth_vals;
    if (const auto* vsf = find_extra(node, "v_smooth")) {
        vsmooth_vals = parse_number_list(vsf->value);
    }
    std::vector<double> vhandle_vals;
    if (const auto* vhf = find_extra(node, "v_handles")) {
        vhandle_vals = parse_number_list(vhf->value);
    }

    auto build_mixed_spline_loop = [&](const std::vector<Pt2>& lp,
                                       const std::vector<double>& loop_vr,
                                       const std::vector<bool>& loop_smooth,
                                       const std::vector<std::array<Pt2, 2>>& loop_h,
                                       bool has_explicit_handles) -> std::vector<Pt2> {
        const size_t n = lp.size();
        if (n < 3u) return lp;

        // Sharp-corner fillet trims ONLY for vertices with !smooth[i] && loop_vr[i] > 1e-4
        std::vector<double> t_req(n, 0.0);
        std::vector<double> half_ang(n, 0.5 * kPi);
        std::vector<Pt2> u_vec(n), w_vec(n);
        std::vector<double> edge_len(n, 0.0);
        for (size_t i = 0; i < n; ++i) {
            const Pt2& A = lp[(i + n - 1u) % n];
            const Pt2& P = lp[i];
            const Pt2& B = lp[(i + 1u) % n];
            const double ux = A.x - P.x, uy = A.y - P.y;
            const double wx = B.x - P.x, wy = B.y - P.y;
            const double lu = std::hypot(ux, uy);
            const double lw = std::hypot(wx, wy);
            edge_len[i] = lw;
            if (lu <= 1e-6 || lw <= 1e-6) continue;
            u_vec[i] = {ux / lu, uy / lu};
            w_vec[i] = {wx / lw, wy / lw};
            const double dot_uw = std::clamp(u_vec[i].x * w_vec[i].x + u_vec[i].y * w_vec[i].y, -1.0, 1.0);
            const double theta = std::acos(dot_uw);
            half_ang[i] = 0.5 * theta;
            if (!loop_smooth[i] && loop_vr[i] > 1e-4 && theta < kPi - 1e-3 && theta > 1e-3) {
                t_req[i] = loop_vr[i] / std::tan(0.5 * theta);
            }
        }
        for (size_t i = 0; i < n; ++i) {
            const size_t j = (i + 1u) % n;
            const double L = edge_len[i];
            if (L <= 1e-6) {
                t_req[i] = 0.0;
                t_req[j] = 0.0;
                continue;
            }
            const double sum_t = t_req[i] + t_req[j];
            if (sum_t > 0.94 * L) {
                const double scale = (0.94 * L) / sum_t;
                t_req[i] *= scale;
                t_req[j] *= scale;
            }
        }

        std::vector<Pt2> entry_pt = lp;
        std::vector<Pt2> exit_pt = lp;
        std::vector<std::vector<Pt2>> corner_arcs(n);
        for (size_t i = 0; i < n; ++i) {
            const double t = t_req[i];
            if (t <= 1e-4 || loop_smooth[i]) {
                corner_arcs[i].push_back(lp[i]);
                continue;
            }
            const double ha = half_ang[i];
            const double sin_ha = std::sin(ha);
            const double tan_ha = std::tan(ha);
            if (sin_ha <= 1e-4 || tan_ha <= 1e-4) {
                corner_arcs[i].push_back(lp[i]);
                continue;
            }
            const double r_eff = t * tan_ha;
            const Pt2 t1{lp[i].x + u_vec[i].x * t, lp[i].y + u_vec[i].y * t};
            const Pt2 t2{lp[i].x + w_vec[i].x * t, lp[i].y + w_vec[i].y * t};
            double bx = u_vec[i].x + w_vec[i].x;
            double by = u_vec[i].y + w_vec[i].y;
            const double bl = std::hypot(bx, by);
            if (bl <= 1e-6) {
                corner_arcs[i].push_back(lp[i]);
                continue;
            }
            bx /= bl;
            by /= bl;
            const double d_c = r_eff / sin_ha;
            const Pt2 cen{lp[i].x + bx * d_c, lp[i].y + by * d_c};
            const double a1 = std::atan2(t1.y - cen.y, t1.x - cen.x);
            const double a2 = std::atan2(t2.y - cen.y, t2.x - cen.x);
            double da = a2 - a1;
            while (da > kPi) da -= 2.0 * kPi;
            while (da < -kPi) da += 2.0 * kPi;
            const int segs = std::clamp(static_cast<int>(std::ceil(std::abs(da) * 8.0 / kPi)), 3, 14);
            for (int s = 0; s <= segs; ++s) {
                const double ang = a1 + da * (static_cast<double>(s) / static_cast<double>(segs));
                corner_arcs[i].push_back(Pt2{cen.x + r_eff * std::cos(ang), cen.y + r_eff * std::sin(ang)});
            }
            entry_pt[i] = corner_arcs[i].front();
            exit_pt[i] = corner_arcs[i].back();
        }

        // Compute C1 Catmull-Rom / explicit Bezier handles per vertex
        std::vector<Pt2> in_h(n, Pt2{0.0, 0.0});
        std::vector<Pt2> out_h(n, Pt2{0.0, 0.0});
        for (size_t i = 0; i < n; ++i) {
            const Pt2 hi = loop_h[i][0];
            const Pt2 ho = loop_h[i][1];
            const bool has_h_i = has_explicit_handles &&
                (std::hypot(hi.x, hi.y) > 1e-4 || std::hypot(ho.x, ho.y) > 1e-4);
            if (has_h_i) {
                in_h[i] = hi;
                out_h[i] = ho;
            } else if (loop_smooth[i]) {
                const Pt2& prev_p = exit_pt[(i + n - 1u) % n];
                const Pt2& next_p = entry_pt[(i + 1u) % n];
                const double tx = next_p.x - prev_p.x;
                const double ty = next_p.y - prev_p.y;
                const double tl = std::hypot(tx, ty);
                if (tl > 1e-5) {
                    const double dx = tx / tl;
                    const double dy = ty / tl;
                    const double l_in = std::hypot(lp[i].x - prev_p.x, lp[i].y - prev_p.y);
                    const double l_out = std::hypot(next_p.x - lp[i].x, next_p.y - lp[i].y);
                    const double r_factor = (loop_vr[i] > 1e-4)
                        ? std::clamp(0.18 + 0.06 * std::min(loop_vr[i], 4.0), 0.18, 0.42)
                        : 0.34;
                    in_h[i] = Pt2{-dx * std::min(r_factor * l_in, 0.42 * l_in),
                                  -dy * std::min(r_factor * l_in, 0.42 * l_in)};
                    out_h[i] = Pt2{dx * std::min(r_factor * l_out, 0.42 * l_out),
                                   dy * std::min(r_factor * l_out, 0.42 * l_out)};
                }
            }
        }

        const double tol = std::clamp(0.06 * std::max(0.25, mean_s), 0.02, 0.25);
        std::vector<Pt2> out;
        out.reserve(n * 14u);
        auto push_unique = [&](const Pt2& pt) {
            if (out.empty() || std::hypot(pt.x - out.back().x, pt.y - out.back().y) > 1e-5) {
                out.push_back(pt);
            }
        };
        for (size_t i = 0; i < n; ++i) {
            const size_t j = (i + 1u) % n;
            for (const Pt2& ap : corner_arcs[i]) push_unique(ap);
            const Pt2 p0 = exit_pt[i];
            const Pt2 p1 = entry_pt[j];
            const bool curved_edge =
                loop_smooth[i] || loop_smooth[j] ||
                (std::hypot(out_h[i].x, out_h[i].y) > 1e-4) ||
                (std::hypot(in_h[j].x, in_h[j].y) > 1e-4);
            if (curved_edge) {
                const Pt2 c1{p0.x + out_h[i].x, p0.y + out_h[i].y};
                const Pt2 c2{p1.x + in_h[j].x, p1.y + in_h[j].y};
                append_cubic_flatten(p0, c1, c2, p1, tol, out);
            } else {
                push_unique(p1);
            }
        }
        if (out.size() >= 2u && std::hypot(out.front().x - out.back().x, out.front().y - out.back().y) <= 1e-5) {
            out.pop_back();
        }
        return out;
    };

    std::vector<std::vector<Pt2>> final_loops;
    final_loops.reserve(raw_loops.size());
    size_t v_cursor = 0u;
    for (const auto& lp : raw_loops) {
        std::vector<double> loop_vr(lp.size(), 0.0);
        std::vector<bool> loop_smooth(lp.size(), false);
        std::vector<std::array<Pt2, 2>> loop_h(lp.size(), {Pt2{0.0, 0.0}, Pt2{0.0, 0.0}});
        bool any_spline = false;
        bool any_explicit_h = false;
        for (size_t i = 0; i < lp.size(); ++i) {
            const size_t gi = v_cursor + i;
            if (gi < vr_vals.size()) loop_vr[i] = vr_vals[gi];
            if (gi < vsmooth_vals.size() && std::abs(vsmooth_vals[gi]) > 0.5) {
                loop_smooth[i] = true;
                any_spline = true;
            }
            const size_t hi = gi * 4u;
            if (hi + 3u < vhandle_vals.size()) {
                loop_h[i][0] = Pt2{vhandle_vals[hi + 0u] * sx_obj, vhandle_vals[hi + 1u] * sy_obj};
                loop_h[i][1] = Pt2{vhandle_vals[hi + 2u] * sx_obj, vhandle_vals[hi + 3u] * sy_obj};
                if (std::hypot(loop_h[i][0].x, loop_h[i][0].y) > 1e-4 ||
                    std::hypot(loop_h[i][1].x, loop_h[i][1].y) > 1e-4) {
                    any_spline = true;
                    any_explicit_h = true;
                }
            }
        }
        v_cursor += lp.size();
        auto filleted = any_spline
            ? build_mixed_spline_loop(lp, loop_vr, loop_smooth, loop_h, any_explicit_h)
            : fillet_closed_loop(lp, loop_vr);
        if (axis_revolve_mirror) {
            double mn_x = 1e30;
            for (const auto& pt : filleted) mn_x = std::min(mn_x, pt.x);
            if (mn_x >= -1e-2 && filleted.size() >= 3u) {
                std::vector<Pt2> sym;
                sym.reserve(filleted.size() * 2u);
                for (const auto& pt : filleted) {
                    sym.push_back(Pt2{std::max(0.0, pt.x), pt.y});
                }
                for (size_t k = filleted.size(); k-- > 0u;) {
                    const auto& pt = filleted[k];
                    if (pt.x > 1e-3) {
                        sym.push_back(Pt2{-pt.x, pt.y});
                    }
                }
                filleted = std::move(sym);
            }
        }
        final_loops.push_back(std::move(filleted));
    }

    return finalize_loops_fit(final_loops, 1.0, 1.0, false);
}

ContourBuildResult build_chr_contour(const CsgOpNode& node, double hx, double hy) {
    ContourBuildResult res{};
#ifdef _WIN32
    std::string text;
    if (const auto* cf = find_extra(node, "chr")) text = cf->value;
    else if (const auto* tf = find_extra(node, "text")) text = tf->value;
    if (text.empty()) text = "A";

    std::string font_name = "Segoe UI";
    if (const auto* ff = find_extra(node, "font"); ff && !ff->value.empty()) {
        font_name = ff->value;
    }
    std::string font_path;
    if (const auto* fp = find_extra(node, "font_path"); fp && !fp->value.empty()) {
        font_path = fp->value;
    }
    const bool bold = (find_extra(node, "bold") != nullptr && find_extra(node, "bold")->value != "0");
    const bool italic = (find_extra(node, "italic") != nullptr && find_extra(node, "italic")->value != "0");

    Microsoft::WRL::ComPtr<IDWriteFactory> factory;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(factory.GetAddressOf())))) {
        return res;
    }

    Microsoft::WRL::ComPtr<IDWriteFontFace> font_face;
    if (!font_path.empty()) {
        const std::wstring wpath = utf8_to_wide(font_path);
        Microsoft::WRL::ComPtr<IDWriteFontFile> ffile;
        if (SUCCEEDED(factory->CreateFontFileReference(wpath.c_str(), nullptr, &ffile))) {
            IDWriteFontFile* files[1] = {ffile.Get()};
            const std::array<DWRITE_FONT_FACE_TYPE, 3> types{
                DWRITE_FONT_FACE_TYPE_TRUETYPE, DWRITE_FONT_FACE_TYPE_CFF, DWRITE_FONT_FACE_TYPE_TRUETYPE_COLLECTION};
            for (const auto ft : types) {
                if (SUCCEEDED(factory->CreateFontFace(ft, 1, files, 0, DWRITE_FONT_SIMULATIONS_NONE, &font_face)) &&
                    font_face) {
                    break;
                }
            }
        }
    }

    if (!font_face) {
        Microsoft::WRL::ComPtr<IDWriteFontCollection> coll;
        if (FAILED(factory->GetSystemFontCollection(&coll, FALSE)) || !coll) return res;
        UINT32 fam_idx = 0u;
        BOOL exists = FALSE;
        const std::wstring wfont = utf8_to_wide(font_name);
        if (!wfont.empty()) coll->FindFamilyName(wfont.c_str(), &fam_idx, &exists);
        if (!exists) coll->FindFamilyName(L"Segoe UI", &fam_idx, &exists);
        if (!exists) fam_idx = 0u;
        Microsoft::WRL::ComPtr<IDWriteFontFamily> fam;
        if (FAILED(coll->GetFontFamily(fam_idx, &fam)) || !fam) return res;
        Microsoft::WRL::ComPtr<IDWriteFont> dfont;
        if (FAILED(fam->GetFirstMatchingFont(bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
                                             DWRITE_FONT_STRETCH_NORMAL,
                                             italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL,
                                             &dfont)) || !dfont) {
            return res;
        }
        if (FAILED(dfont->CreateFontFace(&font_face)) || !font_face) return res;
    }

    DWRITE_FONT_METRICS fmetrics{};
    font_face->GetMetrics(&fmetrics);
    const float em_size = 100.0f;
    const double du_to_em = (fmetrics.designUnitsPerEm > 0)
        ? (static_cast<double>(em_size) / static_cast<double>(fmetrics.designUnitsPerEm))
        : (em_size / 2048.0);

    const std::wstring wtext = utf8_to_wide(text);
    std::vector<UINT32> cps;
    for (size_t i = 0; i < wtext.size(); ++i) {
        const wchar_t c = wtext[i];
        if (c >= 0xD800 && c <= 0xDBFF && (i + 1u) < wtext.size()) {
            const wchar_t c2 = wtext[i + 1u];
            if (c2 >= 0xDC00 && c2 <= 0xDFFF) {
                cps.push_back(0x10000u + ((UINT32(c) - 0xD800u) << 10) + (UINT32(c2) - 0xDC00u));
                ++i;
                continue;
            }
        }
        cps.push_back(static_cast<UINT32>(c));
    }
    if (cps.empty()) cps.push_back('A');

    DWriteOutlineSink sink(0.35);
    double pen_x = 0.0;
    double pen_y = 0.0;
    for (const UINT32 cp : cps) {
        if (cp == '\r') continue;
        if (cp == '\n') {
            pen_x = 0.0;
            pen_y -= 1.2 * em_size;
            continue;
        }
        UINT16 gid = 0u;
        if (FAILED(font_face->GetGlyphIndices(&cp, 1u, &gid))) continue;
        DWRITE_GLYPH_METRICS gm{};
        font_face->GetDesignGlyphMetrics(&gid, 1u, &gm, FALSE);
        sink.set_offset(pen_x, pen_y);
        font_face->GetGlyphRunOutline(em_size, &gid, nullptr, nullptr, 1u, FALSE, FALSE, &sink);
        pen_x += static_cast<double>(gm.advanceWidth) * du_to_em;
    }

    auto loops = sink.loops();
    return finalize_loops_fit(loops, hx, hy, true);
#else
    (void)node;
    (void)hx;
    (void)hy;
    return res;
#endif
}

ContourBuildResult build_svg_contour(const CsgOpNode& node, double hx, double hy) {
    std::string raw;
    if (const auto* sf = find_extra(node, "svg")) raw = sf->value;
    else if (const auto* df = find_extra(node, "d")) raw = df->value;
    if (raw.empty()) {
        // Default crisp shield-cog emblem with pierced center diamond hole
        raw = "M -10 -12 L 10 -12 L 12 4 L 0 13 L -12 4 Z M -4 -3 L 0 -7 L 4 -3 L 0 3 Z";
    }
    const std::string spec = extract_svg_path_spec_from_xml(raw);
    std::vector<std::vector<Pt2>> loops;
    parse_svg_path_into_loops(spec, loops);
    for (auto& lp : loops) {
        for (auto& pt : lp) {
            pt.y = -pt.y; // SVG is Y-down -> flip to Y-up
        }
    }
    return finalize_loops_fit(loops, hx, hy, true);
}

ContourBuildResult build_circle_contour(const CsgOpNode& node, double hx, double hy) {
    double sweep_deg = static_cast<double>(parse_ef_float(node, "angle", parse_ef_float(node, "arc_deg", 360.0f)));
    sweep_deg = std::clamp(sweep_deg, 5.0, 360.0);
    const double start_deg = static_cast<double>(parse_ef_float(node, "start_deg", 0.0f));
    const double a0 = start_deg * (kPi / 180.0);
    const double da = sweep_deg * (kPi / 180.0);
    const bool full = (sweep_deg >= 359.5);
    const int n_seg = std::clamp(static_cast<int>(std::ceil(sweep_deg / 7.5)), 8, 56);

    std::vector<Pt2> pts;
    pts.reserve(static_cast<size_t>(n_seg) + 3u);
    if (!full) {
        pts.push_back(Pt2{0.0, 0.0});
    }
    const int k_pts = full ? n_seg : (n_seg + 1);
    for (int i = 0; i < k_pts; ++i) {
        const double ang = a0 + da * (static_cast<double>(i) / static_cast<double>(n_seg));
        pts.push_back(Pt2{hx * std::cos(ang), hy * std::sin(ang)});
    }
    std::vector<std::vector<Pt2>> loops;
    loops.push_back(std::move(pts));
    return finalize_loops_fit(loops, hx, hy, false);
}

ContourBuildResult build_jt_curved_contour(const CsgOpNode&, double hx, double hy, float y_mid) {
    const double xw = std::max(0.05, hx);
    const double yh = std::max(0.05, hy);
    const double ym = std::clamp(static_cast<double>(y_mid), -0.92 * yh, 0.92 * yh);
    const double tol = std::max(0.02, 0.008 * std::max(xw, yh));

    // Smooth curved kite/shield through (0,+yh) -> (+xw,ym) -> (0,-yh) -> (-xw,ym)
    std::vector<Pt2> loop;
    const Pt2 top{0.0, yh};
    const Pt2 right{xw, ym};
    const Pt2 bot{0.0, -yh};
    const Pt2 left{-xw, ym};
    loop.push_back(top);
    append_cubic_flatten(top,
                         Pt2{0.58 * xw, yh - 0.10 * (yh - ym)},
                         Pt2{xw, ym + 0.45 * (yh - ym)},
                         right, tol, loop);
    append_cubic_flatten(right,
                         Pt2{xw, ym - 0.45 * (yh + ym)},
                         Pt2{0.58 * xw, -yh + 0.10 * (yh + ym)},
                         bot, tol, loop);
    append_cubic_flatten(bot,
                         Pt2{-0.58 * xw, -yh + 0.10 * (yh + ym)},
                         Pt2{-xw, ym - 0.45 * (yh + ym)},
                         left, tol, loop);
    append_cubic_flatten(left,
                         Pt2{-xw, ym + 0.45 * (yh - ym)},
                         Pt2{-0.58 * xw, yh - 0.10 * (yh - ym)},
                         top, tol, loop);

    std::vector<std::vector<Pt2>> loops;
    loops.push_back(std::move(loop));
    return finalize_loops_fit(loops, xw, yh, false);
}

ContourBuildResult build_custom_loops_contour(
    const std::vector<std::array<float, 3>>& outer_verts,
    const std::vector<std::vector<std::array<float, 3>>>& hole_loops,
    double target_hx,
    double target_hy,
    bool center_and_fit) {
    ContourBuildResult res{};
    if (outer_verts.size() < 3u) return res;
    const double mean_s = 0.5 * (std::abs(target_hx) + std::abs(target_hy));
    std::vector<std::vector<Pt2>> final_loops;
    auto push_filleted = [&](const std::vector<std::array<float, 3>>& src) {
        if (src.size() < 3u) return;
        std::vector<Pt2> lp;
        std::vector<double> vr;
        lp.reserve(src.size());
        vr.reserve(src.size());
        for (const auto& v : src) {
            lp.push_back(Pt2{double(v[0]) * target_hx, double(v[1]) * target_hy});
            vr.push_back(std::max(0.0, double(v[2])) * mean_s);
        }
        auto fil = fillet_closed_loop(lp, vr);
        if (fil.size() >= 3u) final_loops.push_back(std::move(fil));
    };
    push_filleted(outer_verts);
    for (const auto& hl : hole_loops) push_filleted(hl);
    if (final_loops.empty()) return res;
    return finalize_loops_fit(final_loops, std::abs(target_hx), std::abs(target_hy), center_and_fit);
}

std::vector<sdf_engine::ContourSegGPU> build_periodic_segment_profile(
    const std::vector<std::array<float, 3>>& prof_pts) {
    std::vector<sdf_engine::ContourSegGPU> out;
    if (prof_pts.size() < 2u) return out;

    struct ProfPt {
        double t = 0.0;
        double y = 0.0;
        double vr = 0.0;
    };
    std::vector<ProfPt> raw;
    raw.reserve(prof_pts.size());
    for (const auto& p : prof_pts) {
        raw.push_back({std::clamp(double(p[0]), -0.25, 1.25),
                       std::clamp(double(p[1]), -1.0, 1.0),
                       std::clamp(double(p[2]), 0.0, 0.35)});
    }

    // Fillet interior vertices while preserving periodic endpoints at t=0..1.
    std::vector<Pt2> chain;
    chain.reserve(raw.size() * 4u);
    chain.push_back(Pt2{raw.front().t, raw.front().y});
    for (size_t i = 1u; i + 1u < raw.size(); ++i) {
        const Pt2 p_prev{raw[i - 1u].t, raw[i - 1u].y};
        const Pt2 p_cur{raw[i].t, raw[i].y};
        const Pt2 p_next{raw[i + 1u].t, raw[i + 1u].y};
        const double vr = raw[i].vr;
        const double d1 = std::hypot(p_cur.x - p_prev.x, p_cur.y - p_prev.y);
        const double d2 = std::hypot(p_next.x - p_cur.x, p_next.y - p_cur.y);
        if (vr <= 1e-5 || d1 <= 1e-5 || d2 <= 1e-5) {
            chain.push_back(p_cur);
            continue;
        }
        const Pt2 u1{(p_prev.x - p_cur.x) / d1, (p_prev.y - p_cur.y) / d1};
        const Pt2 u2{(p_next.x - p_cur.x) / d2, (p_next.y - p_cur.y) / d2};
        const double cos_a = std::clamp(u1.x * u2.x + u1.y * u2.y, -0.9999, 0.9999);
        const double half_a = 0.5 * std::acos(cos_a);
        const double tan_h = std::tan(half_a);
        if (tan_h < 1e-3) {
            chain.push_back(p_cur);
            continue;
        }
        const double max_trim = 0.44 * std::min(d1, d2);
        const double r_eff = std::min(vr, max_trim * tan_h);
        const double trim = r_eff / tan_h;
        if (trim <= 1e-5 || r_eff <= 1e-5) {
            chain.push_back(p_cur);
            continue;
        }
        const Pt2 t1{p_cur.x + u1.x * trim, p_cur.y + u1.y * trim};
        const Pt2 t2{p_cur.x + u2.x * trim, p_cur.y + u2.y * trim};
        const Pt2 bis{u1.x + u2.x, u1.y + u2.y};
        const double blen = std::hypot(bis.x, bis.y);
        if (blen <= 1e-5) {
            chain.push_back(p_cur);
            continue;
        }
        const double c_dist = r_eff / std::sin(half_a);
        const Pt2 ctr{p_cur.x + (bis.x / blen) * c_dist, p_cur.y + (bis.y / blen) * c_dist};
        const double a0 = std::atan2(t1.y - ctr.y, t1.x - ctr.x);
        double a1 = std::atan2(t2.y - ctr.y, t2.x - ctr.x);
        double da = a1 - a0;
        constexpr double kPi = 3.14159265358979323846;
        while (da > kPi) da -= 2.0 * kPi;
        while (da < -kPi) da += 2.0 * kPi;
        constexpr int kArcSteps = 2;
        chain.push_back(t1);
        for (int s = 1; s < kArcSteps; ++s) {
            const double ang = a0 + da * (double(s) / double(kArcSteps));
            chain.push_back(Pt2{ctr.x + r_eff * std::cos(ang), ctr.y + r_eff * std::sin(ang)});
        }
        chain.push_back(t2);
    }
    chain.push_back(Pt2{raw.back().t, raw.back().y});

    std::vector<std::pair<Pt2, Pt2>> base_edges;
    base_edges.reserve(chain.size());
    for (size_t i = 0u; i + 1u < chain.size(); ++i) {
        if (std::hypot(chain[i + 1u].x - chain[i].x, chain[i + 1u].y - chain[i].y) > 1e-6) {
            base_edges.push_back({chain[i], chain[i + 1u]});
        }
    }
    if (std::hypot((chain.front().x + 1.0) - chain.back().x, chain.front().y - chain.back().y) > 1e-5) {
        base_edges.push_back({chain.back(), Pt2{chain.front().x + 1.0, chain.front().y}});
    }
    if (base_edges.empty()) return out;

    for (int shift : {-1, 0, 1}) {
        for (const auto& e : base_edges) {
            const float ax = static_cast<float>(e.first.x + double(shift));
            const float bx = static_cast<float>(e.second.x + double(shift));
            if (std::max(ax, bx) >= -0.22f && std::min(ax, bx) <= 1.22f) {
                out.push_back({ax, static_cast<float>(e.first.y), bx, static_cast<float>(e.second.y)});
            }
        }
    }
    return out;
}

ContourBuildResult build_loft_station_contour(
    const std::vector<std::array<float, 3>>& outer_verts,
    float station_round_v) {
    constexpr size_t kMaxSegs = 32u;
    std::vector<std::array<float, 3>> src = outer_verts;
    if (src.size() < 3u) {
        src.clear();
        for (int i = 0; i < 8; ++i) {
            const float a = (2.0f * 3.14159265f * float(i)) / 8.0f;
            src.push_back({std::cos(a), std::sin(a), 0.20f});
        }
    }
    if (station_round_v > 1e-4f) {
        for (auto& v : src) {
            v[2] = std::max(v[2], station_round_v * 0.45f);
        }
    }
    ContourBuildResult res = build_custom_loops_contour(src, {}, 1.0, 1.0, false);
    if (!res.valid || res.segments.empty()) {
        std::vector<std::array<float, 3>> fb;
        for (int i = 0; i < 8; ++i) {
            const float a = (2.0f * 3.14159265f * float(i)) / 8.0f;
            fb.push_back({std::cos(a), std::sin(a), 0.0f});
        }
        res = build_custom_loops_contour(fb, {}, 1.0, 1.0, false);
    }
    if (res.segments.size() <= kMaxSegs) {
        return res;
    }

    // Arc-length resample down to <= kMaxSegs closed polyline segments so GPU station limit holds.
    std::vector<double> cum;
    cum.reserve(res.segments.size() + 1u);
    cum.push_back(0.0);
    for (const auto& s : res.segments) {
        const double dl = std::hypot(double(s.bx - s.ax), double(s.by - s.ay));
        cum.push_back(cum.back() + std::max(1e-7, dl));
    }
    const double total = std::max(1e-6, cum.back());
    std::vector<std::pair<float, float>> poly;
    poly.reserve(kMaxSegs);
    size_t si = 0u;
    for (size_t k = 0u; k < kMaxSegs; ++k) {
        const double target = total * (double(k) / double(kMaxSegs));
        while (si + 1u < res.segments.size() && cum[si + 1u] < target) ++si;
        const double seg_len = std::max(1e-7, cum[si + 1u] - cum[si]);
        const double f = std::clamp((target - cum[si]) / seg_len, 0.0, 1.0);
        const auto& s = res.segments[si];
        poly.push_back({static_cast<float>(double(s.ax) + (double(s.bx) - double(s.ax)) * f),
                        static_cast<float>(double(s.ay) + (double(s.by) - double(s.ay)) * f)});
    }
    ContourBuildResult out{};
    out.segments.reserve(kMaxSegs);
    float mn_x = 1e9f, mx_x = -1e9f, mn_y = 1e9f, mx_y = -1e9f;
    for (size_t k = 0u; k < kMaxSegs; ++k) {
        const auto& a = poly[k];
        const auto& b = poly[(k + 1u) % kMaxSegs];
        out.segments.push_back({a.first, a.second, b.first, b.second});
        mn_x = std::min(mn_x, a.first);
        mx_x = std::max(mx_x, a.first);
        mn_y = std::min(mn_y, a.second);
        mx_y = std::max(mx_y, a.second);
    }
    out.bbox_w = std::max(0.05f, mx_x - mn_x);
    out.bbox_h = std::max(0.05f, mx_y - mn_y);
    out.valid = !out.segments.empty();
    return out;
}

} // namespace sdf_studio::doc
