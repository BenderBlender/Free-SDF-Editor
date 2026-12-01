#include "studio_icons.h"

#include <algorithm>
#include <cmath>

namespace sdf_studio {
namespace {

constexpr float kPi = 3.14159265358979323846f;

inline float clampf(float x, float lo, float hi) noexcept {
    return std::clamp(x, lo, hi);
}

inline float smoothstep(float a, float b, float x) noexcept {
    const float t = clampf((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline float length2(float x, float y) noexcept {
    return std::sqrt(x * x + y * y);
}

inline float sd_circle(float px, float py, float cx, float cy, float r) noexcept {
    return length2(px - cx, py - cy) - r;
}

inline float sd_box(float px, float py, float cx, float cy, float hx, float hy) noexcept {
    const float dx = std::abs(px - cx) - hx;
    const float dy = std::abs(py - cy) - hy;
    const float out_d = length2(std::max(dx, 0.0f), std::max(dy, 0.0f));
    const float in_d = std::min(std::max(dx, dy), 0.0f);
    return out_d + in_d;
}

inline float sd_round_box(float px, float py, float cx, float cy, float hx, float hy, float r) noexcept {
    const float rr = std::min(r, std::min(hx, hy));
    return sd_box(px, py, cx, cy, std::max(0.0f, hx - rr), std::max(0.0f, hy - rr)) - rr;
}

inline float sd_ring(float px, float py, float cx, float cy, float r, float w) noexcept {
    return std::abs(length2(px - cx, py - cy) - r) - w;
}

inline float sd_segment(float px, float py, float ax, float ay, float bx, float by, float r) noexcept {
    const float pax = px - ax, pay = py - ay;
    const float bax = bx - ax, bay = by - ay;
    const float bb = std::max(1e-6f, bax * bax + bay * bay);
    const float h = clampf((pax * bax + pay * bay) / bb, 0.0f, 1.0f);
    return length2(pax - bax * h, pay - bay * h) - r;
}

inline float sd_triangle(float px, float py, float ax, float ay, float bx, float by, float cx, float cy) noexcept {
    const float e0x = bx - ax, e0y = by - ay;
    const float e1x = cx - bx, e1y = cy - by;
    const float e2x = ax - cx, e2y = ay - cy;
    const float v0x = px - ax, v0y = py - ay;
    const float v1x = px - bx, v1y = py - by;
    const float v2x = px - cx, v2y = py - cy;

    auto proj = [](float vx, float vy, float ex, float ey) {
        const float t = clampf((vx * ex + vy * ey) / std::max(1e-6f, ex * ex + ey * ey), 0.0f, 1.0f);
        return std::pair<float, float>{vx - ex * t, vy - ey * t};
    };
    const auto [pq0x, pq0y] = proj(v0x, v0y, e0x, e0y);
    const auto [pq1x, pq1y] = proj(v1x, v1y, e1x, e1y);
    const auto [pq2x, pq2y] = proj(v2x, v2y, e2x, e2y);

    const float s = (e0x * e2y - e0y * e2x >= 0.0f) ? 1.0f : -1.0f;
    const float d0 = pq0x * pq0x + pq0y * pq0y;
    const float d1 = pq1x * pq1x + pq1y * pq1y;
    const float d2 = pq2x * pq2x + pq2y * pq2y;
    const float c0 = s * (v0x * e0y - v0y * e0x);
    const float c1 = s * (v1x * e1y - v1y * e1x);
    const float c2 = s * (v2x * e2y - v2y * e2x);

    const float md = std::min({d0, d1, d2});
    const float mc = std::min({c0, c1, c2});
    return -std::sqrt(md) * (mc >= 0.0f ? 1.0f : -1.0f);
}

inline float sd_regular_poly(float px, float py, float cx, float cy, float r, int n, float rot_rad = 0.5f * kPi) noexcept {
    const float dx = px - cx;
    const float dy = py - cy;
    float ang = std::atan2(dy, dx) - rot_rad;
    const float sec = (2.0f * kPi) / float(std::max(3, n));
    ang = std::fmod(ang + 4.0f * kPi, sec) - 0.5f * sec;
    const float rad = length2(dx, dy);
    const float qx = rad * std::cos(ang);
    const float qy = std::abs(rad * std::sin(ang));
    const float apothem = r * std::cos(0.5f * sec);
    const float half_side = r * std::sin(0.5f * sec);
    const float wx = qx - apothem;
    const float wy = std::max(0.0f, qy - half_side);
    return (wx > 0.0f) ? length2(wx, wy) : -std::min(-wx, length2(wx, std::max(0.0f, half_side - qy)));
}

inline float sd_arrow(float px, float py, float ax, float ay, float bx, float by, float w, float head_s) noexcept {
    const float ux = bx - ax, uy = by - ay;
    const float L = std::max(1e-5f, length2(ux, uy));
    const float nx = ux / L, ny = uy / L;
    const float tx = -ny, ty = nx;
    const float sb = std::max(0.0f, L - head_s * 0.6f);
    const float d_shaft = sd_segment(px, py, ax, ay, ax + nx * sb, ay + ny * sb, w);
    const float hx0 = bx, hy0 = by;
    const float hx1 = bx - nx * head_s + tx * head_s * 0.72f;
    const float hy1 = by - ny * head_s + ty * head_s * 0.72f;
    const float hx2 = bx - nx * head_s - tx * head_s * 0.72f;
    const float hy2 = by - ny * head_s - ty * head_s * 0.72f;
    return std::min(d_shaft, sd_triangle(px, py, hx0, hy0, hx1, hy1, hx2, hy2));
}

inline float op_or(float a, float b) noexcept { return std::min(a, b); }
inline float op_sub(float a, float b) noexcept { return std::max(a, -b); }
inline float op_and(float a, float b) noexcept { return std::max(a, b); }
inline float op_ring_outline(float d, float w) noexcept { return std::abs(d) - w; }

// Evaluates 2D icon SDF in [-1,+1]^2 cell space (y+ up). Returns <= 0 inside filled white icon.
float eval_icon_sdf(StudioIconId id, float x, float y) noexcept {
    switch (id) {
    case StudioIconId::NewDoc: {
        float doc = sd_round_box(x, y, -0.02f, 0.0f, 0.44f, 0.58f, 0.07f);
        float cut = sd_triangle(x, y, 0.16f, 0.62f, 0.48f, 0.62f, 0.48f, 0.30f);
        float d = op_ring_outline(op_sub(doc, cut), 0.06f);
        float fold = sd_segment(x, y, 0.16f, 0.56f, 0.16f, 0.30f, 0.055f);
        fold = op_or(fold, sd_segment(x, y, 0.16f, 0.30f, 0.40f, 0.30f, 0.055f));
        return op_or(d, fold);
    }
    case StudioIconId::OpenDoc: {
        float back = sd_round_box(x, y, -0.22f, 0.28f, 0.30f, 0.18f, 0.06f);
        float body = sd_round_box(x, y, 0.0f, -0.08f, 0.56f, 0.38f, 0.07f);
        float outer = op_or(back, body);
        return op_or(op_ring_outline(outer, 0.06f), sd_segment(x, y, -0.40f, 0.12f, 0.46f, 0.12f, 0.055f));
    }
    case StudioIconId::SaveDoc: {
        float outer = op_sub(sd_round_box(x, y, 0.0f, 0.0f, 0.56f, 0.56f, 0.07f),
                             sd_triangle(x, y, 0.30f, 0.60f, 0.60f, 0.60f, 0.60f, 0.30f));
        float slot = sd_round_box(x, y, -0.05f, 0.32f, 0.28f, 0.16f, 0.03f);
        float lbl = sd_round_box(x, y, 0.0f, -0.24f, 0.34f, 0.20f, 0.04f);
        return op_sub(outer, op_or(slot, lbl));
    }
    case StudioIconId::ExportObj: {
        float box = op_sub(op_ring_outline(sd_round_box(x, y, 0.0f, -0.14f, 0.48f, 0.38f, 0.06f), 0.06f),
                           sd_box(x, y, 0.0f, 0.28f, 0.22f, 0.18f));
        float arr = sd_arrow(x, y, 0.0f, -0.18f, 0.0f, 0.64f, 0.07f, 0.30f);
        return op_or(box, arr);
    }
    case StudioIconId::Undo: {
        float arc = op_and(sd_ring(x, y, 0.08f, -0.08f, 0.44f, 0.075f),
                           -sd_box(x, y, 0.0f, -0.45f, 0.7f, 0.25f));
        arc = op_sub(arc, sd_box(x, y, -0.42f, 0.18f, 0.3f, 0.26f));
        float tip = sd_triangle(x, y, -0.58f, 0.16f, -0.18f, 0.42f, -0.18f, -0.06f);
        return op_or(arc, tip);
    }
    case StudioIconId::Redo:
        return eval_icon_sdf(StudioIconId::Undo, -x, y);
    case StudioIconId::GizmoComposite: {
        float ax_y = sd_arrow(x, y, 0.0f, -0.05f, 0.0f, 0.68f, 0.05f, 0.22f);
        float ax_x = sd_arrow(x, y, -0.05f, 0.0f, 0.68f, 0.0f, 0.05f, 0.22f);
        float ring = sd_ring(x, y, 0.0f, 0.0f, 0.46f, 0.05f);
        return op_or(op_or(ax_y, ax_x), ring);
    }
    case StudioIconId::GizmoMove: {
        float a0 = sd_arrow(x, y, 0.0f, 0.0f, 0.0f, 0.68f, 0.055f, 0.22f);
        float a1 = sd_arrow(x, y, 0.0f, 0.0f, 0.0f, -0.68f, 0.055f, 0.22f);
        float a2 = sd_arrow(x, y, 0.0f, 0.0f, 0.68f, 0.0f, 0.055f, 0.22f);
        float a3 = sd_arrow(x, y, 0.0f, 0.0f, -0.68f, 0.0f, 0.055f, 0.22f);
        return op_or(op_or(a0, a1), op_or(a2, a3));
    }
    case StudioIconId::GizmoRotate: {
        float ring = op_sub(sd_ring(x, y, 0.0f, 0.0f, 0.48f, 0.07f),
                            sd_box(x, y, 0.45f, 0.45f, 0.35f, 0.35f));
        float tip = sd_triangle(x, y, 0.66f, 0.08f, 0.32f, 0.14f, 0.48f, -0.18f);
        float cdot = sd_circle(x, y, 0.0f, 0.0f, 0.12f);
        return op_or(ring, op_or(tip, cdot));
    }
    case StudioIconId::GizmoScale: {
        float outer = op_ring_outline(sd_round_box(x, y, 0.0f, 0.0f, 0.56f, 0.56f, 0.05f), 0.055f);
        float inner = sd_round_box(x, y, -0.22f, -0.22f, 0.24f, 0.24f, 0.04f);
        float arr = sd_arrow(x, y, 0.02f, 0.02f, 0.50f, 0.50f, 0.05f, 0.22f);
        return op_or(outer, op_or(inner, arr));
    }
    case StudioIconId::Brush: {
        float tip = sd_triangle(x, y, -0.48f, -0.48f, -0.30f, -0.08f, -0.08f, -0.30f);
        float body = sd_segment(x, y, -0.16f, -0.16f, 0.44f, 0.44f, 0.14f);
        return op_or(tip, body);
    }
    case StudioIconId::SprayPaint: {
        float noz = sd_round_box(x, y, -0.22f, -0.22f, 0.20f, 0.24f, 0.05f);
        float d1 = sd_circle(x, y, 0.28f, 0.38f, 0.09f);
        float d2 = sd_circle(x, y, 0.46f, 0.12f, 0.07f);
        float d3 = sd_circle(x, y, 0.10f, 0.48f, 0.07f);
        return op_or(op_or(noz, d1), op_or(d2, d3));
    }
    case StudioIconId::CopyAttr: {
        float b = op_ring_outline(sd_round_box(x, y, -0.16f, 0.16f, 0.32f, 0.38f, 0.05f), 0.055f);
        float f = sd_round_box(x, y, 0.16f, -0.16f, 0.32f, 0.38f, 0.05f);
        return op_or(op_sub(b, sd_round_box(x, y, 0.16f, -0.16f, 0.36f, 0.42f, 0.05f)), f);
    }
    case StudioIconId::PasteAttr: {
        float clip = sd_round_box(x, y, 0.0f, 0.52f, 0.20f, 0.10f, 0.04f);
        float brd = op_ring_outline(sd_round_box(x, y, 0.0f, -0.06f, 0.44f, 0.50f, 0.06f), 0.06f);
        float arr = sd_arrow(x, y, 0.0f, 0.22f, 0.0f, -0.34f, 0.05f, 0.20f);
        return op_or(clip, op_or(brd, arr));
    }
    case StudioIconId::ResetAttr:
        return op_or(sd_ring(x, y, 0.0f, 0.0f, 0.46f, 0.07f),
                     sd_triangle(x, y, 0.52f, 0.02f, 0.28f, 0.34f, 0.64f, 0.28f));
    case StudioIconId::SpaceToggle: {
        float g = op_ring_outline(sd_circle(x, y, 0.0f, 0.0f, 0.54f), 0.055f);
        float h = sd_segment(x, y, -0.52f, 0.0f, 0.52f, 0.0f, 0.045f);
        float v = sd_segment(x, y, 0.0f, -0.52f, 0.0f, 0.52f, 0.045f);
        return op_or(g, op_or(h, v));
    }

    // Core Primitives (Row 1)
    case StudioIconId::PrimBox:
        return sd_round_box(x, y, 0.0f, 0.0f, 0.50f, 0.50f, 0.04f);
    case StudioIconId::PrimRoundBox:
        return sd_round_box(x, y, 0.0f, 0.0f, 0.52f, 0.52f, 0.20f);
    case StudioIconId::PrimSphere: {
        float s = sd_circle(x, y, 0.0f, 0.0f, 0.56f);
        float hi = sd_circle(x, y, -0.18f, 0.20f, 0.16f);
        float eq = op_ring_outline(sd_circle(x, y, 0.0f, 0.0f, 0.56f), 0.04f);
        return op_or(op_sub(s, hi), eq);
    }
    case StudioIconId::PrimCylinder: {
        float body = sd_box(x, y, 0.0f, -0.04f, 0.44f, 0.36f);
        float bot = sd_round_box(x, y, 0.0f, -0.38f, 0.44f, 0.16f, 0.16f);
        float top = sd_round_box(x, y, 0.0f, 0.36f, 0.44f, 0.16f, 0.16f);
        float cyl = op_or(body, op_or(bot, top));
        float rim = sd_segment(x, y, -0.36f, 0.28f, 0.36f, 0.28f, 0.035f);
        return op_sub(cyl, rim);
    }
    case StudioIconId::PrimTorus:
        return sd_ring(x, y, 0.0f, 0.0f, 0.38f, 0.18f);
    case StudioIconId::PrimCapsule:
        return sd_segment(x, y, 0.0f, -0.28f, 0.0f, 0.28f, 0.32f);
    case StudioIconId::PrimCone:
        return op_or(sd_triangle(x, y, 0.0f, 0.58f, -0.52f, -0.44f, 0.52f, -0.44f),
                     sd_round_box(x, y, 0.0f, -0.46f, 0.52f, 0.12f, 0.12f));
    case StudioIconId::PrimTriangle:
        return sd_triangle(x, y, 0.0f, 0.56f, -0.56f, -0.48f, 0.56f, -0.48f);
    case StudioIconId::PrimPolygon:
        return sd_regular_poly(x, y, 0.0f, -0.02f, 0.56f, 5, 0.5f * kPi);
    case StudioIconId::PrimHexPrism:
        return sd_regular_poly(x, y, 0.0f, 0.0f, 0.56f, 6, 0.5f * kPi);
    case StudioIconId::PrimRhombus: {
        float t0 = sd_triangle(x, y, 0.0f, 0.58f, -0.46f, 0.04f, 0.46f, 0.04f);
        float t1 = sd_triangle(x, y, 0.0f, -0.58f, 0.46f, 0.04f, -0.46f, 0.04f);
        return op_or(t0, t1) - 0.04f;
    }
    case StudioIconId::PrimBPoly: {
        float t0 = sd_triangle(x, y, -0.50f, -0.42f, 0.10f, 0.58f, 0.52f, 0.14f);
        float t1 = sd_triangle(x, y, -0.50f, -0.42f, 0.52f, 0.14f, 0.24f, -0.50f);
        return op_or(t0, t1);
    }
    case StudioIconId::PrimTube: {
        float s0 = sd_segment(x, y, -0.46f, -0.36f, -0.10f, 0.36f, 0.14f);
        float s1 = sd_segment(x, y, -0.10f, 0.36f, 0.14f, -0.36f, 0.14f);
        float s2 = sd_segment(x, y, 0.14f, -0.36f, 0.48f, 0.36f, 0.14f);
        return op_or(s0, op_or(s1, s2));
    }
    case StudioIconId::PrimPipe: {
        float p0 = sd_segment(x, y, -0.44f, -0.42f, -0.44f, 0.26f, 0.14f);
        float p1 = sd_segment(x, y, -0.44f, 0.26f, 0.44f, 0.26f, 0.14f);
        float fl0 = sd_round_box(x, y, -0.44f, -0.44f, 0.24f, 0.07f, 0.02f);
        float fl1 = sd_round_box(x, y, 0.44f, 0.26f, 0.07f, 0.24f, 0.02f);
        return op_or(op_or(p0, p1), op_or(fl0, fl1));
    }
    case StudioIconId::PrimLink:
        return op_ring_outline(sd_round_box(x, y, 0.0f, 0.0f, 0.54f, 0.32f, 0.30f), 0.13f);
    case StudioIconId::PrimCoin:
        return sd_round_box(x, y, 0.0f, 0.0f, 0.54f, 0.24f, 0.22f);

    // Row 2
    case StudioIconId::PrimPill:
        return sd_segment(x, y, -0.28f, 0.0f, 0.28f, 0.0f, 0.28f);
    case StudioIconId::PrimBicapsule: {
        float c0 = sd_circle(x, y, 0.0f, -0.32f, 0.30f);
        float c1 = sd_circle(x, y, 0.0f, 0.32f, 0.22f);
        float lk = sd_segment(x, y, 0.0f, -0.32f, 0.0f, 0.32f, 0.22f);
        return op_or(lk, op_or(c0, c1));
    }
    case StudioIconId::PrimRoundCone: {
        float c0 = sd_circle(x, y, 0.0f, -0.34f, 0.34f);
        float c1 = sd_circle(x, y, 0.0f, 0.36f, 0.16f);
        float m = sd_triangle(x, y, -0.33f, -0.30f, 0.33f, -0.30f, 0.0f, 0.42f);
        return op_or(m, op_or(c0, c1));
    }
    case StudioIconId::PrimSubBox: {
        float bx = op_ring_outline(sd_round_box(x, y, 0.0f, 0.0f, 0.50f, 0.50f, 0.06f), 0.08f);
        float bar = sd_round_box(x, y, 0.0f, 0.0f, 0.28f, 0.07f, 0.02f);
        return op_or(bx, bar);
    }
    case StudioIconId::PrimTunnelCut: {
        float bx = sd_round_box(x, y, 0.0f, 0.0f, 0.54f, 0.46f, 0.08f);
        float hole = sd_circle(x, y, 0.0f, 0.0f, 0.24f);
        return op_sub(bx, hole);
    }
    case StudioIconId::PrimArray: {
        float d = 1e6f;
        for (int r = -1; r <= 1; r += 2) {
            for (int c = -1; c <= 1; c += 2) {
                d = op_or(d, sd_round_box(x, y, float(c) * 0.28f, float(r) * 0.28f, 0.18f, 0.18f, 0.04f));
            }
        }
        return d;
    }
    case StudioIconId::ViewModelClay:
        return op_sub(sd_circle(x, y, 0.0f, 0.0f, 0.52f), sd_circle(x, y, 0.18f, 0.18f, 0.16f));
    case StudioIconId::ViewRender: {
        float c = sd_circle(x, y, 0.0f, 0.0f, 0.36f);
        float rays = op_or(sd_segment(x, y, -0.60f, 0.0f, 0.60f, 0.0f, 0.045f),
                           sd_segment(x, y, 0.0f, -0.60f, 0.0f, 0.60f, 0.045f));
        return op_or(c, rays);
    }
    case StudioIconId::ViewNormals: {
        float d = op_ring_outline(sd_circle(x, y, 0.0f, 0.0f, 0.52f), 0.06f);
        float a = sd_arrow(x, y, 0.0f, -0.10f, 0.0f, 0.42f, 0.055f, 0.18f);
        return op_or(d, a);
    }
    case StudioIconId::ViewBricks: {
        float d = 1e6f;
        for (int r = -1; r <= 1; ++r) {
            for (int c = -1; c <= 1; ++c) {
                d = op_or(d, sd_round_box(x, y, float(c) * 0.34f, float(r) * 0.34f, 0.12f, 0.12f, 0.02f));
            }
        }
        return d;
    }

    // Row 3: CSG Operations, Profiles, Blend, Symmetry, Shell, Hole
    case StudioIconId::CsgUnion:
        return op_or(sd_circle(x, y, -0.18f, -0.04f, 0.38f), sd_circle(x, y, 0.22f, 0.08f, 0.36f));
    case StudioIconId::CsgSubtract: {
        float a = sd_circle(x, y, -0.18f, -0.04f, 0.40f);
        float b = sd_circle(x, y, 0.22f, 0.12f, 0.34f);
        float r = op_ring_outline(b, 0.045f);
        return op_or(op_sub(a, b), op_and(r, -a));
    }
    case StudioIconId::CsgIntersect: {
        float a = sd_circle(x, y, -0.18f, 0.0f, 0.40f);
        float b = sd_circle(x, y, 0.18f, 0.0f, 0.40f);
        float ring = op_or(op_ring_outline(a, 0.04f), op_ring_outline(b, 0.04f));
        return op_or(op_and(a, b), ring);
    }
    case StudioIconId::CsgInset: {
        float a = op_ring_outline(sd_circle(x, y, -0.14f, 0.0f, 0.42f), 0.055f);
        float b = op_ring_outline(sd_circle(x, y, 0.20f, 0.0f, 0.38f), 0.055f);
        float c = op_and(sd_circle(x, y, -0.14f, 0.0f, 0.34f), sd_circle(x, y, 0.20f, 0.0f, 0.30f));
        return op_or(op_or(a, b), c);
    }
    case StudioIconId::ProfileExtrude: {
        float base = sd_round_box(x, y, 0.0f, -0.34f, 0.44f, 0.14f, 0.03f);
        float arr = sd_arrow(x, y, 0.0f, -0.14f, 0.0f, 0.56f, 0.07f, 0.26f);
        return op_or(base, arr);
    }
    case StudioIconId::ProfileRevolve: {
        float axis = sd_segment(x, y, 0.0f, -0.58f, 0.0f, 0.58f, 0.055f);
        float arc = op_sub(sd_ring(x, y, 0.0f, 0.0f, 0.42f, 0.065f), sd_box(x, y, 0.0f, 0.45f, 0.5f, 0.25f));
        float tip = sd_triangle(x, y, 0.44f, 0.22f, 0.20f, 0.18f, 0.32f, 0.44f);
        return op_or(axis, op_or(arc, tip));
    }
    case StudioIconId::ProfileTorus: {
        float outer = sd_ring(x, y, 0.0f, 0.0f, 0.44f, 0.12f);
        float ax = sd_circle(x, y, 0.0f, 0.0f, 0.10f);
        return op_or(outer, ax);
    }
    case StudioIconId::BlendNone:
        return op_or(sd_segment(x, y, -0.46f, -0.46f, -0.46f, 0.46f, 0.09f),
                     sd_segment(x, y, -0.46f, -0.46f, 0.46f, -0.46f, 0.09f));
    case StudioIconId::BlendSmooth: {
        float c = sd_ring(x, y, -0.02f, -0.02f, 0.44f, 0.09f);
        float quarter = op_and(c, op_and(0.02f - x, 0.02f - y));
        float s0 = sd_segment(x, y, -0.46f, -0.02f, -0.46f, 0.48f, 0.09f);
        float s1 = sd_segment(x, y, -0.02f, -0.46f, 0.48f, -0.46f, 0.09f);
        return op_or(quarter, op_or(s0, s1));
    }
    case StudioIconId::BlendChamfer: {
        float s0 = sd_segment(x, y, -0.46f, 0.48f, -0.46f, -0.04f, 0.09f);
        float s1 = sd_segment(x, y, -0.46f, -0.04f, -0.04f, -0.46f, 0.09f);
        float s2 = sd_segment(x, y, -0.04f, -0.46f, 0.48f, -0.46f, 0.09f);
        return op_or(s0, op_or(s1, s2));
    }
    case StudioIconId::BlendInverted: {
        float q = sd_ring(x, y, -0.46f, -0.46f, 0.56f, 0.09f);
        float mask = sd_box(x, y, -0.18f, -0.18f, 0.28f, 0.28f);
        float arc = op_and(q, mask);
        float s0 = sd_segment(x, y, -0.46f, 0.10f, -0.46f, 0.52f, 0.09f);
        float s1 = sd_segment(x, y, 0.10f, -0.46f, 0.52f, -0.46f, 0.09f);
        return op_or(arc, op_or(s0, s1));
    }
    case StudioIconId::MirrorX: {
        float ax = sd_segment(x, y, 0.0f, -0.58f, 0.0f, 0.58f, 0.045f);
        float tL = sd_triangle(x, y, -0.54f, -0.34f, -0.14f, 0.0f, -0.54f, 0.34f);
        float tR = sd_triangle(x, y, 0.54f, -0.34f, 0.54f, 0.34f, 0.14f, 0.0f);
        return op_or(ax, op_or(tL, tR));
    }
    case StudioIconId::MirrorY:
        return eval_icon_sdf(StudioIconId::MirrorX, y, x);
    case StudioIconId::MirrorZ: {
        float ax = sd_segment(x, y, -0.44f, -0.44f, 0.44f, 0.44f, 0.045f);
        float c0 = sd_circle(x, y, -0.26f, 0.26f, 0.20f);
        float c1 = op_ring_outline(sd_circle(x, y, 0.26f, -0.26f, 0.18f), 0.055f);
        return op_or(ax, op_or(c0, c1));
    }
    case StudioIconId::ShellHollow:
        return op_ring_outline(sd_round_box(x, y, 0.0f, 0.0f, 0.44f, 0.44f, 0.08f), 0.10f);
    case StudioIconId::HoleBore:
        return op_sub(sd_round_box(x, y, 0.0f, 0.0f, 0.52f, 0.52f, 0.10f), sd_circle(x, y, 0.0f, 0.0f, 0.24f));

    // Row 4: Outliner & Camera
    case StudioIconId::EyeOpen: {
        float top = sd_circle(x, y, 0.0f, -0.35f, 0.72f);
        float bot = sd_circle(x, y, 0.0f, 0.35f, 0.72f);
        float eye = op_ring_outline(op_and(top, bot), 0.06f);
        float pupil = sd_circle(x, y, 0.0f, 0.0f, 0.18f);
        return op_or(eye, pupil);
    }
    case StudioIconId::EyeClosed:
        return op_or(eval_icon_sdf(StudioIconId::EyeOpen, x, y),
                     sd_segment(x, y, -0.52f, -0.42f, 0.52f, 0.42f, 0.065f));
    case StudioIconId::LockClosed: {
        float body = sd_round_box(x, y, 0.0f, -0.22f, 0.40f, 0.30f, 0.06f);
        float shackle = op_sub(sd_ring(x, y, 0.0f, 0.14f, 0.24f, 0.07f), sd_box(x, y, 0.0f, -0.14f, 0.4f, 0.25f));
        return op_or(body, shackle);
    }
    case StudioIconId::MoveUp:
        return op_or(sd_segment(x, y, -0.42f, -0.16f, 0.0f, 0.28f, 0.09f),
                     sd_segment(x, y, 0.0f, 0.28f, 0.42f, -0.16f, 0.09f));
    case StudioIconId::MoveDown:
        return eval_icon_sdf(StudioIconId::MoveUp, x, -y);
    case StudioIconId::Duplicate:
        return eval_icon_sdf(StudioIconId::CopyAttr, x, y);
    case StudioIconId::DeleteTrash: {
        float lid = sd_round_box(x, y, 0.0f, 0.36f, 0.46f, 0.06f, 0.02f);
        float top = sd_round_box(x, y, 0.0f, 0.48f, 0.18f, 0.06f, 0.02f);
        float bin = op_ring_outline(sd_round_box(x, y, 0.0f, -0.14f, 0.34f, 0.38f, 0.04f), 0.06f);
        return op_or(op_or(lid, top), bin);
    }
    case StudioIconId::CamPersp: {
        float f0 = sd_segment(x, y, -0.50f, -0.34f, 0.50f, -0.34f, 0.055f);
        float f1 = sd_segment(x, y, -0.28f, 0.34f, 0.28f, 0.34f, 0.055f);
        float f2 = sd_segment(x, y, -0.50f, -0.34f, -0.28f, 0.34f, 0.055f);
        float f3 = sd_segment(x, y, 0.50f, -0.34f, 0.28f, 0.34f, 0.055f);
        return op_or(op_or(f0, f1), op_or(f2, f3));
    }
    case StudioIconId::CamOrtho:
        return op_ring_outline(sd_round_box(x, y, 0.0f, 0.0f, 0.44f, 0.44f, 0.03f), 0.06f);
    case StudioIconId::CamFree: {
        float s = sd_triangle(x, y, -0.52f, -0.30f, 0.56f, 0.0f, -0.52f, 0.30f);
        return op_sub(s, sd_circle(x, y, -0.56f, 0.0f, 0.24f));
    }
    case StudioIconId::CamFocus: {
        float ring = op_ring_outline(sd_round_box(x, y, 0.0f, 0.0f, 0.50f, 0.50f, 0.06f), 0.055f);
        float gap = op_or(sd_box(x, y, 0.0f, 0.0f, 0.20f, 0.70f), sd_box(x, y, 0.0f, 0.0f, 0.70f, 0.20f));
        float dot = sd_circle(x, y, 0.0f, 0.0f, 0.14f);
        return op_or(op_sub(ring, gap), dot);
    }
    case StudioIconId::CamReorient:
        return eval_icon_sdf(StudioIconId::GizmoRotate, x, y);
    case StudioIconId::ToggleGrid: {
        float d = 1e6f;
        for (int i = -1; i <= 1; ++i) {
            const float o = float(i) * 0.34f;
            d = op_or(d, sd_segment(x, y, -0.52f, o, 0.52f, o, 0.045f));
            d = op_or(d, sd_segment(x, y, o, -0.52f, o, 0.52f, 0.045f));
        }
        return d;
    }
    case StudioIconId::ToggleAO:
        return op_or(op_ring_outline(sd_circle(x, y, 0.0f, 0.0f, 0.50f), 0.06f),
                     sd_circle(x, y, -0.14f, -0.14f, 0.28f));
    case StudioIconId::DropFloor:
        return op_or(sd_arrow(x, y, 0.0f, 0.56f, 0.0f, -0.26f, 0.065f, 0.24f),
                     sd_segment(x, y, -0.54f, -0.44f, 0.54f, -0.44f, 0.06f));
    case StudioIconId::ToggleShadows: {
        float ball = sd_circle(x, y, -0.12f, 0.16f, 0.32f);
        float shad = sd_round_box(x, y, 0.18f, -0.34f, 0.38f, 0.10f, 0.10f);
        return op_or(ball, shad);
    }
    case StudioIconId::SurfaceSnap: {
        float u = op_sub(sd_ring(x, y, 0.0f, -0.06f, 0.38f, 0.11f), sd_box(x, y, 0.0f, 0.36f, 0.6f, 0.36f));
        float l0 = sd_segment(x, y, -0.38f, -0.06f, -0.38f, 0.42f, 0.11f);
        float l1 = sd_segment(x, y, 0.38f, -0.06f, 0.38f, 0.42f, 0.11f);
        return op_or(u, op_or(l0, l1));
    }
    case StudioIconId::CsgReplace: {
        float a = op_ring_outline(sd_circle(x, y, -0.16f, 0.0f, 0.40f), 0.055f);
        float b = sd_circle(x, y, 0.18f, 0.0f, 0.36f);
        float ov = op_and(sd_circle(x, y, -0.16f, 0.0f, 0.40f), b);
        float rim = op_ring_outline(b, 0.05f);
        return op_or(op_or(a, rim), ov);
    }
    case StudioIconId::Eyedropper: {
        float tip = sd_segment(x, y, -0.44f, 0.44f, 0.05f, -0.05f, 0.08f);
        float collar = sd_segment(x, y, -0.08f, 0.22f, 0.22f, -0.08f, 0.09f);
        float bulb = sd_segment(x, y, 0.08f, -0.08f, 0.38f, -0.38f, 0.17f);
        return op_or(op_or(tip, collar), bulb);
    }
    case StudioIconId::PrimChr: {
        float l = sd_segment(x, y, -0.38f, 0.44f, 0.0f, -0.44f, 0.085f);
        float r = sd_segment(x, y, 0.38f, 0.44f, 0.0f, -0.44f, 0.085f);
        float bar = sd_segment(x, y, -0.22f, 0.10f, 0.22f, 0.10f, 0.075f);
        return op_or(op_or(l, r), bar);
    }
    case StudioIconId::PrimSvg: {
        float c0 = sd_segment(x, y, -0.38f, 0.28f, 0.38f, -0.28f, 0.065f);
        float c1 = sd_segment(x, y, -0.38f, -0.28f, 0.38f, 0.28f, 0.065f);
        float n0 = sd_circle(x, y, -0.38f, 0.28f, 0.14f);
        float n1 = sd_circle(x, y, 0.38f, -0.28f, 0.14f);
        float n2 = sd_circle(x, y, 0.0f, 0.0f, 0.14f);
        return op_or(op_or(op_or(c0, c1), op_or(n0, n1)), n2);
    }
    case StudioIconId::PrimCircle: {
        float ring = op_ring_outline(sd_circle(x, y, 0.0f, 0.0f, 0.42f), 0.08f);
        float cut = sd_box(x, y, 0.28f, 0.28f, 0.28f, 0.28f);
        float r0 = sd_segment(x, y, 0.0f, 0.0f, 0.42f, 0.0f, 0.055f);
        float r1 = sd_segment(x, y, 0.0f, 0.0f, 0.0f, 0.42f, 0.055f);
        return op_or(op_sub(ring, cut), op_or(r0, r1));
    }
    case StudioIconId::Ruler3D: {
        float bar = sd_segment(x, y, -0.44f, 0.28f, 0.44f, -0.28f, 0.07f);
        float t0 = sd_segment(x, y, -0.24f, 0.15f, -0.33f, 0.01f, 0.045f);
        float t1 = sd_segment(x, y, 0.0f, 0.0f, -0.09f, -0.14f, 0.045f);
        float t2 = sd_segment(x, y, 0.24f, -0.15f, 0.15f, -0.29f, 0.045f);
        return op_or(op_or(bar, t0), op_or(t1, t2));
    }
    case StudioIconId::WireframeMode: {
        float outer = op_ring_outline(sd_box(x, y, 0.0f, 0.0f, 0.42f, 0.42f), 0.055f);
        float d0 = sd_segment(x, y, -0.42f, -0.42f, 0.42f, 0.42f, 0.045f);
        float d1 = sd_segment(x, y, 0.42f, -0.42f, -0.42f, 0.42f, 0.045f);
        return op_or(outer, op_or(d0, d1));
    }
    case StudioIconId::BrowserDocs: {
        float body = op_ring_outline(sd_box(x, y, 0.0f, 0.08f, 0.44f, 0.30f), 0.055f);
        float tab = sd_box(x, y, -0.20f, -0.26f, 0.22f, 0.08f);
        return op_or(body, tab);
    }
    case StudioIconId::KitbashLib: {
        // 2x2 modular blocks + gear tooth accents
        float b0 = sd_round_box(x, y, -0.24f, 0.24f, 0.16f, 0.16f, 0.04f);
        float b1 = sd_round_box(x, y, 0.24f, 0.24f, 0.16f, 0.16f, 0.04f);
        float b2 = sd_round_box(x, y, -0.24f, -0.24f, 0.16f, 0.16f, 0.04f);
        float c3 = op_sub(sd_circle(x, y, 0.24f, -0.24f, 0.19f), sd_circle(x, y, 0.24f, -0.24f, 0.07f));
        return op_or(op_or(b0, b1), op_or(b2, c3));
    }
    case StudioIconId::PrimGear: {
        float ang = std::atan2(y, x);
        float r = length2(x, y);
        float s = std::cos(8.0f * ang);
        float gear_body = r - (0.37f + 0.09f * clampf(s * 2.2f, -1.0f, 1.0f));
        float hole = sd_circle(x, y, 0.0f, 0.0f, 0.14f);
        return op_sub(gear_body, hole);
    }
    default:
        return sd_circle(x, y, 0.0f, 0.0f, 0.28f);
    }
}

void downsample_2x2(const std::vector<uint8_t>& src, uint32_t sw, uint32_t sh, std::vector<uint8_t>& dst) {
    const uint32_t dw = std::max(1u, sw / 2u);
    const uint32_t dh = std::max(1u, sh / 2u);
    dst.resize(size_t(dw) * size_t(dh) * 4u);
    for (uint32_t y = 0; y < dh; ++y) {
        for (uint32_t x = 0; x < dw; ++x) {
            uint32_t r = 0, g = 0, b = 0, a = 0;
            for (uint32_t dy = 0; dy < 2u; ++dy) {
                for (uint32_t dx = 0; dx < 2u; ++dx) {
                    const size_t si = (size_t(std::min(y * 2u + dy, sh - 1u)) * sw + std::min(x * 2u + dx, sw - 1u)) * 4u;
                    r += src[si + 0];
                    g += src[si + 1];
                    b += src[si + 2];
                    a += src[si + 3];
                }
            }
            const size_t di = (size_t(y) * dw + x) * 4u;
            dst[di + 0] = static_cast<uint8_t>((r + 2u) >> 2);
            dst[di + 1] = static_cast<uint8_t>((g + 2u) >> 2);
            dst[di + 2] = static_cast<uint8_t>((b + 2u) >> 2);
            dst[di + 3] = static_cast<uint8_t>((a + 2u) >> 2);
        }
    }
}

} // namespace

IconAtlasData generate_studio_icon_atlas() {
    IconAtlasData out{};
    out.width = kIconAtlasSize;
    out.height = kIconAtlasSize;
    out.mips[0].assign(size_t(kIconAtlasSize) * size_t(kIconAtlasSize) * 4u, 0u);

    static constexpr StudioIconId kIcons[] = {
        StudioIconId::NewDoc, StudioIconId::OpenDoc, StudioIconId::SaveDoc, StudioIconId::ExportObj,
        StudioIconId::Undo, StudioIconId::Redo, StudioIconId::GizmoComposite, StudioIconId::GizmoMove,
        StudioIconId::GizmoRotate, StudioIconId::GizmoScale, StudioIconId::Brush, StudioIconId::SprayPaint,
        StudioIconId::CopyAttr, StudioIconId::PasteAttr, StudioIconId::ResetAttr, StudioIconId::SpaceToggle,
        StudioIconId::PrimBox, StudioIconId::PrimRoundBox, StudioIconId::PrimSphere, StudioIconId::PrimCylinder,
        StudioIconId::PrimTorus, StudioIconId::PrimCapsule, StudioIconId::PrimCone, StudioIconId::PrimTriangle,
        StudioIconId::PrimPolygon, StudioIconId::PrimHexPrism, StudioIconId::PrimRhombus, StudioIconId::PrimBPoly,
        StudioIconId::PrimTube, StudioIconId::PrimPipe, StudioIconId::PrimLink, StudioIconId::PrimCoin,
        StudioIconId::PrimPill, StudioIconId::PrimBicapsule, StudioIconId::PrimRoundCone, StudioIconId::PrimSubBox,
        StudioIconId::PrimTunnelCut, StudioIconId::PrimArray, StudioIconId::ViewModelClay, StudioIconId::ViewRender,
        StudioIconId::ViewNormals, StudioIconId::ViewBricks,
        StudioIconId::CsgUnion, StudioIconId::CsgSubtract, StudioIconId::CsgIntersect, StudioIconId::CsgInset,
        StudioIconId::ProfileExtrude, StudioIconId::ProfileRevolve, StudioIconId::ProfileTorus,
        StudioIconId::BlendNone, StudioIconId::BlendSmooth, StudioIconId::BlendChamfer, StudioIconId::BlendInverted,
        StudioIconId::MirrorX, StudioIconId::MirrorY, StudioIconId::MirrorZ,
        StudioIconId::ShellHollow, StudioIconId::HoleBore,
        StudioIconId::EyeOpen, StudioIconId::EyeClosed, StudioIconId::LockClosed,
        StudioIconId::MoveUp, StudioIconId::MoveDown, StudioIconId::Duplicate, StudioIconId::DeleteTrash,
        StudioIconId::CamPersp, StudioIconId::CamOrtho, StudioIconId::CamFree, StudioIconId::CamFocus,
        StudioIconId::CamReorient, StudioIconId::ToggleGrid, StudioIconId::ToggleAO, StudioIconId::DropFloor,
        StudioIconId::ToggleShadows, StudioIconId::SurfaceSnap,
        StudioIconId::CsgReplace, StudioIconId::Eyedropper,
        StudioIconId::PrimChr, StudioIconId::PrimSvg, StudioIconId::PrimCircle,
        StudioIconId::Ruler3D, StudioIconId::WireframeMode, StudioIconId::BrowserDocs,
        StudioIconId::KitbashLib, StudioIconId::PrimGear,
    };
    const float aa = 0.036f;
    for (const StudioIconId id : kIcons) {
        const uint32_t idx = static_cast<uint32_t>(id);
        const uint32_t gx = idx % kIconGridCols;
        const uint32_t gy = idx / kIconGridCols;
        if (gy >= kIconGridCols) continue;
        const uint32_t px0 = gx * kIconCellSize;
        const uint32_t py0 = gy * kIconCellSize;

        for (uint32_t ly = 0; ly < kIconCellSize; ++ly) {
            for (uint32_t lx = 0; lx < kIconCellSize; ++lx) {
                float cov = 0.0f;
                for (int sy = 0; sy < 2; ++sy) {
                    for (int sx = 0; sx < 2; ++sx) {
                        const float fx = (float(lx) + (sx == 0 ? 0.25f : 0.75f)) / float(kIconCellSize);
                        const float fy = (float(ly) + (sy == 0 ? 0.25f : 0.75f)) / float(kIconCellSize);
                        const float nx = fx * 2.0f - 1.0f;
                        const float ny = 1.0f - fy * 2.0f;
                        const float d = eval_icon_sdf(id, nx * 1.15f, ny * 1.15f);
                        cov += smoothstep(aa, -aa, d);
                    }
                }
                const uint8_t alpha = static_cast<uint8_t>(clampf(cov * 0.25f * 255.0f + 0.5f, 0.0f, 255.0f));
                const size_t di = (size_t(py0 + ly) * kIconAtlasSize + (px0 + lx)) * 4u;
                out.mips[0][di + 0] = 255u;
                out.mips[0][di + 1] = 255u;
                out.mips[0][di + 2] = 255u;
                out.mips[0][di + 3] = alpha;
            }
        }
    }

    uint32_t w = kIconAtlasSize;
    uint32_t h = kIconAtlasSize;
    for (uint32_t m = 1u; m < kIconMipLevels; ++m) {
        downsample_2x2(out.mips[m - 1u], w, h, out.mips[m]);
        w = std::max(1u, w / 2u);
        h = std::max(1u, h / 2u);
    }
    return out;
}

IconUvRect icon_uv_rect(StudioIconId id) noexcept {
    const uint32_t idx = static_cast<uint32_t>(id);
    const uint32_t gx = idx % kIconGridCols;
    const uint32_t gy = idx / kIconGridCols;
    const float inv = 1.0f / float(kIconAtlasSize);
    const float pad = 1.0f;
    return {
        (float(gx * kIconCellSize) + pad) * inv,
        (float(gy * kIconCellSize) + pad) * inv,
        (float((gx + 1u) * kIconCellSize) - pad) * inv,
        (float((gy + 1u) * kIconCellSize) - pad) * inv,
    };
}

} // namespace sdf_studio
