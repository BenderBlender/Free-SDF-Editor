// Скалярные формулы эталона проверяются отдельно от общего исходника CPU/GPU.

#include "sdf_reference.h"
#include <cmath>
#include <algorithm>
#include <limits>

namespace sdf {

// ============================================================================
// PRIMITIVES
// ============================================================================

float sphere(const float3& p, float radius) {
    return std::sqrt(p.x*p.x + p.y*p.y + p.z*p.z) - radius;
}

float box(const float3& p, const float3& half_extents) {
    float3 q = {
        std::abs(p.x) - half_extents.x,
        std::abs(p.y) - half_extents.y,
        std::abs(p.z) - half_extents.z
    };

    float len_max_q = std::sqrt(
        std::max(q.x, 0.0f) * std::max(q.x, 0.0f) +
        std::max(q.y, 0.0f) * std::max(q.y, 0.0f) +
        std::max(q.z, 0.0f) * std::max(q.z, 0.0f)
    );

    return len_max_q + std::min(std::max(q.x, std::max(q.y, q.z)), 0.0f);
}

float cylinder_y(const float3& p, float radius) {
    return std::sqrt(p.x*p.x + p.z*p.z) - radius;
}

float rounded_box(const float3& p, const float3& half, float rounding) {
    const double r = std::clamp(rounding, 0.0f, std::min({half.x, half.y, half.z}));
    const double x = std::abs(double(p.x)) - half.x + r;
    const double y = std::abs(double(p.y)) - half.y + r;
    const double z = std::abs(double(p.z)) - half.z + r;
    const double exterior = std::hypot(std::max(x, 0.0), std::max(y, 0.0), std::max(z, 0.0));
    return float(exterior + std::min(0.0, std::max({x, y, z})) - r);
}

float rounded_cylinder_y(const float3& p, float radius, float h, float rounding) {
    const double r = std::clamp(rounding, 0.0f, std::min(radius, h));
    const double radial = std::hypot(double(p.x), double(p.z)) - radius + r;
    const double axial = std::abs(double(p.y)) - h + r;
    const double exterior = std::hypot(std::max(radial, 0.0), std::max(axial, 0.0));
    return float(exterior + std::min(0.0, std::max(radial, axial)) - r);
}

float capped_cylinder_y(const float3& p, float radius, float h) {
    float dx = std::abs(std::sqrt(p.x*p.x + p.z*p.z)) - radius;
    float dy = std::abs(p.y) - h;

    return std::min(std::max(dx, dy), 0.0f) +
           std::sqrt(std::max(dx, 0.0f) * std::max(dx, 0.0f) +
                    std::max(dy, 0.0f) * std::max(dy, 0.0f));
}

float torus_xz(const float3& p, float major_r, float minor_r) {
    float qx = std::sqrt(p.x*p.x + p.z*p.z) - major_r;
    float qy = p.y;
    return std::sqrt(qx*qx + qy*qy) - minor_r;
}

float link(const float3& p, float half_straight, float bend_radius, float tube_radius) {
    const double x = std::abs(double(p.x)), y = std::abs(double(p.y)), z = std::abs(double(p.z));
    const double r = bend_radius, tube = tube_radius;
    const double end_y = y - half_straight;
    if (tube > r) {
        // После закрытия отверстия граница сечения — только дуга до оси симметрии.
        const double radial = std::hypot(x, std::max(0.0, end_y));
        const double angle = std::min(std::atan2(z, radial - r), std::acos(-r / tube));
        const double boundary_r = r + tube * std::cos(angle);
        const double boundary_z = tube * std::sin(angle);
        const double distance = std::hypot(radial - boundary_r, z - boundary_z);
        return float(std::hypot(radial - r, z) < tube ? -distance : distance);
    }
    // Сравниваем прямой участок осевой линии с ближайшим полукругом и его концами.
    const double straight = std::hypot(x - r, std::max(end_y, 0.0));
    const double arc = end_y >= 0.0 ? std::abs(std::hypot(x, end_y) - r)
                                    : std::hypot(x - r, end_y);
    return float(std::hypot(std::min(straight, arc), z) - tube);
}

float hex_prism_z(const float3& p, float apothem, float half_height) {
    const double x = p.x, y = p.y, a = apothem;
    double planar = std::hypot(x, y);
    if (a > 0.0) {
        // Обход шести отрезков проверяет и расстояние до вершины за продолжением грани.
        const double half_edge = a / std::sqrt(3.0);
        const double vertices[6][2] = {{2*half_edge, 0}, {half_edge, a}, {-half_edge, a},
                                       {-2*half_edge, 0}, {-half_edge, -a}, {half_edge, -a}};
        bool inside = true;
        double nearest = std::numeric_limits<double>::infinity();
        for (int i = 0; i < 6; ++i) {
            const auto& v = vertices[i];
            const auto& w = vertices[(i + 1) % 6];
            const double dx = w[0] - v[0], dy = w[1] - v[1];
            const double px = x - v[0], py = y - v[1];
            const double t = std::clamp((px * dx + py * dy) / (dx * dx + dy * dy), 0.0, 1.0);
            nearest = std::min(nearest, std::hypot(px - t * dx, py - t * dy));
            if (dx * py < dy * px) inside = false;
        }
        planar = inside ? -nearest : nearest;
    }
    const double axial = std::abs(double(p.z)) - half_height;
    if (planar <= 0.0 || axial <= 0.0) return float(std::max(planar, axial));
    return float(std::hypot(planar, axial));
}

float coin_z(const float3& p, float outer_radius, float half_height) {
    const double radius = outer_radius, height = half_height;
    const double rho = std::hypot(double(p.x), double(p.y)), z = std::abs(double(p.z));
    if (height > radius) {
        // Предельная толстая монета — шар, протянутый по отрезку оси Z.
        return float(std::hypot(rho, std::max(0.0, z - (height - radius))) - radius);
    }
    const double flat_radius = radius - height;
    if (rho <= flat_radius) return float(z - height);
    // Ближайшая точка круговой кромки лежит на луче из её центра в сечении.
    return float(std::hypot(rho - flat_radius, z) - height);
}

float stretched_cylinder_z(const float3& p, float half_length, float radius, float half_height) {
    const double end_x = std::max(0.0, double(half_length) - radius);
    const double x = std::abs(double(p.x)), y = std::abs(double(p.y));
    double side;
    if (x <= end_x) side = y - radius;
    else side = std::hypot(x - end_x, y) - radius;
    const double cap = std::abs(double(p.z)) - half_height;
    if (side > 0.0 && cap > 0.0) return float(std::hypot(side, cap));
    return float(std::max(side, cap));
}

float capsule(const float3& p, const float3& a, const float3& b, float radius) {
    float3 pa = {p.x - a.x, p.y - a.y, p.z - a.z};
    float3 ba = {b.x - a.x, b.y - a.y, b.z - a.z};

    float axis2 = ba.x*ba.x + ba.y*ba.y + ba.z*ba.z;
    if (axis2 == 0.0f) return sphere(pa, radius);
    float h = std::clamp(
        (pa.x*ba.x + pa.y*ba.y + pa.z*ba.z) / axis2,
        0.0f, 1.0f
    );

    float3 diff = {pa.x - ba.x*h, pa.y - ba.y*h, pa.z - ba.z*h};
    return std::sqrt(diff.x*diff.x + diff.y*diff.y + diff.z*diff.z) - radius;
}

float round_cone(const float3& p, const float3& a, const float3& b, float radius_a, float radius_b) {
    // Независимая проверка: минимизируем расстояние до семейства сфер, движущихся вдоль отрезка.
    const auto distance = [&](double t) {
        const double x = (double(p.x) - a.x) - t * (double(b.x) - a.x);
        const double y = (double(p.y) - a.y) - t * (double(b.y) - a.y);
        const double z = (double(p.z) - a.z) - t * (double(b.z) - a.z);
        return std::sqrt(x*x + y*y + z*z) - (radius_a + t * (double(radius_b) - radius_a));
    };
    double lo = 0.0, hi = 1.0;
    for (int i = 0; i < 48; ++i) {
        const double third = (hi - lo) / 3.0;
        if (distance(lo + third) < distance(hi - third)) hi -= third;
        else lo += third;
    }
    return float(std::min({distance(0.0), distance(1.0), distance((lo + hi) * 0.5)}));
}

float bicapsule_z(const float3& p, float radius_a, float radius_b, float span) {
    // Эталон round_cone независимо минимизирует расстояние по семейству сфер.
    return round_cone(p, {0, 0, 0}, {0, 0, span}, radius_a, radius_b);
}

float rounded_frustum_z(const float3& p, float half_height, float radius_bottom, float radius_top, float rounding) {
    const double rho = std::hypot(double(p.x), double(p.y)), z = p.z;
    const double bottom = radius_bottom, top = radius_top;
    if (half_height == 0.0f)
        return float(std::hypot(std::max(rho - std::max(bottom, top), 0.0), z));

    const double angle = std::atan2(top - bottom, 2.0 * half_height);
    const double quarter_turn = std::acos(-1.0) / 4.0;
    const double bottom_inset = std::tan(quarter_turn - angle / 2.0);
    const double top_inset = std::tan(quarter_turn + angle / 2.0);
    const double r = std::clamp(double(rounding), 0.0,
        std::min({double(half_height), bottom / bottom_inset, top / top_inset}));
    const double h = half_height - r;
    const double b = std::max(bottom - r * bottom_inset, 0.0);
    const double t = std::max(top - r * top_inset, 0.0);
    if (h == 0.0) return float(std::hypot(std::max(rho - std::max(b, t), 0.0), z) - r);

    // Эталон максимизирует расстояние до опорных плоскостей. У каждого ребра
    // есть сектор нормалей между плоским торцом и касательной к наклонной стенке.
    const double side_z = -std::sin(angle);
    double support_dist = std::max(std::abs(z) - h, (rho - b) * std::cos(angle) + (z + h) * side_z);
    const auto rim = [&](double radius, double cap_z, bool upper) {
        const double x = rho - radius, dz = z - cap_z;
        const double len = std::hypot(x, dz);
        if (x >= 0.0 && (upper ? dz >= side_z * len : dz <= side_z * len))
            support_dist = std::max(support_dist, len);
    };
    rim(b, -h, false);
    rim(t, h, true);
    return float(support_dist - r);
}

float cone_y(const float3& p, float radius, float height) {
    // Независимый скалярный эталон в double: расстояния до основания и образующей.
    const double rho = std::hypot(double(p.x), double(p.z));
    const double r = radius, h = height, y = p.y;
    const double length2 = r * r + h * h;
    if (length2 == 0) return float(std::hypot(rho, y));
    const double t = std::clamp((rho * r + (h - y) * h) / length2, 0.0, 1.0);
    const double side = std::hypot(rho - t * r, y - (1.0 - t) * h);
    const double base = std::hypot(std::max(rho - r, 0.0), y);
    const double distance = std::min(side, base);
    return float(y >= 0 && y <= h && rho * h <= (h - y) * r ? -distance : distance);
}

namespace {
double ellipse_2d_ref(double px, double py, double rx_in, double ry_in) {
    double r0 = std::max(rx_in, 1e-9), r1 = std::max(ry_in, 1e-9);
    double q0 = std::abs(px), q1 = std::abs(py);
    if (r0 < r1) {
        std::swap(r0, r1);
        std::swap(q0, q1);
    }
    if (r0 == r1) return std::hypot(q0, q1) - r0;
    const double n2 = (q0 / r0) * (q0 / r0) + (q1 / r1) * (q1 / r1);
    if (n2 < 1.0 && q1 == 0.0) {
        const double dr = r0 * r0 - r1 * r1;
        const double s0 = (r0 * q0) / dr;
        if (s0 < 1.0) {
            return -std::hypot((r1 * r1 * q0) / dr, r1 * std::sqrt(1.0 - s0 * s0));
        }
        return q0 - r0;
    }
    const bool out = n2 >= 1.0;
    double lo = out ? 0.0 : (-r1 * r1 + 1e-18 * r1 * r1);
    double hi = out ? std::hypot(r0 * q0, r1 * q1) + r0 * r0 : 0.0;
    for (int it = 0; it < 90; ++it) {
        const double mid = 0.5 * (lo + hi);
        const double x0 = (r0 * q0) / (mid + r0 * r0);
        const double x1 = (r1 * q1) / (mid + r1 * r1);
        if (x0 * x0 + x1 * x1 > 1.0) lo = mid;
        else hi = mid;
    }
    const double t = 0.5 * (lo + hi);
    const double dx = (t * q0) / (t + r0 * r0);
    const double dy = (t * q1) / (t + r1 * r1);
    return (out ? 1.0 : -1.0) * std::hypot(dx, dy);
}
} // namespace

float ellipsoid(const float3& p, const float3& radii) {
    double r0 = std::max(double(radii.x), 1e-9);
    double r1 = std::max(double(radii.y), 1e-9);
    double r2 = std::max(double(radii.z), 1e-9);
    double q0 = std::abs(double(p.x));
    double q1 = std::abs(double(p.y));
    double q2 = std::abs(double(p.z));
    if (r0 < r1) { std::swap(r0, r1); std::swap(q0, q1); }
    if (r1 < r2) { std::swap(r1, r2); std::swap(q1, q2); }
    if (r0 < r1) { std::swap(r0, r1); std::swap(q0, q1); }
    if (r0 == r2) {
        return float(std::sqrt(q0 * q0 + q1 * q1 + q2 * q2) - r0);
    }
    const double n2 = (q0 / r0) * (q0 / r0) + (q1 / r1) * (q1 / r1) + (q2 / r2) * (q2 / r2);
    const bool out = n2 >= 1.0;
    if (!out && q2 == 0.0) {
        if (r1 > r2) {
            const double d02 = r0 * r0 - r2 * r2;
            const double d12 = r1 * r1 - r2 * r2;
            const double s0 = (r0 * q0) / d02;
            const double s1 = (r1 * q1) / d12;
            const double g2 = s0 * s0 + s1 * s1;
            if (g2 < 1.0) {
                const double dx = (r2 * r2 * q0) / d02;
                const double dy = (r2 * r2 * q1) / d12;
                const double dz = r2 * std::sqrt(1.0 - g2);
                return float(-std::sqrt(dx * dx + dy * dy + dz * dz));
            }
        } else if (q1 == 0.0) {
            const double d02 = r0 * r0 - r2 * r2;
            const double s0 = (r0 * q0) / d02;
            if (s0 < 1.0) {
                return float(-std::hypot((r2 * r2 * q0) / d02, r2 * std::sqrt(1.0 - s0 * s0)));
            }
            return float(q0 - r0);
        }
    }
    double lo = out ? 0.0 : ((q2 == 0.0 && r1 > r2) ? -r2 * r2 : (-r2 * r2 + 1e-18 * r2 * r2));
    double hi = out ? std::sqrt(r0 * r0 * q0 * q0 + r1 * r1 * q1 * q1 + r2 * r2 * q2 * q2) + r0 * r0 : 0.0;
    for (int it = 0; it < 90; ++it) {
        const double mid = 0.5 * (lo + hi);
        const double x0 = (r0 * q0) / (mid + r0 * r0);
        const double x1 = (r1 * q1) / (mid + r1 * r1);
        const double x2 = (q2 > 0.0) ? ((r2 * q2) / (mid + r2 * r2)) : 0.0;
        if (x0 * x0 + x1 * x1 + x2 * x2 > 1.0) lo = mid;
        else hi = mid;
    }
    const double t = 0.5 * (lo + hi);
    const double dx = (t * q0) / (t + r0 * r0);
    const double dy = (t * q1) / (t + r1 * r1);
    const double dz = (q2 > 0.0) ? ((t * q2) / (t + r2 * r2)) : 0.0;
    return float((out ? 1.0 : -1.0) * std::sqrt(dx * dx + dy * dy + dz * dz));
}

float elliptic_cylinder_z(const float3& p, float rx, float ry, float half_height, float rounding) {
    const double rr = std::clamp(double(rounding), 0.0, std::min({double(rx), double(ry), double(half_height)}));
    const double d2 = ellipse_2d_ref(p.x, p.y, double(rx) - rr, double(ry) - rr);
    const double dz = std::abs(double(p.z)) - (double(half_height) - rr);
    return float(std::min(std::max(d2, dz), 0.0) + std::hypot(std::max(d2, 0.0), std::max(dz, 0.0)) - rr);
}

float tri_quad_prism_z(const float3& p, float bx, float tw, float tx, float hy, float hz, float rounding) {
    const double px = p.x, py = p.y;
    const double v[4][2]{{-bx, -hy}, {bx, -hy}, {double(tx) + tw, hy}, {double(tx) - tw, hy}};
    double min_d2 = std::numeric_limits<double>::max();
    bool inside = true;
    for (int i = 0; i < 4; ++i) {
        const double ax = v[i][0], ay = v[i][1];
        const double ex = v[(i + 1) & 3][0] - ax, ey = v[(i + 1) & 3][1] - ay;
        const double pax = px - ax, pay = py - ay;
        const double ee = ex * ex + ey * ey;
        if (ee <= 1e-24) {
            min_d2 = std::min(min_d2, pax * pax + pay * pay);
            continue;
        }
        const double h = std::clamp((pax * ex + pay * ey) / ee, 0.0, 1.0);
        const double rx = pax - ex * h, ry = pay - ey * h;
        min_d2 = std::min(min_d2, rx * rx + ry * ry);
        if (pax * ey - pay * ex > 0.0) inside = false;
    }
    const double sd2 = (inside ? -1.0 : 1.0) * std::sqrt(min_d2);
    const double dz = std::abs(double(p.z)) - hz;
    const double r = std::max(double(rounding), 0.0);
    return float(std::min(std::max(sd2, dz), 0.0) + std::hypot(std::max(sd2, 0.0), std::max(dz, 0.0)) - r);
}

namespace {
double seg2d_dist2_ref(double px, double py, double ax, double ay, double bx, double by, bool& out_right) {
    const double ex = bx - ax, ey = by - ay;
    const double pax = px - ax, pay = py - ay;
    const double ee = ex * ex + ey * ey;
    if (ee <= 1e-24) {
        out_right = false;
        return pax * pax + pay * pay;
    }
    const double h = std::clamp((pax * ex + pay * ey) / ee, 0.0, 1.0);
    const double rx = pax - ex * h, ry = pay - ey * h;
    out_right = (pax * ey - pay * ex > 0.0);
    return rx * rx + ry * ry;
}

double rhombus_2d_quarter_ref(double px, double py, double rx_in, double ry_in) {
    const double rx = std::max(rx_in, 1e-9);
    const double ry = std::max(ry_in, 1e-9);
    const double qx = std::abs(px), qy = std::abs(py);
    const double ex = -rx, ey = ry;
    const double ee = ex * ex + ey * ey;
    const double pax = qx - rx;
    const double h = (ee > 1e-24) ? std::clamp((pax * ex + qy * ey) / ee, 0.0, 1.0) : 0.0;
    const double dx = pax - ex * h, dy = qy - ey * h;
    const double sgn = (ry * qx + rx * qy >= rx * ry) ? 1.0 : -1.0;
    return sgn * std::hypot(dx, dy);
}

double tube_rho_ref(double q0, double q1, double r_nom, unsigned sec_kind, double aspect) {
    if (sec_kind == 0u) return std::hypot(q0, q1);
    const double a = std::clamp(aspect, 0.1, 10.0);
    const double rn = std::max(r_nom, 1e-6);
    if (sec_kind == 1u) return rn + ellipse_2d_ref(q0, q1, rn, rn * a);
    return rn + rhombus_2d_quarter_ref(q0, q1, rn, rn * a);
}

double tube_profile_wall_ref(double u, double dn, double half_p, double amp, unsigned style, double duty) {
    double U[7]{};
    double Y[7]{};
    if (style == 1u) {
        const double c = duty * half_p;
        const double sw = std::min(c, half_p - c);
        const double ua = std::max(0.0, c - 0.85 * sw);
        const double ub = std::min(half_p, c + 0.85 * sw);
        U[0] = 0.0;                   Y[0] = 0.0;
        U[1] = ua;                    Y[1] = 0.0;
        U[2] = ua + 0.25 * (ub - ua); Y[2] = -0.1464466 * amp;
        U[3] = 0.5 * (ua + ub);       Y[3] = -0.5 * amp;
        U[4] = ua + 0.75 * (ub - ua); Y[4] = -0.8535534 * amp;
        U[5] = ub;                    Y[5] = -amp;
        U[6] = half_p;                Y[6] = -amp;
    } else if (style == 3u) {
        const double wf = std::clamp(0.28 * duty * half_p, 0.02 * half_p, 0.45 * half_p);
        const double sw = std::min(0.04 * half_p, 0.15 * amp);
        const double u2 = std::min(0.96 * half_p, wf + sw);
        U[0] = 0.0;    Y[0] = 0.0;
        U[1] = wf;     Y[1] = 0.0;
        U[2] = 0.5 * (wf + u2); Y[2] = -0.5 * amp;
        U[3] = u2;     Y[3] = -amp;
        U[4] = half_p; Y[4] = -amp;
        U[5] = half_p; Y[5] = -amp;
        U[6] = half_p; Y[6] = -amp;
    } else {
        const double c = duty * half_p;
        const double sw = std::min(0.20 * half_p, 0.55 * amp);
        const double u1 = std::max(0.02 * half_p, c - sw);
        const double u2 = std::min(0.98 * half_p, c + sw);
        U[0] = 0.0;    Y[0] = 0.0;
        U[1] = u1;     Y[1] = 0.0;
        U[2] = 0.5 * (u1 + u2); Y[2] = -0.5 * amp;
        U[3] = u2;     Y[3] = -amp;
        U[4] = half_p; Y[4] = -amp;
        U[5] = half_p; Y[5] = -amp;
        U[6] = half_p; Y[6] = -amp;
    }
    double min_d2 = std::numeric_limits<double>::max();
    const double uc = std::clamp(u, 0.0, half_p);
    double y_prof = 0.0;
    for (int i = 0; i < 6; ++i) {
        bool dummy = false;
        min_d2 = std::min(min_d2, seg2d_dist2_ref(u, dn, U[i], Y[i], U[i + 1], Y[i + 1], dummy));
        if (uc >= U[i] && uc <= U[i + 1]) {
            const double span = U[i + 1] - U[i];
            const double frac = (span > 1e-9) ? ((uc - U[i]) / span) : 0.0;
            y_prof = Y[i] + (Y[i + 1] - Y[i]) * frac;
        }
    }
    return ((dn >= y_prof) ? 1.0 : -1.0) * std::sqrt(std::max(min_d2, 0.0));
}
} // namespace

float rhombus_z(const float3& p, float rx_in, float hy_in, float hz_in, float y_mid_in, float rounding) {
    const double rx = std::max(double(rx_in), 1e-9);
    const double hy = std::max(double(hy_in), 1e-9);
    const double hz = std::max(double(hz_in), 1e-9);
    const double ym = std::clamp(double(y_mid_in), -0.95 * hy, 0.95 * hy);
    const double L0 = std::hypot(rx, hy + ym);
    const double L1 = std::hypot(rx, hy - ym);
    const double denom = std::max(L0 + L1, 1e-9);
    const double r2d_max = (2.0 * hy * rx) / denom;
    const double r = std::clamp(double(rounding), 0.0, std::min(r2d_max, hz));

    const double qx = std::abs(double(p.x));
    const double py = double(p.y);
    const double x_mid = std::max(rx - r * denom / (2.0 * hy), 0.0);
    const double y_mid_s = (ym / rx) * x_mid + r * (L0 - L1) / (2.0 * rx);
    const double y_bot = -hy + r * (L0 / rx);
    const double y_top =  hy - r * (L1 / rx);

    double sd2 = 0.0;
    if (x_mid <= 1e-6 || y_top <= y_bot + 1e-7) {
        sd2 = std::hypot(qx, py - y_mid_s);
    } else {
        bool out0 = false, out1 = false;
        const double d0 = seg2d_dist2_ref(qx, py, 0.0, y_bot, x_mid, y_mid_s, out0);
        const double d1 = seg2d_dist2_ref(qx, py, x_mid, y_mid_s, 0.0, y_top, out1);
        const bool outside = out0 || out1;
        sd2 = (outside ? 1.0 : -1.0) * std::sqrt(std::max(std::min(d0, d1), 0.0));
    }
    const double dz = std::abs(double(p.z)) - (hz - r);
    return float(std::min(std::max(sd2, dz), 0.0) + std::hypot(std::max(sd2, 0.0), std::max(dz, 0.0)) - r);
}

float tube_seg(const float3& p, float half_len_in, float r0_in, float r1_in, float aspect,
               float rib_period, float rib_amp, float s_start, float packed_flags) {
    const double half_len = std::max(double(half_len_in), 0.0);
    const double r0 = std::max(double(r0_in), 1e-7);
    const double r1 = std::max(double(r1_in), 1e-7);
    const unsigned flags = static_cast<unsigned>(std::floor(std::max(double(packed_flags), 0.0) + 1e-6));
    const unsigned rib_style = flags & 3u;
    const unsigned sec_kind = (flags >> 2) & 3u;
    const unsigned cap_s = (flags >> 4) & 3u;
    const unsigned cap_e = (flags >> 6) & 3u;
    int dq = int((flags >> 8) & 15u);
    if (dq < 2) dq = 8;
    if (dq > 14) dq = 14;
    const double duty = double(dq) / 16.0;

    const double r_nom = 0.5 * (r0 + r1);
    const double rho = tube_rho_ref(double(p.x), double(p.y), r_nom, sec_kind, double(aspect));
    const double z = double(p.z);

    if (rib_style == 0u || rib_period <= 1e-4f || rib_amp <= 1e-4f) {
        if (cap_s != 1u && cap_e != 1u) {
            const double span = 2.0 * half_len;
            const double dr = r1 - r0;
            if (span <= std::abs(dr)) {
                return float((r0 >= r1) ? (std::hypot(rho, z + half_len) - r0) : (std::hypot(rho, z - half_len) - r1));
            }
            const double along = z + half_len;
            const double slope = dr / span;
            const double cosine = std::sqrt(((span - std::abs(dr)) / span) * (1.0 + std::abs(slope)));
            const double proj = along * cosine + rho * slope;
            if (proj <= 0.0) return float(std::hypot(rho, along) - r0);
            if (proj >= span * cosine) return float(std::hypot(rho, z - half_len) - r1);
            return float(rho * cosine - along * slope - r0);
        }
        double d_flat = 0.0;
        if (half_len <= 1e-6) {
            d_flat = std::hypot(std::max(rho - std::max(r0, r1), 0.0), z);
        } else {
            const double ox = rho - r0, oz = z + half_len;
            const double sx = r1 - r0, sz = 2.0 * half_len;
            const double ee = sx * sx + sz * sz;
            const double along_t = std::clamp((ox * sx + oz * sz) / ee, 0.0, 1.0);
            const double side_dist = std::hypot(ox - along_t * sx, oz - along_t * sz);
            const double bot_dist = std::hypot(std::max(rho - r0, 0.0), z + half_len);
            const double top_dist = std::hypot(std::max(rho - r1, 0.0), z - half_len);
            const double dist = std::min({side_dist, bot_dist, top_dist});
            const bool inside = std::abs(z) <= half_len && (ox * sz <= oz * sx);
            d_flat = inside ? -dist : dist;
        }
        if (cap_s != 1u) {
            double d_c0 = std::hypot(rho, z + half_len) - r0;
            if (cap_e == 1u) d_c0 = std::max(d_c0, z - half_len);
            d_flat = std::min(d_flat, d_c0);
        }
        if (cap_e != 1u) {
            double d_c1 = std::hypot(rho, z - half_len) - r1;
            if (cap_s == 1u) d_c1 = std::max(d_c1, -half_len - z);
            d_flat = std::min(d_flat, d_c1);
        }
        return float(d_flat);
    }

    if (half_len <= 1e-5) {
        return float(std::hypot(std::max(rho - r_nom, 0.0), z));
    }
    const double r_min = std::min(r0, r1);
    const double A_eff = std::min(double(rib_amp), 0.88 * r_min);
    const double dx_c = r1 - r0, dz_c = 2.0 * half_len;
    const double L_s = std::hypot(dx_c, dz_c);
    const double tx = dx_c / L_s, tz = dz_c / L_s;
    const double nx = tz, nz = -tx;
    const double ox = rho - r0, oz = z + half_len;
    const double s_along = ox * tx + oz * tz;
    const double dn = ox * nx + oz * nz;
    const double s_glob = double(s_start) + s_along;
    const double P = double(rib_period);
    const double u = std::abs(s_glob - P * std::floor(s_glob / P + 0.5));
    const double d_wall = tube_profile_wall_ref(u, dn, 0.5 * P, A_eff, rib_style, duty);
    const double z_slab = std::max(-half_len - z, z - half_len);
    double d_body = std::max(d_wall, z_slab);

    if (cap_s != 1u) {
        const double rc0 = (cap_s == 2u) ? std::max(0.05 * r0, r0 - A_eff) : r0;
        double d_c0 = std::hypot(rho, z + half_len) - rc0;
        if (cap_e == 1u) d_c0 = std::max(d_c0, z - half_len);
        d_body = std::min(d_body, d_c0);
    }
    if (cap_e != 1u) {
        const double rc1 = (cap_e == 2u) ? std::max(0.05 * r1, r1 - A_eff) : r1;
        double d_c1 = std::hypot(rho, z - half_len) - rc1;
        if (cap_s == 1u) d_c1 = std::max(d_c1, -half_len - z);
        d_body = std::min(d_body, d_c1);
    }
    return float(d_body);
}

float tube_arc(const float3& p, float bend_r_in, float half_angle_in, float r0_in, float r1_in,
               float aspect, float rib_period, float rib_amp, float flags_phase) {
    const double R = std::max(double(bend_r_in), 1e-6);
    const double theta_h = std::clamp(double(half_angle_in), 1e-4, 1.5707963267948966);
    const double r0 = std::max(double(r0_in), 1e-7);
    const double r1 = std::max(double(r1_in), 1e-7);
    const double fp = std::max(double(flags_phase), 0.0);
    const double base_d = std::floor(fp + 1e-6);
    const unsigned flags = static_cast<unsigned>(base_d);
    const double phase_frac = std::clamp(fp - base_d, 0.0, 1.0);
    const unsigned rib_style = flags & 3u;
    const unsigned sec_kind = (flags >> 2) & 3u;
    const unsigned cap_s = (flags >> 4) & 3u;
    const unsigned cap_e = (flags >> 6) & 3u;
    int dq = int((flags >> 8) & 15u);
    if (dq < 2) dq = 8;
    if (dq > 14) dq = 14;
    const double duty = double(dq) / 16.0;

    const double st = std::sin(theta_h), ct = std::cos(theta_h);
    const double px = double(p.x), py = double(p.y), pz = double(p.z);
    const double r_xz = std::hypot(px, pz);
    const double r_nom = 0.5 * (r0 + r1);
    const double r_max = std::max(r0, r1);
    const double r_min = std::min(r0, r1);

    const double d_cap0 = -px * st - pz * ct;
    const double d_cap1 = -px * st + pz * ct;
    const double qr0 = (px * ct - pz * st) - R;
    const double qr1 = (px * ct + pz * st) - R;
    const bool in_wedge = (d_cap0 <= 0.0 && d_cap1 <= 0.0);
    const bool start_side = (pz <= 0.0);
    const double dc_near = start_side ? d_cap0 : d_cap1;
    const double qr_near = start_side ? qr0 : qr1;
    const double qr_eval = in_wedge ? (r_xz - R) : qr_near;
    const double rho = tube_rho_ref(qr_eval, py, r_nom, sec_kind, double(aspect));

    double d_env_flat = 0.0;
    if (in_wedge) {
        const double d_tor = rho - r_max;
        d_env_flat = (d_tor < 0.0) ? std::max(d_tor, std::max(d_cap0, d_cap1)) : d_tor;
    } else {
        d_env_flat = std::hypot(std::max(rho - r_max, 0.0), dc_near);
    }

    const bool has_rib = (rib_style != 0u && rib_period > 1e-4f && rib_amp > 1e-4f);
    const bool has_taper = std::abs(r1 - r0) > 1e-5;
    if (!has_rib && !has_taper) {
        if (cap_s == 1u && cap_e == 1u) return float(d_env_flat);
        double d_out = in_wedge ? (rho - r_max) : std::hypot(std::max(rho - r_max, 0.0), dc_near);
        if (in_wedge && d_out < 0.0) {
            if (cap_s == 1u) d_out = std::max(d_out, d_cap0);
            if (cap_e == 1u) d_out = std::max(d_out, d_cap1);
        }
        const double rho0_e = (sec_kind == 0u) ? std::hypot(qr0, py) : (in_wedge ? std::hypot(qr0, py) : rho);
        const double rho1_e = (sec_kind == 0u) ? std::hypot(qr1, py) : (in_wedge ? std::hypot(qr1, py) : rho);
        if (cap_s != 1u) {
            double d_c0 = std::hypot(rho0_e, d_cap0) - r0;
            if (cap_e == 1u) d_c0 = std::max(d_c0, d_cap1);
            d_out = std::min(d_out, d_c0);
        }
        if (cap_e != 1u) {
            double d_c1 = std::hypot(rho1_e, d_cap1) - r1;
            if (cap_s == 1u) d_c1 = std::max(d_c1, d_cap0);
            d_out = std::min(d_out, d_c1);
        }
        return float(d_out);
    }

    const double L_arc = 2.0 * R * theta_h;
    const double theta = (r_xz > 1e-12) ? std::atan2(pz, px) : 0.0;
    const double delta_r = r1 - r0;
    const double L_s = std::hypot(delta_r, L_arc);
    const double tx = delta_r / L_s, tz = L_arc / L_s;
    const double nx = tz, nz = -tx;
    const double ox = rho - r0, oz = R * (theta + theta_h);
    const double s_u = ox * tx + oz * tz;
    const double dn = ox * nx + oz * nz;

    double d_wall = dn;
    double A_eff = 0.0;
    if (has_rib) {
        A_eff = std::min(double(rib_amp), 0.88 * r_min);
        const double r_fade = std::max(0.15 * R, 0.6 * std::max(R - r_max, 0.0));
        const double w_xz = (r_xz >= r_fade) ? 1.0 : std::clamp(r_xz / std::max(r_fade, 1e-7), 0.0, 1.0);
        const double w_smooth = w_xz * w_xz * (3.0 - 2.0 * w_xz);
        const double A_loc = A_eff * w_smooth;
        if (A_loc > 1e-5) {
            const double P = double(rib_period);
            const double s_glob = phase_frac * P + s_u;
            const double u = std::abs(s_glob - P * std::floor(s_glob / P + 0.5));
            d_wall = tube_profile_wall_ref(u, dn, 0.5 * P, A_loc, rib_style, duty);
        }
    }

    const double r_safe = std::max(0.30 * R, R - 1.15 * r_max);
    const double c_lip = std::clamp(r_safe / R, 0.30, 1.0);
    double d_trunk = std::max(d_env_flat, c_lip * d_wall);

    const double rho0_e = (sec_kind == 0u) ? std::hypot(qr0, py) : (in_wedge ? std::hypot(qr0, py) : rho);
    const double rho1_e = (sec_kind == 0u) ? std::hypot(qr1, py) : (in_wedge ? std::hypot(qr1, py) : rho);
    if (cap_s != 1u) {
        const double rc0 = (cap_s == 2u && has_rib) ? std::max(0.05 * r0, r0 - A_eff) : r0;
        double d_c0 = std::hypot(rho0_e, d_cap0) - rc0;
        if (cap_e == 1u) d_c0 = std::max(d_c0, d_cap1);
        d_trunk = std::min(d_trunk, d_c0);
    }
    if (cap_e != 1u) {
        const double rc1 = (cap_e == 2u && has_rib) ? std::max(0.05 * r1, r1 - A_eff) : r1;
        double d_c1 = std::hypot(rho1_e, d_cap1) - rc1;
        if (cap_s == 1u) d_c1 = std::max(d_c1, d_cap0);
        d_trunk = std::min(d_trunk, d_c1);
    }
    return float(d_trunk);
}

namespace {
double star_poly_2d_ref(double px, double py, double R_in, double n_in, double star_in) {
    const double R = std::max(R_in, 0.0);
    if (R <= 1e-12) return std::hypot(px, py);
    const double n = std::clamp(std::floor(n_in + 0.5), 3.0, 64.0);
    const double s = std::clamp(star_in, 0.0, 0.92);
    constexpr double kPi = 3.14159265358979323846;
    const double an = kPi / n;
    const double bn = 2.0 * an;
    const double ca = std::cos(an);
    const double sa = std::sin(an);
    const double r_mid = R * ca * (1.0 - s);

    const double r_xy = std::hypot(px, py);
    double qx = 0.0, qy = 0.0;
    if (r_xy > 1e-12) {
        const double ang = std::atan2(std::abs(px), py);
        const double m = ang - bn * std::floor(ang / bn + 0.5);
        const double th = std::abs(m);
        qx = r_xy * std::sin(th);
        qy = r_xy * std::cos(th);
    }
    const double bx = r_mid * sa;
    const double by = r_mid * ca;
    const double ex = bx, ey = by - R;
    const double d0x = qx, d0y = qy - R;
    const double ee = ex * ex + ey * ey;
    const double h = (ee > 1e-24) ? std::clamp((d0x * ex + d0y * ey) / ee, 0.0, 1.0) : 0.0;
    const double rx = d0x - ex * h, ry = d0y - ey * h;
    const double dist = std::hypot(rx, ry);
    const double sgn = (d0x * ey - d0y * ex > 0.0) ? -1.0 : 1.0;
    return sgn * dist;
}

double chamfer_rect_2d_ref(double px, double py, double hx_in, double hy_in, double ch_in, double r2d_in) {
    const double hx = std::max(hx_in, 0.0);
    const double hy = std::max(hy_in, 0.0);
    const double r2d = std::clamp(r2d_in, 0.0, std::min(hx, hy));
    const double ax = std::max(hx - r2d, 0.0);
    const double ay = std::max(hy - r2d, 0.0);
    const double c = std::clamp(ch_in, 0.0, std::min(ax, ay));
    const double dx = std::abs(px) - ax;
    const double dy = std::abs(py) - ay;
    if (c <= 1e-9) {
        return std::min(std::max(dx, dy), 0.0) + std::hypot(std::max(dx, 0.0), std::max(dy, 0.0)) - r2d;
    }
    const double u = std::max(dx, dy);
    const double v = std::min(dx, dy);
    constexpr double kInvSqrt2 = 0.7071067811865475244;
    double d_in = 0.0;
    if (u - v < c) {
        const double diag = (u + v + c) * kInvSqrt2;
        d_in = (u + v + c >= 0.0) ? diag : std::max(u, diag);
    } else if (v <= -c) {
        d_in = u;
    } else {
        d_in = std::hypot(u, v + c);
    }
    return d_in - r2d;
}

double tri_quad_2d_ref(double px, double py, double bx, double tw, double tx, double hy) {
    const double v[4][2]{{-bx, -hy}, {bx, -hy}, {tx + tw, hy}, {tx - tw, hy}};
    double min_d2 = std::numeric_limits<double>::max();
    bool inside = true;
    for (int i = 0; i < 4; ++i) {
        const double ax = v[i][0], ay = v[i][1];
        const double ex = v[(i + 1) & 3][0] - ax, ey = v[(i + 1) & 3][1] - ay;
        const double pax = px - ax, pay = py - ay;
        const double ee = ex * ex + ey * ey;
        if (ee <= 1e-24) {
            min_d2 = std::min(min_d2, pax * pax + pay * pay);
            continue;
        }
        const double h = std::clamp((pax * ex + pay * ey) / ee, 0.0, 1.0);
        const double rx = pax - ex * h, ry = pay - ey * h;
        min_d2 = std::min(min_d2, rx * rx + ry * ry);
        if (pax * ey - pay * ex > 0.0) inside = false;
    }
    return (inside ? -1.0 : 1.0) * std::sqrt(min_d2);
}

double rhombus_kite_2d_ref(double px, double py, double rx, double hy, double ym, double r) {
    const double L0 = std::hypot(rx, hy + ym);
    const double L1 = std::hypot(rx, hy - ym);
    const double denom = std::max(L0 + L1, 1e-12);
    const double qx = std::abs(px);
    const double x_mid = std::max(rx - r * denom / (2.0 * hy), 0.0);
    const double y_mid_in_s = (ym / rx) * x_mid + r * (L0 - L1) / (2.0 * rx);
    const double y_bot = -hy + r * (L0 / rx);
    const double y_top =  hy - r * (L1 / rx);
    if (x_mid <= 1e-9 || y_top <= y_bot + 1e-9) {
        return std::hypot(qx, py - y_mid_in_s);
    }
    bool o0 = false, o1 = false;
    const double d0 = seg2d_dist2_ref(qx, py, 0.0, y_bot, x_mid, y_mid_in_s, o0);
    const double d1 = seg2d_dist2_ref(qx, py, x_mid, y_mid_in_s, 0.0, y_top, o1);
    return ((o0 || o1) ? 1.0 : -1.0) * std::sqrt(std::min(d0, d1));
}
} // namespace

float polygon_prism_z(const float3& p, float r_bot_in, float r_top_in, float depth_or_major,
                      float n_sides, float star_pct, float rounding, float mode_in) {
    const int mode = static_cast<int>(std::floor(std::clamp(double(mode_in), 0.0, 2.0) + 0.5));
    const bool is_extrude = (mode == 0);
    const double r_a = std::max(double(r_bot_in), 0.0);
    const double r_b = is_extrude ? std::max(double(r_top_in), 0.0) : r_a;
    const double hz = std::max(0.5 * double(depth_or_major), 1e-5);
    const double dr_raw = r_b - r_a;
    const double full_h = 2.0 * hz;
    const double steep = (is_extrude && full_h > 1e-5) ? ((std::hypot(full_h, dr_raw) + std::abs(dr_raw)) / full_h) : 1.0;
    const double bot_f = (dr_raw >= 0.0) ? (1.0 / std::max(steep, 1.0)) : steep;
    const double top_f = (dr_raw >= 0.0) ? steep : (1.0 / std::max(steep, 1.0));
    const double max_rr_r = std::max(r_a / std::max(bot_f, 1e-4), r_b / std::max(top_f, 1e-4));
    const double rr = is_extrude ? std::clamp(double(rounding), 0.0, std::min(max_rr_r, hz))
                                 : std::clamp(double(rounding), 0.0, r_a);
    const double ra_in = std::max(r_a - rr * bot_f, 0.0);
    const double rb_in = std::max(r_b - rr * top_f, 0.0);
    const double h_in = std::max(hz - rr, 0.0);
    const double dr = rb_in - ra_in;
    const double span = 2.0 * h_in;
    const double slope = (is_extrude && span > 1e-5) ? (std::abs(dr) / span) : 0.0;
    const double cos_a = 1.0 / std::sqrt(1.0 + slope * slope);

    const double z_cl = std::clamp(double(p.z), -h_in, h_in);
    const double u_z = (span > 1e-5) ? std::clamp((z_cl + h_in) / span, 0.0, 1.0) : 0.0;
    const double r_eval = is_extrude ? (ra_in + dr * u_z) : ra_in;
    const double q2x = is_extrude ? double(p.x) : (std::hypot(double(p.x), double(p.y)) - std::max(double(depth_or_major), 0.0));
    const double q2y = is_extrude ? double(p.y) : double(p.z);
    const double d2 = cos_a * star_poly_2d_ref(q2x, q2y, r_eval, n_sides, star_pct);
    if (!is_extrude) return float(d2 - rr);
    const double dz = std::abs(double(p.z)) - h_in;
    return float(std::min(std::max(d2, dz), 0.0) + std::hypot(std::max(d2, 0.0), std::max(dz, 0.0)) - rr);
}

float profile_sweep_z(const float3& p, float p0, float p1, float p2, float p3,
                      float p4, float p5, float p6, float p7) {
    const unsigned flags = static_cast<unsigned>(std::floor(std::max(double(p7), 0.0) + 0.5));
    const unsigned sweep_mode = flags & 3u;
    const unsigned subkind = (flags >> 2) & 3u;
    const bool is_extrude = (sweep_mode == 0u);
    const double R_maj = (subkind == 1u) ? std::max(double(p4), 0.0) : std::max(double(p2), 0.0);
    const double q2x = is_extrude ? double(p.x) : (std::hypot(double(p.x), double(p.y)) - R_maj);
    const double q2y = is_extrude ? double(p.y) : double(p.z);
    const double hz = is_extrude ? std::max((subkind == 1u) ? double(p4) : double(p2), 1e-5) : 1.0;

    double rr3 = 0.0;
    if (subkind == 0u) {
        const double lim = is_extrude ? std::min({double(p0), double(p1), hz}) : std::min(double(p0), double(p1));
        rr3 = std::clamp(double(p4), 0.0, std::max(lim, 0.0));
    } else if (subkind == 1u) {
        rr3 = std::max(double(p5), 0.0);
    } else {
        const double hx_r = std::max(double(p0), 1e-6);
        const double hy_r = std::max(double(p1), 1e-6);
        const double ym_r = std::clamp(double(p3), -0.95 * hy_r, 0.95 * hy_r);
        const double L0 = std::hypot(hx_r, hy_r + ym_r);
        const double L1 = std::hypot(hx_r, hy_r - ym_r);
        const double r2d_max = (2.0 * hy_r * hx_r) / std::max(L0 + L1, 1e-6);
        rr3 = std::clamp(double(p4), 0.0, std::min(r2d_max, is_extrude ? hz : r2d_max));
    }
    const double cone = std::clamp((subkind == 1u) ? double(p6) : double(p5), 0.0, 1.0);
    const double h_in = (subkind == 1u) ? hz : std::max(hz - rr3, 0.0);
    const double span = 2.0 * h_in;
    const double z_cl = std::clamp(double(p.z), -h_in, h_in);
    const double u_z = (is_extrude && cone > 1e-4 && span > 1e-5) ? std::clamp((z_cl + h_in) / span, 0.0, 1.0) : 0.0;

    double d2 = 0.0, cos_a = 1.0;
    if (subkind == 0u) {
        const double full_h = 2.0 * hz;
        const double r_b_max = std::max(double(p0), double(p1));
        const double dr_x = -double(p0) * cone;
        const double dr_y = -double(p1) * cone;
        const double steep_x = (is_extrude && full_h > 1e-5) ? ((std::hypot(full_h, dr_x) + std::abs(dr_x)) / full_h) : 1.0;
        const double steep_y = (is_extrude && full_h > 1e-5) ? ((std::hypot(full_h, dr_y) + std::abs(dr_y)) / full_h) : 1.0;
        const double hx_a = std::max(double(p0) - rr3 * steep_x, 0.0);
        const double hy_a = std::max(double(p1) - rr3 * steep_y, 0.0);
        const double hx_b = std::max(double(p0) * (1.0 - cone) - rr3 / std::max(steep_x, 1.0), 0.0);
        const double hy_b = std::max(double(p1) * (1.0 - cone) - rr3 / std::max(steep_y, 1.0), 0.0);
        const double hx_z = hx_a + (hx_b - hx_a) * u_z;
        const double hy_z = hy_a + (hy_b - hy_a) * u_z;
        const double frac = (r_b_max > 1e-5) ? std::clamp(1.0 - cone * u_z, 0.0, 1.0) : 1.0;
        const double ch_z = std::clamp(double(p3) * frac, 0.0, std::min(hx_z, hy_z));
        const double r2_z = std::clamp(double(p6) * frac, 0.0, std::min(hx_z, hy_z));
        if (is_extrude && cone > 1e-4 && span > 1e-5) {
            const double slope = std::hypot(hx_b - hx_a, hy_b - hy_a) / span;
            cos_a = 1.0 / std::sqrt(1.0 + slope * slope);
        }
        d2 = cos_a * chamfer_rect_2d_ref(q2x, q2y, hx_z, hy_z, ch_z, r2_z);
    } else if (subkind == 1u) {
        const double sz = std::max(1.0 - cone * u_z, 0.0);
        d2 = (sz <= 1e-5) ? std::hypot(q2x, q2y) : tri_quad_2d_ref(q2x, q2y, double(p0) * sz, double(p1) * sz, double(p2) * sz, double(p3) * sz);
        if (is_extrude && cone > 1e-4 && span > 1e-5) {
            const double max_w = std::max(double(p0), std::abs(double(p2)) + double(p1));
            const double slope = (std::hypot(max_w, double(p3)) * cone) / span;
            cos_a = 1.0 / std::sqrt(1.0 + slope * slope);
        }
        d2 = cos_a * d2;
    } else {
        const double rx_a = std::max(double(p0), 1e-5);
        const double hy_a = std::max(double(p1), 1e-5);
        const double ym_a = std::clamp(double(p3), -0.95 * hy_a, 0.95 * hy_a);
        const double sz = 1.0 - cone * u_z;
        if (is_extrude && cone > 1e-4 && span > 1e-5) {
            const double slope = (std::hypot(rx_a, hy_a) * cone) / span;
            cos_a = 1.0 / std::sqrt(1.0 + slope * slope);
        }
        const double r_need = rr3 / std::max(cos_a, 0.1);
        if (sz * rx_a <= 1e-5 || sz * hy_a <= 1e-5) {
            d2 = cos_a * std::hypot(q2x, q2y) + (rr3 - r_need) * cos_a;
        } else {
            const double r_loc = std::min(r_need, sz * rr3);
            d2 = cos_a * (rhombus_kite_2d_ref(q2x, q2y, rx_a * sz, hy_a * sz, ym_a * sz, r_loc) + (r_need - r_loc));
        }
    }
    if (!is_extrude) return float(d2 - rr3);
    const double dz = std::abs(double(p.z)) - h_in;
    return float(std::min(std::max(d2, dz), 0.0) + std::hypot(std::max(d2, 0.0), std::max(dz, 0.0)) - rr3);
}

static double gear_seg_dist_2d_ref(double px, double py, double ax, double ay, double bx, double by) {
    const double dx = bx - ax;
    const double dy = by - ay;
    const double dd = std::max(dx * dx + dy * dy, 1e-12);
    const double t = std::clamp(((px - ax) * dx + (py - ay) * dy) / dd, 0.0, 1.0);
    return std::hypot(px - (ax + t * dx), py - (ay + t * dy));
}

static double gear_box_2d_ref(double px, double py, double hx, double hy) {
    const double qx = std::abs(px) - hx;
    const double qy = std::abs(py) - hy;
    return std::hypot(std::max(qx, 0.0), std::max(qy, 0.0)) + std::min(std::max(qx, qy), 0.0);
}

float gear_z(const float3& p, float v0, float v1, float v2, float v3,
             float v4, float v5, float v6, float v7) {
    constexpr double pi = 3.14159265358979323846;
    const unsigned bits = static_cast<unsigned>(std::floor(std::max(double(v7), 0.0) + 0.5));
    const unsigned N = std::clamp(bits & 127u, 4u, 96u);
    const unsigned kind = (bits >> 7u) & 3u;
    const unsigned profile = (bits >> 9u) & 1u;
    const unsigned tr_q = (bits >> 10u) & 63u;
    const unsigned ar_q = (bits >> 16u) & 63u;

    const double add_ratio = (ar_q == 0u) ? (1.0 / 2.25) : (0.15 + 0.70 * double(ar_q) / 63.0);
    const double p0 = std::max(double(v0), 0.05);
    const double hz = 0.5 * std::max(double(v1), 0.02);
    const double H = std::max(double(v2), 0.02);
    const double pa = std::clamp(double(v3), 0.05, 0.70);
    const double cos_pa = std::max(std::cos(pa), 1e-4);
    const double tan_pa = std::sin(pa) / cos_pa;
    const double helix_k = double(v5);
    const double aux_r = std::max(double(v6), 0.0);
    const double add_h = H * add_ratio;
    const double ded_h = H - add_h;
    const double tr_norm = double(tr_q) / 63.0;
    const double px = double(p.x), py = double(p.y), pz = double(p.z);

    if (kind == 2u) {
        const double P = p0;
        const double half_len = 0.5 * double(N) * P;
        const double back_h = std::max(aux_r, 0.1 * P);
        const double y_top = add_h;
        const double y_bot = -ded_h;
        const double y_back = -ded_h - back_h;
        const double w_p = 0.245 * P;
        const double bev = std::clamp(double(v4), 0.0, std::min(0.45 * hz, 0.30 * std::min(w_p, std::min(H, back_h))));
        const double hz_in = std::max(hz - bev, 0.0);
        const double z_tw = std::clamp(pz, -hz_in, hz_in);
        const double px_s = px - helix_k * z_tw;
        const double cos_beta = 1.0 / std::sqrt(1.0 + helix_k * helix_k);

        const double w_t_off = std::clamp(w_p - add_h * tan_pa, 0.02 * P, 0.45 * P);
        const double w_r_off = std::clamp(w_p + ded_h * tan_pa, w_t_off + 1e-4, 0.485 * P);
        const double r_tr = tr_norm * 0.28 * std::min(H, w_t_off);
        const double ax_tip = std::max(w_t_off - r_tr, 0.005 * P);
        const double ax_root = std::clamp(w_r_off - r_tr, ax_tip + 1e-4, 0.49 * P);
        const double ay_tip = y_top - r_tr;
        const double ay_root = y_bot - r_tr;

        const double u = px_s - P * std::floor(px_s / P + 0.5);
        const double ax = std::abs(u);
        const double d_tip = (ax <= ax_tip) ? std::abs(py - ay_tip) : std::hypot(ax - ax_tip, py - ay_tip);
        const double d_root = (ax >= ax_root) ? std::abs(py - ay_root) : std::hypot(ax - ax_root, py - ay_root);
        const double d_flank = gear_seg_dist_2d_ref(ax, py, ax_tip, ay_tip, ax_root, ay_root);
        const double d_min = std::min(d_flank, std::min(d_tip, d_root));

        bool inside = false;
        if (py <= ay_root) {
            inside = true;
        } else if (py < ay_tip) {
            const double t_y = (py - ay_tip) / std::min(ay_root - ay_tip, -1e-6);
            const double w_at = ax_tip + (ax_root - ax_tip) * t_y;
            inside = (ax <= w_at);
        }
        const double d_tooth_2d = (inside ? -d_min : d_min) - r_tr;
        const double y_mid = 0.5 * (y_top + y_back);
        const double hy_box = 0.5 * (y_top - y_back);
        const double d_box_in = gear_box_2d_ref(px, py - y_mid, std::max(half_len - bev, 0.0), std::max(hy_box - bev, 0.0));
        const double d_2d_in = std::max(cos_beta * d_tooth_2d + bev, d_box_in);
        const double d_z = std::abs(pz) - hz_in;
        return float(std::min(std::max(d_2d_in, d_z), 0.0) + std::hypot(std::max(d_2d_in, 0.0), std::max(d_z, 0.0)) - bev);
    }

    const bool is_internal = (kind == 1u);
    const bool is_herringbone = (kind == 3u);
    const double r_tip = is_internal ? std::max(p0 - add_h, 0.12 * p0) : (p0 + add_h);
    const double r_root = is_internal ? (p0 + ded_h) : std::max(p0 - ded_h, 0.12 * p0);
    const double r_outer = is_internal ? std::max(aux_r, r_root + 0.10 * p0) : r_tip;
    const double r_bore = (!is_internal && aux_r > 1e-4) ? std::min(aux_r, std::max(r_root - 0.05 * p0, 0.02 * p0)) : 0.0;

    const double half_sec = pi / double(N);
    const double sec = 2.0 * half_sec;
    const double phi_p = 0.49 * half_sec;
    const double tooth_arc = p0 * half_sec;
    const double bev = std::clamp(double(v4), 0.0, std::min(0.45 * hz, 0.30 * std::min(H, tooth_arc)));
    const double r_tr = tr_norm * 0.24 * std::min(H, tooth_arc);
    const double hz_in = std::max(hz - bev, 0.0);

    const double z_tw = is_herringbone ? std::clamp(std::abs(pz), 0.0, hz_in) : std::clamp(pz, -hz_in, hz_in);
    const double rho = std::hypot(px, py);
    const double ang_raw = (rho > 1e-8) ? std::atan2(py, px) : 0.0;
    const double ang = ang_raw - helix_k * z_tw;
    const double u = ang - sec * std::floor(ang / sec + 0.5);
    const double phi = std::abs(u);
    const double qx = rho * std::cos(phi);
    const double qy = rho * std::sin(phi);

    double r_hi = is_internal ? (r_root + r_tr) : std::max(r_tip - r_tr, 0.06 * p0);
    const double r_lo = is_internal ? (r_tip + r_tr) : std::max(r_root - r_tr, 0.05 * p0);
    if (r_hi < r_lo + 1e-4) r_hi = r_lo + 1e-4;

    const double r_b = p0 * cos_pa;
    const double g_p = std::sqrt(std::max((p0 / std::max(r_b, 1e-4)) * (p0 / std::max(r_b, 1e-4)) - 1.0, 0.0));
    const double inv_p = g_p - std::atan(g_p);

    double rk[4], pk[4], xk[4], yk[4];
    for (int k = 0; k < 4; ++k) {
        const double t = double(k) / 3.0;
        const double rk_raw = (is_internal ? r_root : r_tip) + ((is_internal ? r_tip : r_root) - (is_internal ? r_root : r_tip)) * t;
        const double rk_ev = r_hi + (r_lo - r_hi) * t;
        double phi_base = phi_p;
        if (profile == 0u) {
            if (!is_internal) {
                if (rk_raw >= r_b) {
                    const double gg = std::sqrt(std::max((rk_raw / std::max(r_b, 1e-4)) * (rk_raw / std::max(r_b, 1e-4)) - 1.0, 0.0));
                    phi_base = phi_p + (inv_p - (gg - std::atan(gg)));
                } else {
                    phi_base = phi_p + inv_p + (r_b - rk_raw) * 0.35 / std::max(rk_raw, 0.5 * r_b);
                }
            } else {
                if (rk_raw >= r_b) {
                    const double gg = std::sqrt(std::max((rk_raw / std::max(r_b, 1e-4)) * (rk_raw / std::max(r_b, 1e-4)) - 1.0, 0.0));
                    phi_base = phi_p + ((gg - std::atan(gg)) - inv_p);
                } else {
                    phi_base = phi_p - inv_p - (r_b - rk_raw) * 0.35 / std::max(rk_raw, 0.5 * r_b);
                }
            }
        } else {
            const double dir = is_internal ? 1.0 : -1.0;
            phi_base = phi_p + dir * (rk_raw - p0) * tan_pa / std::max(rk_raw, 0.2 * p0);
        }
        const double phi_cl = std::clamp(phi_base - r_tr / std::max(rk_ev, 0.1 * p0), 0.01 * half_sec, 0.97 * half_sec);
        rk[k] = rk_ev;
        pk[k] = phi_cl;
        xk[k] = rk_ev * std::cos(phi_cl);
        yk[k] = rk_ev * std::sin(phi_cl);
    }

    const bool on_hi_arc = is_internal ? (phi >= pk[0]) : (phi <= pk[0]);
    const bool on_lo_arc = is_internal ? (phi <= pk[3]) : (phi >= pk[3]);
    const double d_hi = on_hi_arc ? std::abs(rho - rk[0]) : std::hypot(qx - xk[0], qy - yk[0]);
    const double d_lo = on_lo_arc ? std::abs(rho - rk[3]) : std::hypot(qx - xk[3], qy - yk[3]);
    const double d_s0 = gear_seg_dist_2d_ref(qx, qy, xk[0], yk[0], xk[1], yk[1]);
    const double d_s1 = gear_seg_dist_2d_ref(qx, qy, xk[1], yk[1], xk[2], yk[2]);
    const double d_s2 = gear_seg_dist_2d_ref(qx, qy, xk[2], yk[2], xk[3], yk[3]);
    const double d_min = std::min(std::min(d_s0, d_s1), std::min(d_s2, std::min(d_hi, d_lo)));

    bool inside = false;
    if (rho >= rk[0]) {
        inside = is_internal;
    } else if (rho <= rk[3]) {
        inside = !is_internal;
    } else {
        const int seg_i = (rho >= rk[1]) ? 0 : ((rho >= rk[2]) ? 1 : 2);
        const double cr = (qx - xk[seg_i]) * (yk[seg_i + 1] - yk[seg_i]) - (qy - yk[seg_i]) * (xk[seg_i + 1] - xk[seg_i]);
        inside = (cr <= 0.0);
    }
    const double d_tooth_2d = (inside ? -d_min : d_min) - r_tr;

    const double r_hlx = std::min(rho, r_outer);
    const double slope_hlx = r_hlx * helix_k;
    const double cos_beta = 1.0 / std::sqrt(1.0 + slope_hlx * slope_hlx);
    const double d_teeth_3d = cos_beta * d_tooth_2d;

    double d_2d_raw = d_teeth_3d;
    if (is_internal) {
        d_2d_raw = std::max(d_teeth_3d, rho - r_outer);
    } else {
        d_2d_raw = std::max(d_teeth_3d, rho - r_tip);
        if (r_bore > 1e-4) {
            d_2d_raw = std::max(d_2d_raw, r_bore - rho);
        }
    }

    const double d_2d_in = d_2d_raw + bev;
    const double d_z = std::abs(pz) - hz_in;
    return float(std::min(std::max(d_2d_in, d_z), 0.0) + std::hypot(std::max(d_2d_in, 0.0), std::max(d_z, 0.0)) - bev);
}

// ============================================================================
// BOOLEAN OPERATIONS
// ============================================================================

float op_union(float d1, float d2) {
    return std::min(d1, d2);
}

float op_subtract(float d1, float d2) {
    return std::max(d1, -d2);
}

float op_intersect(float d1, float d2) {
    return std::max(d1, d2);
}

float op_smooth_union(float d1, float d2, float k) {
    if (k <= 0.0f) return std::min(d1, d2);
    float h = std::max(k - std::abs(d1 - d2), 0.0f) / k;
    return std::min(d1, d2) - h * h * k * 0.25f;
}

float op_smooth_subtract(float d1, float d2, float k) {
    return op_smooth_intersect(d1, -d2, k);
}

float op_smooth_intersect(float d1, float d2, float k) {
    if (k <= 0.0f) return std::max(d1, d2);
    float h = std::max(k - std::abs(d1 - d2), 0.0f) / k;
    return std::max(d1, d2) + h * h * k * 0.25f;
}

// ============================================================================
// DOMAIN OPERATIONS
// ============================================================================

float3 translate(const float3& p, const float3& offset) {
    return {p.x - offset.x, p.y - offset.y, p.z - offset.z};
}

float3 rotate_y(const float3& p, float angle) {
    float c = std::cos(angle);
    float s = std::sin(angle);
    return {
        p.x * c - p.z * s,
        p.y,
        p.x * s + p.z * c
    };
}

float3 scale(const float3& p, float s) {
    return {p.x / s, p.y / s, p.z / s};
}

float3 mirror(const float3& p, const float3& plane_normal) {
    float dot_prod = p.x * plane_normal.x + p.y * plane_normal.y + p.z * plane_normal.z;
    float factor = 2.0f * std::min(dot_prod, 0.0f);
    return {
        p.x - factor * plane_normal.x,
        p.y - factor * plane_normal.y,
        p.z - factor * plane_normal.z
    };
}

} // namespace sdf
