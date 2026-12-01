// sdf_core.hlsli — Shared SDF primitive & operation library for CPU and GPU
// Used by: compute shaders (brick cache fill), CPU reference (accuracy tests)
// Conventions:
//   - Distance functions return signed distance in mm
//   - All coordinates in pyramid-local space (brick corner = origin)
//   - Полоса полиномиального сглаживания k задана в мм.

#ifndef SDF_CORE_HLSLI
#define SDF_CORE_HLSLI

#ifdef __cplusplus
#define SDF_INLINE inline
#define SDF_LOOP
#else
#define SDF_INLINE
#define SDF_LOOP [loop]
#endif

// ============================================================================
// Расстояния в мм. Допуск G6 для расхождения CPU/GPU равен 0,0001 мм.
// ============================================================================

// Sphere centered at origin
SDF_INLINE float sdf_sphere(float3 p, float radius) {
    return length(p) - radius;
}

// Box centered at origin with half-extents
SDF_INLINE float sdf_box(float3 p, float3 half_extents) {
    float3 q = abs(p) - half_extents;
    return length(max(q, float3(0, 0, 0))) + min(max(float(q.x), max(float(q.y), float(q.z))), 0.0f);
}

SDF_INLINE float sdf_rounded_box(float3 p, float3 half_extents, float rounding) {
    // Скругление вписано в исходный габарит. Самая тонкая полуось ограничивает радиус.
    float max_radius = min(float(half_extents.x), min(float(half_extents.y), float(half_extents.z)));
    float r = clamp(rounding, 0.0f, max_radius);
    return sdf_box(p, half_extents - r) - r;
}

// Infinite cylinder along Y axis
SDF_INLINE float sdf_cylinder_y(float3 p, float radius) {
    return length(p.xz) - radius;
}

// Capped cylinder along Y axis, height from -h to +h
SDF_INLINE float sdf_capped_cylinder_y(float3 p, float radius, float h) {
    float2 d = abs(float2(length(p.xz), p.y)) - float2(radius, h);
    return min(max(float(d.x), float(d.y)), 0.0f) + length(max(d, float2(0, 0)));
}

SDF_INLINE float sdf_rounded_cylinder_y(float3 p, float radius, float h, float rounding) {
    float r = clamp(rounding, 0.0f, min(radius, h));
    return sdf_capped_cylinder_y(p, radius - r, h - r) - r;
}

// Torus in XZ plane (major radius R, minor radius r)
SDF_INLINE float sdf_torus_xz(float3 p, float major_r, float minor_r) {
    float2 q = float2(length(p.xz) - major_r, p.y);
    return length(q) - minor_r;
}

SDF_INLINE float sdf_link(float3 p, float half_straight, float bend_radius, float tube_radius) {
    float end_y = max(abs(float(p.y)) - half_straight, 0.0f);
    float radial = length(float2(p.x, end_y));
    float z = abs(float(p.z));
    float section = length(float2(radial - bend_radius, z));
    // Когда отверстие закрыто, часть окружности с отрицательным радиусом лежит внутри тела.
    if (tube_radius > bend_radius && tube_radius * (bend_radius - radial) > bend_radius * section) {
        float seam_z = sqrt((tube_radius - bend_radius) * (tube_radius + bend_radius));
        return -length(float2(radial, z - seam_z));
    }
    return section - tube_radius;
}

SDF_INLINE float sdf_hex_prism_z(float3 p, float apothem, float half_height) {
    const float cos30 = 0.8660254037844386f;
    const float tan30 = 0.5773502691896258f;
    float x = abs(float(p.x));
    float y = abs(float(p.y));
    // Симметрия переводит ближайшую боковую грань в отрезок на прямой y = apothem.
    float fold = min(-cos30 * x + 0.5f * y, 0.0f);
    x += 2.0f * cos30 * fold;
    y -= fold;
    float edge_x = apothem * tan30;
    float dy = y - apothem;
    float planar = length(float2(x - clamp(x, -edge_x, edge_x), dy));
    if (dy < 0.0f) planar = -planar;
    float axial = abs(float(p.z)) - half_height;
    return min(max(planar, axial), 0.0f) + length(float2(max(planar, 0.0f), max(axial, 0.0f)));
}

SDF_INLINE float sdf_coin_z(float3 p, float outer_radius, float half_height) {
    // Радиус кромки ограничен обоими габаритами. Тонкая монета сохраняет плоские торцы.
    float rounding = min(outer_radius, half_height);
    return sdf_capped_cylinder_y(p.xzy, outer_radius - rounding, half_height - rounding) - rounding;
}

SDF_INLINE float sdf_stretched_cylinder_z(float3 p, float half_length, float radius, float half_height) {
    // В XY центры полукругов разнесены по X. При совпадении остаётся круглое основание.
    float straight = max(half_length - radius, 0.0f);
    float x = max(abs(float(p.x)) - straight, 0.0f);
    return sdf_capped_cylinder_y(float3(x, p.z, p.y), radius, half_height);
}

// Capsule between two points
SDF_INLINE float sdf_capsule(float3 p, float3 a, float3 b, float radius) {
    float3 pa = p - a;
    float3 ba = b - a;
    float ab2 = dot(ba, ba);
    float h = ab2 > 0.0f ? clamp(float(dot(pa, ba)) / ab2, 0.0f, 1.0f) : 0.0f;
    return length(pa - ba * h) - radius;
}

SDF_INLINE float sdf_round_cone(float3 p, float3 a, float3 b, float radius_a, float radius_b) {
    // След двух сфер имеет касательную образующую только когда ни одна не содержит другую.
    float3 axis = b - a;
    float span = length(axis);
    float dr = radius_b - radius_a;
    if (span <= abs(dr)) {
        if (radius_a >= radius_b) return sdf_sphere(p - a, radius_a);
        return sdf_sphere(p - b, radius_b);
    }
    float3 dir = axis / span;
    float3 pa = p - a;
    float along = dot(pa, dir);
    float radial = length(pa - dir * along);
    float slope = dr / span;
    // Факторизация сохраняет точность при почти полном вложении сфер.
    float cosine = sqrt(((span - abs(dr)) / span) * (1.0f + abs(slope)));
    float projection = along * cosine + radial * slope;
    if (projection <= 0.0f) return sdf_sphere(pa, radius_a);
    if (projection >= span * cosine) return sdf_sphere(p - b, radius_b);
    return radial * cosine - along * slope - radius_a;
}

SDF_INLINE float sdf_bicapsule_z(float3 p, float radius_a, float radius_b, float span) {
    // Бикапсула задаёт центры на оси Z и использует то же касательное сопряжение сфер.
    return sdf_round_cone(p, float3(0, 0, 0), float3(0, 0, span), radius_a, radius_b);
}

SDF_INLINE float sdf_rounded_frustum_z(float3 p, float half_height, float bottom, float top, float rounding) {
    float rho = length(p.xy);
    float z = float(p.z);
    if (half_height == 0.0f)
        return length(float2(max(rho - max(bottom, top), 0.0f), z));

    // При смещении трёх плоскостей внутрь на r радиусы торцов уменьшаются по-разному.
    // Взаимно обратные множители сохраняют точность и при смене концов, и при крутом уклоне.
    float height = 2.0f * half_height;
    float dr = top - bottom;
    float steep = (length(float2(height, dr)) + abs(dr)) / height;
    float bottom_factor = dr >= 0.0f ? 1.0f / steep : steep;
    float top_factor = dr >= 0.0f ? steep : 1.0f / steep;
    float r = clamp(rounding, 0.0f, min(half_height, min(bottom / bottom_factor, top / top_factor)));
    float h = half_height - r;
    float b = max(bottom - r * bottom_factor, 0.0f);
    float t = max(top - r * top_factor, 0.0f);
    if (h == 0.0f) return length(float2(max(rho - max(b, t), 0.0f), z)) - r;

    float2 offset = float2(rho - b, z + h);
    float2 side = float2(t - b, 2.0f * h);
    float along = clamp(float(dot(offset, side)) / float(dot(side, side)), 0.0f, 1.0f);
    float side_dist = length(offset - along * side);
    float bottom_dist = length(float2(max(rho - b, 0.0f), z + h));
    float top_dist = length(float2(max(rho - t, 0.0f), z - h));
    float dist = min(side_dist, min(bottom_dist, top_dist));
    bool inside = abs(z) <= h && float(offset.x) * float(side.y) <= float(offset.y) * float(side.x);
    return (inside ? -dist : dist) - r;
}

// Cone pointing up along Y, with height h and base radius r
SDF_INLINE float sdf_cone_y(float3 p, float radius, float height) {
    // В сечении ближайшая граница лежит на диске основания или на отрезке образующей.
    float rho = length(p.xz);
    float y = float(p.y);
    float2 delta = float2(rho - radius, y);
    float2 side = float2(-radius, height);
    float side2 = dot(side, side);
    if (side2 == 0.0f) return length(p);
    float t = clamp(float(dot(delta, side)) / side2, 0.0f, 1.0f);
    float dist = min(float(length(delta - t * side)), float(length(float2(max(rho - radius, 0.0f), y))));
    return y >= 0.0f && y <= height && rho * height <= radius * (height - y) ? -dist : dist;
}

// 2D exact Euclidean distance to an ellipse centered at origin with semi-axes (rx, ry).
// Dimensionless Z-normalized safeguarded Newton-Raphson (Eberly) with exact evolute branch.
SDF_INLINE float sdf_ellipse_2d(float px, float py, float rx_in, float ry_in) {
    float rx = max(rx_in, 1e-6f);
    float ry = max(ry_in, 1e-6f);
    float q0 = abs(px);
    float q1 = abs(py);
    float r0 = rx;
    float r1 = ry;
    if (r0 < r1) {
        float tr = r0; r0 = r1; r1 = tr;
        float tq = q0; q0 = q1; q1 = tq;
    }
    if (r0 - r1 <= 1e-6f * r0) {
        return float(length(float2(q0, q1))) - r0;
    }
    if (q0 == 0.0f) {
        return q1 - r1;
    }
    float a0 = q0 / r0;
    float a1 = q1 / r1;
    float n2 = a0 * a0 + a1 * a1;
    float w0 = (r1 / r0) * (r1 / r0);
    float mw0 = 1.0f - w0;
    if (n2 < 1.0f && q1 == 0.0f) {
        float t0 = a0 / mw0;
        if (t0 < 1.0f) {
            float dx = q0 * w0 / mw0;
            float dy = r1 * sqrt(max(0.0f, 1.0f - t0 * t0));
            return -float(length(float2(dx, dy)));
        }
        return q0 - r0;
    }
    float k1 = float(length(float2(q0 / (r0 * r0), q1 / (r1 * r1))));
    float t_iq = (k1 > 1e-20f) ? (sqrt(n2) * (sqrt(n2) - 1.0f) / k1) : 0.0f;
    float lo = (n2 >= 1.0f) ? 1.0f : a1;
    float hi = (n2 >= 1.0f) ? (max(1.0f, float(length(float2(r0 * q0, r1 * q1))) / (r1 * r1)) * 1.00002f + 1e-4f) : 1.0f;
    float z = 1.0f + t_iq / (r1 * r1);
    if (!(z > lo && z < hi)) {
        z = 0.5f * (lo + hi);
    }
    SDF_LOOP
    for (int it = 0; it < 32; ++it) {
        float d0 = mw0 + z * w0;
        float v0 = a0 / d0;
        float v1 = (q1 > 0.0f) ? (a1 / z) : 0.0f;
        float L = length(float2(v0, v1));
        float g = L - 1.0f;
        if (g > 0.0f) lo = z;
        else hi = z;
        if (abs(g) < 1e-6f || (hi - lo) <= 1e-6f * max(z, 1e-6f)) break;
        float gp = -(v0 * v0 * w0 / d0 + v1 * v1 / z) / max(L, 1e-20f);
        float cand = (gp < -1e-20f) ? (z - g / gp) : (0.5f * (lo + hi));
        if (cand > lo && cand < hi) z = cand;
        else z = 0.5f * (lo + hi);
    }
    float omz = z - 1.0f;
    float dx = q0 * w0 * omz / (mw0 + z * w0);
    float dy = (q1 > 0.0f) ? (q1 * omz / z) : 0.0f;
    return (n2 >= 1.0f ? 1.0f : -1.0f) * float(length(float2(dx, dy)));
}

// 3D exact Euclidean distance to an ellipsoid centered at origin with semi-axes radii.
SDF_INLINE float sdf_ellipsoid(float3 p, float3 radii) {
    float q0 = abs(float(p.x));
    float q1 = abs(float(p.y));
    float q2 = abs(float(p.z));
    float r0 = max(float(radii.x), 1e-6f);
    float r1 = max(float(radii.y), 1e-6f);
    float r2 = max(float(radii.z), 1e-6f);
    if (r0 < r1) { float tr = r0; r0 = r1; r1 = tr; float tq = q0; q0 = q1; q1 = tq; }
    if (r1 < r2) { float tr = r1; r1 = r2; r2 = tr; float tq = q1; q1 = q2; q2 = tq; }
    if (r0 < r1) { float tr = r0; r0 = r1; r1 = tr; float tq = q0; q0 = q1; q1 = tq; }
    if (r0 - r2 <= 1e-6f * r0) {
        return float(length(float3(q0, q1, q2))) - r0;
    }
    if (q0 == 0.0f && q1 == 0.0f) {
        return q2 - r2;
    }
    float a0 = q0 / r0;
    float a1 = q1 / r1;
    float a2 = q2 / r2;
    float n2 = a0 * a0 + a1 * a1 + a2 * a2;
    float w0 = (r2 / r0) * (r2 / r0);
    float w1 = (r2 / r1) * (r2 / r1);
    float mw0 = 1.0f - w0;
    float mw1 = 1.0f - w1;
    float k1 = float(length(float3(q0 / (r0 * r0), q1 / (r1 * r1), q2 / (r2 * r2))));
    float t_iq = (k1 > 1e-20f) ? (sqrt(n2) * (sqrt(n2) - 1.0f) / k1) : 0.0f;

    float lo = 0.0f;
    float hi = 1.0f;
    if (n2 >= 1.0f) {
        lo = 1.0f;
        hi = max(1.0f, float(length(float3(r0 * q0, r1 * q1, r2 * q2))) / (r2 * r2)) * 1.00002f + 1e-4f;
    } else if (q2 == 0.0f) {
        if (mw1 > 1e-6f) {
            float s0 = (mw0 > 1e-6f) ? (a0 / mw0) : 0.0f;
            float s1 = a1 / mw1;
            float g2 = s0 * s0 + s1 * s1;
            if (g2 < 1.0f) {
                float dx = q0 * w0 / mw0;
                float dy = q1 * w1 / mw1;
                float dz = r2 * sqrt(max(0.0f, 1.0f - g2));
                return -float(length(float3(dx, dy, dz)));
            }
            lo = 0.0f;
            hi = 1.0f;
        } else {
            if (q1 == 0.0f) {
                float s0 = a0 / mw0;
                if (s0 < 1.0f) {
                    float dx = q0 * w0 / mw0;
                    float dz = r2 * sqrt(max(0.0f, 1.0f - s0 * s0));
                    return -float(length(float2(dx, dz)));
                }
                return q0 - r0;
            }
            lo = float(length(float2(a1, a2)));
            hi = 1.0f;
        }
    } else {
        lo = (mw1 <= 1e-6f) ? float(length(float2(a1, a2))) : a2;
        hi = 1.0f;
    }

    float z = 1.0f + t_iq / (r2 * r2);
    if (!(z > lo && z < hi)) {
        z = 0.5f * (lo + hi);
    }
    SDF_LOOP
    for (int it = 0; it < 32; ++it) {
        float d0 = mw0 + z * w0;
        float d1 = mw1 + z * w1;
        float v0 = a0 / d0;
        float v1 = (q1 > 0.0f || n2 >= 1.0f) ? (a1 / max(d1, 1e-20f)) : 0.0f;
        float v2 = (q2 > 0.0f) ? (a2 / max(z, 1e-20f)) : 0.0f;
        float L = length(float3(v0, v1, v2));
        float g = L - 1.0f;
        if (g > 0.0f) lo = z;
        else hi = z;
        if (abs(g) < 1e-6f || (hi - lo) <= 1e-6f * max(z, 1e-6f)) break;
        float t0_p = (v0 * v0 * w0) / max(d0, 1e-20f);
        float t1_p = (v1 > 0.0f) ? ((v1 * v1 * w1) / max(d1, 1e-20f)) : 0.0f;
        float t2_p = (v2 > 0.0f) ? ((v2 * v2) / max(z, 1e-20f)) : 0.0f;
        float gp = -(t0_p + t1_p + t2_p) / max(L, 1e-20f);
        float cand = (gp < -1e-20f) ? (z - g / gp) : (0.5f * (lo + hi));
        if (cand > lo && cand < hi) z = cand;
        else z = 0.5f * (lo + hi);
    }
    float omz = z - 1.0f;
    float dx = q0 * w0 * omz / max(mw0 + z * w0, 1e-20f);
    float dy = (q1 > 0.0f) ? (q1 * w1 * omz / max(mw1 + z * w1, 1e-20f)) : 0.0f;
    float dz = (q2 > 0.0f) ? (q2 * omz / max(z, 1e-20f)) : 0.0f;
    return (n2 >= 1.0f ? 1.0f : -1.0f) * float(length(float3(dx, dy, dz)));
}

// Elliptic cylinder along Z axis with XY semi-axes (rx, ry), half-height hz, and inscribed rounding.
SDF_INLINE float sdf_elliptic_cylinder_z(float3 p, float rx, float ry, float hz, float rounding) {
    float rr = clamp(rounding, 0.0f, min(min(rx, ry), hz));
    float d2 = sdf_ellipse_2d(float(p.x), float(p.y), rx - rr, ry - rr);
    float dz = abs(float(p.z)) - (hz - rr);
    return min(max(d2, dz), 0.0f) + float(length(float2(max(d2, 0.0f), max(dz, 0.0f)))) - rr;
}

// Returns float2(dist2_to_segment, outside_flag [0 or 1]).
SDF_INLINE float2 sdf_quad_edge_eval(float px, float py, float ax, float ay, float bx, float by) {
    float ex = bx - ax;
    float ey = by - ay;
    float pax = px - ax;
    float pay = py - ay;
    float ee = ex * ex + ey * ey;
    if (ee <= 1e-20f) {
        return float2(pax * pax + pay * pay, 0.0f);
    }
    float h = clamp((pax * ex + pay * ey) / ee, 0.0f, 1.0f);
    float rx = pax - ex * h;
    float ry = pay - ey * h;
    float out_flag = (pax * ey - pay * ex > 0.0f) ? 1.0f : 0.0f;
    return float2(rx * rx + ry * ry, out_flag);
}

// 2D exact convex trapezoid/triangle profile centered in Y in [-hy, +hy].
SDF_INLINE float sdf_tri_quad_2d(float px, float py, float bx, float tw, float tx, float hy) {
    float2 e0 = sdf_quad_edge_eval(px, py, -bx, -hy, bx, -hy);
    float2 e1 = sdf_quad_edge_eval(px, py, bx, -hy, tx + tw, hy);
    float2 e2 = sdf_quad_edge_eval(px, py, tx + tw, hy, tx - tw, hy);
    float2 e3 = sdf_quad_edge_eval(px, py, tx - tw, hy, -bx, -hy);
    float min_d2 = min(min(float(e0.x), float(e1.x)), min(float(e2.x), float(e3.x)));
    float out_sum = float(e0.y) + float(e1.y) + float(e2.y) + float(e3.y);
    return (out_sum > 0.5f ? 1.0f : -1.0f) * sqrt(max(min_d2, 0.0f));
}

// Convex trapezoid/triangle prism extruded along Z with bottom half-width bx at y=-hy,
// top half-width tw centered at tx at y=+hy, half-depth hz, and external Minkowski rounding r.
SDF_INLINE float sdf_tri_quad_prism_z(float3 p, float bx, float tw, float tx, float hy, float hz, float rounding) {
    float sd2 = sdf_tri_quad_2d(float(p.x), float(p.y), bx, tw, tx, hy);
    float dz = abs(float(p.z)) - hz;
    float r = max(rounding, 0.0f);
    return min(max(sd2, dz), 0.0f) + float(length(float2(max(sd2, 0.0f), max(dz, 0.0f)))) - r;
}

// 2D exact Euclidean SDF for axis-symmetric rhombus centered at origin with vertices (±rx, 0), (0, ±ry).
SDF_INLINE float sdf_rhombus_2d_quarter(float px, float py, float rx_in, float ry_in) {
    float rx = max(rx_in, 1e-6f);
    float ry = max(ry_in, 1e-6f);
    float qx = abs(px);
    float qy = abs(py);
    float2 e = float2(-rx, ry);
    float ee = float(dot(e, e));
    float pax = qx - rx;
    float h = (ee > 1e-20f) ? clamp((pax * float(e.x) + qy * float(e.y)) / ee, 0.0f, 1.0f) : 0.0f;
    float dx = pax - float(e.x) * h;
    float dy = qy - float(e.y) * h;
    float sgn = (ry * qx + rx * qy >= rx * ry) ? 1.0f : -1.0f;
    return sgn * sqrt(dx * dx + dy * dy);
}

// Exact 1-Lipschitz 2D SDF for symmetric kite/rhombus with inscribed 2D corner rounding r (output excludes -r).
SDF_INLINE float sdf_rhombus_kite_2d(float px, float py, float rx, float hy, float ym, float r) {
    float L0 = float(length(float2(rx, hy + ym)));
    float L1 = float(length(float2(rx, hy - ym)));
    float denom = max(L0 + L1, 1e-6f);
    float qx = abs(px);
    float x_mid = max(rx - r * denom / (2.0f * hy), 0.0f);
    float y_mid_in_s = (ym / rx) * x_mid + r * (L0 - L1) / (2.0f * rx);
    float y_bot = -hy + r * (L0 / rx);
    float y_top =  hy - r * (L1 / rx);
    if (x_mid <= 1e-5f || y_top <= y_bot + 1e-6f) {
        return float(length(float2(qx, py - y_mid_in_s)));
    }
    float2 e0 = sdf_quad_edge_eval(qx, py, 0.0f, y_bot, x_mid, y_mid_in_s);
    float2 e1 = sdf_quad_edge_eval(qx, py, x_mid, y_mid_in_s, 0.0f, y_top);
    float min_d2 = min(float(e0.x), float(e1.x));
    float out_sum = float(e0.y) + float(e1.y);
    return (out_sum > 0.5f ? 1.0f : -1.0f) * sqrt(max(min_d2, 0.0f));
}

// Symmetric kite / rhombus prism extruded along Z with full half-extents (rx, hy, hz),
// belt offset y_mid in [-0.95*hy, 0.95*hy], and inscribed parallel-inset rounding.
SDF_INLINE float sdf_rhombus_z(float3 p, float rx_in, float hy_in, float hz_in, float y_mid_in, float rounding) {
    float rx = max(rx_in, 1e-6f);
    float hy = max(hy_in, 1e-6f);
    float hz = max(hz_in, 1e-6f);
    float ym = clamp(y_mid_in, -0.95f * hy, 0.95f * hy);
    float L0 = float(length(float2(rx, hy + ym)));
    float L1 = float(length(float2(rx, hy - ym)));
    float denom = max(L0 + L1, 1e-6f);
    float r2d_max = (2.0f * hy * rx) / denom;
    float r = clamp(rounding, 0.0f, min(r2d_max, hz));
    float sd2 = sdf_rhombus_kite_2d(float(p.x), float(p.y), rx, hy, ym, r);
    float dz = abs(float(p.z)) - (hz - r);
    return min(max(sd2, dz), 0.0f) + float(length(float2(max(sd2, 0.0f), max(dz, 0.0f)))) - r;
}

// Effective radial coordinate preserving |grad_xy(rho)| == 1 for Circle (0), Ellipse (1), Rhombus (2).
SDF_INLINE float sdf_tube_cross_section_rho(float q0, float q1, float r_nom, unsigned int sec_kind, float aspect) {
    if (sec_kind == 0u) {
        return float(length(float2(q0, q1)));
    }
    float a = clamp(aspect, 0.1f, 10.0f);
    float rn = max(r_nom, 1e-4f);
    if (sec_kind == 1u) {
        return rn + sdf_ellipse_2d(q0, q1, rn, rn * a);
    }
    return rn + sdf_rhombus_2d_quarter(q0, q1, rn, rn * a);
}

// Exact 1-Lipschitz 2D SDF to periodic half-period corrugation profile (u in [0, half_p], normal offset dn).
// Supports style 1 = SmoothWave, 2 = BellowsTrap, 3 = SharpFin. Single-site [loop] keeps DXC VGPRs tiny.
SDF_INLINE float sdf_tube_profile_wall(float u, float dn, float half_p, float amp, unsigned int style, float duty) {
    float uc = clamp(u, 0.0f, half_p);
    float ua = 0.0f, ub = half_p;
    int seg_count = 3;
    if (style == 1u) {
        float c = duty * half_p;
        float sw = min(c, half_p - c);
        ua = max(0.0f, c - 0.85f * sw);
        ub = min(half_p, c + 0.85f * sw);
        seg_count = 6;
    } else if (style == 3u) {
        ua = clamp(0.28f * duty * half_p, 0.02f * half_p, 0.45f * half_p);
        ub = min(0.96f * half_p, ua + min(0.04f * half_p, 0.15f * amp));
    } else {
        float c = duty * half_p;
        float sw = min(0.20f * half_p, 0.55f * amp);
        ua = max(0.02f * half_p, c - sw);
        ub = min(0.98f * half_p, c + sw);
    }

    float min_d2 = 1e30f;
    float y_prof = -amp;
    float prev_u = 0.0f;
    float prev_y = 0.0f;
    float span = ub - ua;
    SDF_LOOP
    for (int i = 0; i < seg_count; ++i) {
        float next_u = half_p;
        float next_y = -amp;
        if (style == 1u) {
            if (i == 0) { next_u = ua; next_y = 0.0f; }
            else if (i == 1) { next_u = ua + 0.25f * span; next_y = -0.1464466f * amp; }
            else if (i == 2) { next_u = 0.5f * (ua + ub); next_y = -0.5f * amp; }
            else if (i == 3) { next_u = ua + 0.75f * span; next_y = -0.8535534f * amp; }
            else if (i == 4) { next_u = ub; next_y = -amp; }
        } else {
            if (i == 0) { next_u = ua; next_y = 0.0f; }
            else if (i == 1) { next_u = ub; next_y = -amp; }
        }
        float2 e = sdf_quad_edge_eval(u, dn, prev_u, prev_y, next_u, next_y);
        min_d2 = min(min_d2, float(e.x));
        if (uc >= prev_u && uc <= next_u) {
            float seg_w = next_u - prev_u;
            y_prof = prev_y + (next_y - prev_y) * (seg_w > 1e-6f ? (uc - prev_u) / seg_w : 0.0f);
        }
        prev_u = next_u;
        prev_y = next_y;
    }
    return ((dn >= y_prof) ? 1.0f : -1.0f) * sqrt(max(min_d2, 0.0f));
}

// Evaluates TubeSeg (is_arc=false) or TubeArc (is_arc=true) given precomputed rho_override when sec_kind == 1 (Ellipse).
SDF_INLINE float sdf_tube_common_with_rho(bool is_arc, float3 p, float p0, float p1, float p2, float p3,
                                          float p4, float p5, float p6, float p7, bool use_ext_el, float d_el) {
    float r0 = max(is_arc ? p2 : p1, 1e-5f);
    float r1 = max(is_arc ? p3 : p2, 1e-5f);
    float aspect = is_arc ? p4 : p3;
    float rib_period = is_arc ? p5 : p4;
    float rib_amp = is_arc ? p6 : p5;
    float base_f = floor(max(p7, 0.0f) + 1e-6f);
    unsigned int flags = (unsigned int)(base_f);
    float phase_frac = clamp(max(p7, 0.0f) - base_f, 0.0f, 1.0f);
    unsigned int rib_style = flags & 3u;
    unsigned int sec_kind = (flags >> 2) & 3u;
    unsigned int cap_s = (flags >> 4) & 3u;
    unsigned int cap_e = (flags >> 6) & 3u;
    int dq = int((flags >> 8) & 15u);
    if (dq < 2) dq = 8;
    if (dq > 14) dq = 14;
    float duty = float(dq) / 16.0f;

    float r_nom = 0.5f * (r0 + r1);
    float r_max = max(r0, r1);
    float r_min = min(r0, r1);
    float px = float(p.x), py = float(p.y), pz = float(p.z);

    float qr_eval = px;
    float qy_eval = py;
    float R = 0.0f, theta_h = 0.0f, st = 0.0f, ct = 1.0f, r_xz = 0.0f;
    float d_cap0 = 0.0f, d_cap1 = 0.0f, qr0 = 0.0f, qr1 = 0.0f;
    float dc_near = 0.0f, half_len = 0.0f;
    bool in_wedge = true;

    if (is_arc) {
        R = max(p0, 1e-4f);
        theta_h = clamp(p1, 1e-4f, 1.57079632679f);
        st = sin(theta_h);
        ct = cos(theta_h);
        r_xz = float(length(float2(px, pz)));
        d_cap0 = -px * st - pz * ct;
        d_cap1 = -px * st + pz * ct;
        qr0 = (px * ct - pz * st) - R;
        qr1 = (px * ct + pz * st) - R;
        in_wedge = (d_cap0 <= 0.0f && d_cap1 <= 0.0f);
        bool start_side = (pz <= 0.0f);
        dc_near = start_side ? d_cap0 : d_cap1;
        qr_eval = in_wedge ? (r_xz - R) : (start_side ? qr0 : qr1);
    } else {
        half_len = max(p0, 0.0f);
    }

    float rho = 0.0f;
    if (sec_kind == 0u) {
        rho = float(length(float2(qr_eval, qy_eval)));
    } else if (sec_kind == 1u) {
        float rn = max(r_nom, 1e-4f);
        rho = rn + (use_ext_el ? d_el : sdf_ellipse_2d(qr_eval, qy_eval, rn, rn * clamp(aspect, 0.1f, 10.0f)));
    } else {
        float rn = max(r_nom, 1e-4f);
        rho = rn + sdf_rhombus_2d_quarter(qr_eval, qy_eval, rn, rn * clamp(aspect, 0.1f, 10.0f));
    }
    bool has_rib = (rib_style != 0u && rib_period > 1e-4f && rib_amp > 1e-4f);
    bool has_taper = abs(r1 - r0) > 1e-5f;

    if (!is_arc) {
        if (!has_rib) {
            if (cap_s != 1u && cap_e != 1u) {
                float span = 2.0f * half_len;
                float dr = r1 - r0;
                if (span <= abs(dr)) {
                    return (r0 >= r1) ? (float(length(float2(rho, pz + half_len))) - r0)
                                      : (float(length(float2(rho, pz - half_len))) - r1);
                }
                float along = pz + half_len;
                float slope = dr / span;
                float cosine = sqrt(((span - abs(dr)) / span) * (1.0f + abs(slope)));
                float proj = along * cosine + rho * slope;
                if (proj <= 0.0f) return float(length(float2(rho, along))) - r0;
                if (proj >= span * cosine) return float(length(float2(rho, pz - half_len))) - r1;
                return rho * cosine - along * slope - r0;
            }
            float d_flat = 0.0f;
            if (half_len <= 1e-6f) {
                d_flat = float(length(float2(max(rho - r_max, 0.0f), pz)));
            } else {
                float2 offset = float2(rho - r0, pz + half_len);
                float2 side = float2(r1 - r0, 2.0f * half_len);
                float ee = float(dot(side, side));
                float along_t = clamp(float(dot(offset, side)) / ee, 0.0f, 1.0f);
                float side_dist = float(length(offset - along_t * side));
                float bot_dist = float(length(float2(max(rho - r0, 0.0f), pz + half_len)));
                float top_dist = float(length(float2(max(rho - r1, 0.0f), pz - half_len)));
                float dist = min(side_dist, min(bot_dist, top_dist));
                bool inside = abs(pz) <= half_len && float(offset.x) * float(side.y) <= float(offset.y) * float(side.x);
                d_flat = inside ? -dist : dist;
            }
            if (cap_s != 1u) {
                float d_c0 = float(length(float2(rho, pz + half_len))) - r0;
                if (cap_e == 1u) d_c0 = max(d_c0, pz - half_len);
                d_flat = min(d_flat, d_c0);
            }
            if (cap_e != 1u) {
                float d_c1 = float(length(float2(rho, pz - half_len))) - r1;
                if (cap_s == 1u) d_c1 = max(d_c1, -half_len - pz);
                d_flat = min(d_flat, d_c1);
            }
            return d_flat;
        }
        if (half_len <= 1e-5f) {
            return float(length(float2(max(rho - r_nom, 0.0f), pz)));
        }
    }

    float d_env_flat = 0.0f;
    if (is_arc) {
        if (in_wedge) {
            float d_tor = rho - r_max;
            d_env_flat = (d_tor < 0.0f) ? max(d_tor, max(d_cap0, d_cap1)) : d_tor;
        } else {
            d_env_flat = float(length(float2(max(rho - r_max, 0.0f), dc_near)));
        }
        if (!has_rib && !has_taper) {
            if (cap_s == 1u && cap_e == 1u) return d_env_flat;
            float d_out = in_wedge ? (rho - r_max) : d_env_flat;
            if (in_wedge && d_out < 0.0f) {
                if (cap_s == 1u) d_out = max(d_out, d_cap0);
                if (cap_e == 1u) d_out = max(d_out, d_cap1);
            }
            float rho0_e = (sec_kind == 0u || in_wedge) ? float(length(float2(qr0, py))) : rho;
            float rho1_e = (sec_kind == 0u || in_wedge) ? float(length(float2(qr1, py))) : rho;
            if (cap_s != 1u) {
                float d_c0 = float(length(float2(rho0_e, d_cap0))) - r0;
                if (cap_e == 1u) d_c0 = max(d_c0, d_cap1);
                d_out = min(d_out, d_c0);
            }
            if (cap_e != 1u) {
                float d_c1 = float(length(float2(rho1_e, d_cap1))) - r1;
                if (cap_s == 1u) d_c1 = max(d_c1, d_cap0);
                d_out = min(d_out, d_c1);
            }
            return d_out;
        }
    }

    float ax_span = is_arc ? (2.0f * R * theta_h) : (2.0f * half_len);
    float delta_r = r1 - r0;
    float L_s = float(length(float2(delta_r, ax_span)));
    float tx = delta_r / L_s;
    float tz = ax_span / L_s;
    float nx = tz;
    float nz = -tx;
    float ox = rho - r0;
    float oz = is_arc ? (R * (((r_xz > 1e-12f) ? atan2(pz, px) : 0.0f) + theta_h)) : (pz + half_len);
    float s_u = ox * tx + oz * tz;
    float dn = ox * nx + oz * nz;

    float d_wall = dn;
    float A_eff = 0.0f;
    if (has_rib) {
        A_eff = min(rib_amp, 0.88f * r_min);
        float A_loc = A_eff;
        float s_base = p6;
        if (is_arc) {
            float r_fade = max(0.15f * R, 0.6f * max(R - r_max, 0.0f));
            float w_xz = (r_xz >= r_fade) ? 1.0f : clamp(r_xz / max(r_fade, 1e-5f), 0.0f, 1.0f);
            A_loc = A_eff * (w_xz * w_xz * (3.0f - 2.0f * w_xz));
            s_base = phase_frac * rib_period;
        }
        if (A_loc > 1e-5f) {
            float s_glob = s_base + s_u;
            float u = abs(s_glob - rib_period * floor(s_glob / rib_period + 0.5f));
            d_wall = sdf_tube_profile_wall(u, dn, 0.5f * rib_period, A_loc, rib_style, duty);
        }
    }

    float d_trunk = 0.0f;
    if (is_arc) {
        float r_safe = max(0.30f * R, R - 1.15f * r_max);
        float c_lip = clamp(r_safe / R, 0.30f, 1.0f);
        d_trunk = max(d_env_flat, c_lip * d_wall);
    } else {
        float z_slab = max(-half_len - pz, pz - half_len);
        d_trunk = max(d_wall, z_slab);
    }

    float rho0_e = is_arc ? ((sec_kind == 0u || in_wedge) ? float(length(float2(qr0, py))) : rho) : rho;
    float rho1_e = is_arc ? ((sec_kind == 0u || in_wedge) ? float(length(float2(qr1, py))) : rho) : rho;
    float z_d0 = is_arc ? d_cap0 : (pz + half_len);
    float z_d1 = is_arc ? d_cap1 : (pz - half_len);
    float opp0 = is_arc ? d_cap1 : (pz - half_len);
    float opp1 = is_arc ? d_cap0 : (-half_len - pz);

    if (cap_s != 1u) {
        float rc0 = (cap_s == 2u && has_rib) ? max(0.05f * r0, r0 - A_eff) : r0;
        float d_c0 = float(length(float2(rho0_e, z_d0))) - rc0;
        if (cap_e == 1u) d_c0 = max(d_c0, opp0);
        d_trunk = min(d_trunk, d_c0);
    }
    if (cap_e != 1u) {
        float rc1 = (cap_e == 2u && has_rib) ? max(0.05f * r1, r1 - A_eff) : r1;
        float d_c1 = float(length(float2(rho1_e, z_d1))) - rc1;
        if (cap_s == 1u) d_c1 = max(d_c1, opp1);
        d_trunk = min(d_trunk, d_c1);
    }
    return d_trunk;
}

// Smooth, tapered, or corrugated tube/pipe segment along Z in [-half_len, +half_len].
SDF_INLINE float sdf_tube_seg(float3 p, float half_len_in, float r0_in, float r1_in, float aspect,
                              float rib_period, float rib_amp, float s_start, float packed_flags) {
    return sdf_tube_common_with_rho(false, p, half_len_in, r0_in, r1_in, aspect, rib_period, rib_amp, s_start, packed_flags, false, 0.0f);
}

// G1 Toroidal bend arc in XZ plane centered at origin.
SDF_INLINE float sdf_tube_arc(float3 p, float bend_r_in, float half_angle_in, float r0_in, float r1_in,
                              float aspect, float rib_period, float rib_amp, float flags_phase) {
    return sdf_tube_common_with_rho(true, p, bend_r_in, half_angle_in, r0_in, r1_in, aspect, rib_period, rib_amp, flags_phase, false, 0.0f);
}

// ============================================================================
// P-033.2: Analytical O(1) PolygonPrism (20), ProfileSweep (21), and Superellipsoid
// ============================================================================

// Exact 1-Lipschitz 2D Euclidean SDF to regular n-gon (star=0) or n-pointed star (star in [0, 0.92]),
// oriented with outer apex at (0, +R), centered at (0, 0). O(1), zero loops.
SDF_INLINE float sdf_star_poly_2d(float px, float py, float R_in, float n_in, float star_in) {
    float R = max(R_in, 0.0f);
    if (R <= 1e-6f) {
        return float(length(float2(px, py)));
    }
    float n = clamp(floor(n_in + 0.5f), 3.0f, 64.0f);
    float s = clamp(star_in, 0.0f, 0.92f);
    float pi = 3.1415926535897932f;
    float an = pi / n;
    float bn = 2.0f * an;
    float ca = cos(an);
    float sa = sin(an);
    float r_mid = R * ca * (1.0f - s);

    float r_xy = float(length(float2(px, py)));
    float qx = 0.0f;
    float qy = 0.0f;
    if (r_xy > 1e-12f) {
        float ang = atan2(abs(px), py);
        float m = ang - bn * floor(ang / bn + 0.5f);
        float th = abs(m);
        qx = r_xy * sin(th);
        qy = r_xy * cos(th);
    }

    float bx = r_mid * sa;
    float by = r_mid * ca;
    float ex = bx;
    float ey = by - R;
    float d0x = qx;
    float d0y = qy - R;
    float ee = ex * ex + ey * ey;
    float h = (ee > 1e-20f) ? clamp((d0x * ex + d0y * ey) / ee, 0.0f, 1.0f) : 0.0f;
    float rx = d0x - ex * h;
    float ry = d0y - ey * h;
    float dist = sqrt(max(rx * rx + ry * ry, 0.0f));
    float sgn = (d0x * ey - d0y * ex > 0.0f) ? -1.0f : 1.0f;
    return sgn * dist;
}

// Extruded/Cone/Revolved/Torus Star-Polygon Prism (20):
// v = [r_bot, r_top, depth_or_major, n_sides, star_pct, rounding, mode(0=Extrude,1=Revolve,2=Torus), unused].
SDF_INLINE float sdf_polygon_prism_z(float3 p, float r_bot_in, float r_top_in, float depth_or_major,
                                     float n_sides, float star_pct, float rounding, float mode_in) {
    int mode = int(floor(clamp(mode_in, 0.0f, 2.0f) + 0.5f));
    bool is_extrude = (mode == 0);
    float r_a = max(r_bot_in, 0.0f);
    float r_b = is_extrude ? max(r_top_in, 0.0f) : r_a;
    float hz = max(0.5f * depth_or_major, 1e-5f);
    float dr_raw = r_b - r_a;
    float full_h = 2.0f * hz;
    float steep = (is_extrude && full_h > 1e-5f) ? ((float(length(float2(full_h, dr_raw))) + abs(dr_raw)) / full_h) : 1.0f;
    float bot_f = (dr_raw >= 0.0f) ? (1.0f / max(steep, 1.0f)) : steep;
    float top_f = (dr_raw >= 0.0f) ? steep : (1.0f / max(steep, 1.0f));
    float max_rr_r = max(r_a / max(bot_f, 1e-4f), r_b / max(top_f, 1e-4f));
    float rr = is_extrude ? clamp(rounding, 0.0f, min(max_rr_r, hz))
                          : clamp(rounding, 0.0f, r_a);

    float ra_in = max(r_a - rr * bot_f, 0.0f);
    float rb_in = max(r_b - rr * top_f, 0.0f);
    float h_in = max(hz - rr, 0.0f);
    float dr = rb_in - ra_in;
    float span = 2.0f * h_in;
    float slope = (is_extrude && span > 1e-5f) ? (abs(dr) / span) : 0.0f;
    float cos_a = 1.0f / sqrt(1.0f + slope * slope);

    float z_cl = clamp(float(p.z), -h_in, h_in);
    float u_z = (span > 1e-5f) ? clamp((z_cl + h_in) / span, 0.0f, 1.0f) : 0.0f;
    float r_eval = is_extrude ? (ra_in + dr * u_z) : ra_in;

    float2 q2 = is_extrude ? float2(p.x, p.y)
                           : float2(float(length(p.xy)) - max(depth_or_major, 0.0f), float(p.z));
    float d2 = cos_a * sdf_star_poly_2d(float(q2.x), float(q2.y), r_eval, n_sides, star_pct);
    if (!is_extrude) {
        return d2 - rr;
    }
    float dz = abs(float(p.z)) - h_in;
    return min(max(d2, dz), 0.0f) + float(length(float2(max(d2, 0.0f), max(dz, 0.0f)))) - rr;
}

// Exact 1-Lipschitz 2D Euclidean SDF for rectangle [-hx,+hx]x[-hy,+hy] with 45-degree corner chamfer ch
// and separate 2D corner rounding round_xy (both inscribed inside [hx, hy]).
SDF_INLINE float sdf_chamfer_rect_2d(float px, float py, float hx_in, float hy_in, float ch_in, float r2d_in) {
    float hx = max(hx_in, 0.0f);
    float hy = max(hy_in, 0.0f);
    float r2d = clamp(r2d_in, 0.0f, min(hx, hy));
    float ax = max(hx - r2d, 0.0f);
    float ay = max(hy - r2d, 0.0f);
    float c = clamp(ch_in, 0.0f, min(ax, ay));
    float dx = abs(px) - ax;
    float dy = abs(py) - ay;
    if (c <= 1e-6f) {
        return min(max(dx, dy), 0.0f) + float(length(float2(max(dx, 0.0f), max(dy, 0.0f)))) - r2d;
    }
    float u = max(dx, dy);
    float v = min(dx, dy);
    float d_in = 0.0f;
    if (u - v < c) {
        float diag = (u + v + c) * 0.7071067811865475f;
        d_in = (u + v + c >= 0.0f) ? diag : max(u, diag);
    } else if (v <= -c) {
        d_in = u;
    } else {
        d_in = sqrt(max(u * u + (v + c) * (v + c), 0.0f));
    }
    return d_in - r2d;
}

// Unified 2D Profile Sweep (21): Extrude/Taper, Revolve, and Torus across ChamferRect(0), TriQuad(1), RhombusKite(2).
// Keeps 2D profile calls single-site for DXC shader compactness.
SDF_INLINE float sdf_profile_sweep_eval(float3 p, float p0, float p1, float p2, float p3,
                                        float p4, float p5, float p6, float p7) {
    unsigned int flags = (unsigned int)(floor(max(p7, 0.0f) + 0.5f));
    unsigned int sweep_mode = flags & 3u;
    unsigned int subkind = (flags >> 2) & 3u;
    bool is_extrude = (sweep_mode == 0u);

    float R_maj = (subkind == 1u) ? max(p4, 0.0f) : max(p2, 0.0f);
    float2 q2 = is_extrude ? float2(p.x, p.y) : float2(float(length(p.xy)) - R_maj, float(p.z));

    float hz = is_extrude ? max((subkind == 1u) ? p4 : p2, 1e-5f) : 1.0f;
    float rr3 = 0.0f;
    if (subkind == 0u) {
        float lim = is_extrude ? min(min(p0, p1), hz) : min(p0, p1);
        rr3 = clamp(p4, 0.0f, max(lim, 0.0f));
    } else if (subkind == 1u) {
        rr3 = max(p5, 0.0f);
    } else {
        float hx_r = max(p0, 1e-6f);
        float hy_r = max(p1, 1e-6f);
        float ym_r = clamp(p3, -0.95f * hy_r, 0.95f * hy_r);
        float L0 = float(length(float2(hx_r, hy_r + ym_r)));
        float L1 = float(length(float2(hx_r, hy_r - ym_r)));
        float r2d_max = (2.0f * hy_r * hx_r) / max(L0 + L1, 1e-6f);
        rr3 = clamp(p4, 0.0f, min(r2d_max, is_extrude ? hz : r2d_max));
    }

    float cone = clamp((subkind == 1u) ? p6 : p5, 0.0f, 1.0f);
    float h_in = (subkind == 1u) ? hz : max(hz - rr3, 0.0f);
    float span = 2.0f * h_in;
    float z_cl = clamp(float(p.z), -h_in, h_in);
    float u_z = (is_extrude && cone > 1e-4f && span > 1e-5f)
        ? clamp((z_cl + h_in) / span, 0.0f, 1.0f) : 0.0f;

    float d2 = 0.0f;
    float cos_a = 1.0f;
    if (subkind == 0u) {
        float full_h = 2.0f * hz;
        float r_b_max = max(p0, p1);
        float dr_x = -p0 * cone;
        float dr_y = -p1 * cone;
        float dr_m = max(abs(dr_x), abs(dr_y));
        float steep_x = (is_extrude && full_h > 1e-5f) ? ((float(length(float2(full_h, dr_x))) + abs(dr_x)) / full_h) : 1.0f;
        float steep_y = (is_extrude && full_h > 1e-5f) ? ((float(length(float2(full_h, dr_y))) + abs(dr_y)) / full_h) : 1.0f;
        float hx_a = max(p0 - rr3 * steep_x, 0.0f);
        float hy_a = max(p1 - rr3 * steep_y, 0.0f);
        float hx_b = max(p0 * (1.0f - cone) - rr3 / max(steep_x, 1.0f), 0.0f);
        float hy_b = max(p1 * (1.0f - cone) - rr3 / max(steep_y, 1.0f), 0.0f);
        float hx_z = hx_a + (hx_b - hx_a) * u_z;
        float hy_z = hy_a + (hy_b - hy_a) * u_z;
        float frac = (r_b_max > 1e-5f) ? clamp(1.0f - cone * u_z, 0.0f, 1.0f) : 1.0f;
        float ch_z = clamp(p3 * frac, 0.0f, min(hx_z, hy_z));
        float r2_z = clamp(p6 * frac, 0.0f, min(hx_z, hy_z));
        if (is_extrude && cone > 1e-4f && span > 1e-5f) {
            float slope = float(length(float2(hx_b - hx_a, hy_b - hy_a))) / span;
            cos_a = 1.0f / sqrt(1.0f + slope * slope);
        }
        d2 = cos_a * sdf_chamfer_rect_2d(float(q2.x), float(q2.y), hx_z, hy_z, ch_z, r2_z);
    } else if (subkind == 1u) {
        float s_bot = 1.0f;
        float s_top = max(1.0f - cone, 0.0f);
        float sz = s_bot + (s_top - s_bot) * u_z;
        if (sz <= 1e-5f) {
            d2 = float(length(q2));
        } else {
            d2 = sdf_tri_quad_2d(float(q2.x), float(q2.y), p0 * sz, p1 * sz, p2 * sz, p3 * sz);
        }
        if (is_extrude && cone > 1e-4f && span > 1e-5f) {
            float max_w = max(p0, abs(p2) + p1);
            float r_lip = float(length(float2(max_w, p3))) * cone;
            float slope = r_lip / span;
            cos_a = 1.0f / sqrt(1.0f + slope * slope);
        }
        d2 = cos_a * d2;
    } else {
        float rx_a = max(p0, 1e-5f);
        float hy_a = max(p1, 1e-5f);
        float ym_a = clamp(p3, -0.95f * hy_a, 0.95f * hy_a);
        float sz = 1.0f - cone * u_z;
        if (is_extrude && cone > 1e-4f && span > 1e-5f) {
            float r_lip = float(length(float2(rx_a, hy_a))) * cone;
            float slope = r_lip / span;
            cos_a = 1.0f / sqrt(1.0f + slope * slope);
        }
        float r_need = rr3 / max(cos_a, 0.1f);
        if (sz * rx_a <= 1e-5f || sz * hy_a <= 1e-5f) {
            d2 = cos_a * float(length(q2)) + (rr3 - r_need) * cos_a;
        } else {
            float r_loc = min(r_need, sz * rr3);
            d2 = cos_a * (sdf_rhombus_kite_2d(float(q2.x), float(q2.y), rx_a * sz, hy_a * sz, ym_a * sz, r_loc) + (r_need - r_loc));
        }
    }

    if (!is_extrude) {
        return d2 - rr3;
    }
    float dz = abs(float(p.z)) - h_in;
    return min(max(d2, dz), 0.0f) + float(length(float2(max(d2, 0.0f), max(dz, 0.0f)))) - rr3;
}

// 1-Lipschitz Superellipsoid SDF supporting power in [0.5, 8.0] (power == 2 -> ellipsoid).
SDF_INLINE float sdf_superellipsoid(float3 p, float3 radii_in, float power_in) {
    float e = clamp(power_in, 0.5f, 8.0f);
    float3 r = max(radii_in, float3(1e-5f, 1e-5f, 1e-5f));
    float min_r = min(float(r.x), min(float(r.y), float(r.z)));
    float qx = abs(float(p.x)) / float(r.x);
    float qy = abs(float(p.y)) / float(r.y);
    float qz = abs(float(p.z)) / float(r.z);
    float m = max(qx, max(qy, qz));
    if (m <= 1e-6f) {
        return -min_r;
    }
    float ux = qx / m;
    float uy = qy / m;
    float uz = qz / m;
#ifndef __cplusplus
    float sx = (ux > 1e-7f) ? exp2(e * log2(ux)) : 0.0f;
    float sy = (uy > 1e-7f) ? exp2(e * log2(uy)) : 0.0f;
    float sz = (uz > 1e-7f) ? exp2(e * log2(uz)) : 0.0f;
    float s = sx + sy + sz;
    float g = m * exp2((1.0f / e) * log2(max(s, 1.0f)));
#else
    float sx = (ux > 1e-7f) ? pow(ux, e) : 0.0f;
    float sy = (uy > 1e-7f) ? pow(uy, e) : 0.0f;
    float sz = (uz > 1e-7f) ? pow(uz, e) : 0.0f;
    float s = sx + sy + sz;
    float g = m * pow(max(s, 1.0f), 1.0f / e);
#endif

    // Algebraically: uh_i^(e-1) == (uh_i^e) / uh_i == (s_i / s) / uh_i — zero extra pow() calls!
    float inv_g = 1.0f / max(g, 1e-6f);
    float inv_s = 1.0f / max(s, 1.0f);
    float hx = qx * inv_g;
    float hy = qy * inv_g;
    float hz = qz * inv_g;
    float dgx = (hx > 1e-4f) ? ((sx * inv_s) / (hx * float(r.x))) : 0.0f;
    float dgy = (hy > 1e-4f) ? ((sy * inv_s) / (hy * float(r.y))) : 0.0f;
    float dgz = (hz > 1e-4f) ? ((sz * inv_s) / (hz * float(r.z))) : 0.0f;
    float lg = sqrt(max(dgx * dgx + dgy * dgy + dgz * dgz, 1e-12f));
    if (g < 1.0f) {
        float w_in = clamp(1.0f - g, 0.0f, 1.0f);
        float lg_center = max(lg, 1.0f / max(min_r, 1e-5f));
        lg = lg + w_in * (lg_center - lg);
    }
    float d_raw = (g - 1.0f) / lg;
    float c_lip = (e >= 2.0f)
        ? clamp(0.90f / (1.0f + 0.08f * (e - 2.0f)), 0.50f, 0.90f)
        : clamp(0.45f + 0.35f * e, 0.50f, 0.85f);
    return max(d_raw * c_lip, -min_r);
}

SDF_INLINE float sdf_gear_seg_dist_2d(float px, float py, float ax, float ay, float bx, float by) {
    float dx = bx - ax;
    float dy = by - ay;
    float dd = max(dx * dx + dy * dy, 1e-12f);
    float t = clamp(((px - ax) * dx + (py - ay) * dy) / dd, 0.0f, 1.0f);
    float ex = px - (ax + t * dx);
    float ey = py - (ay + t * dy);
    return sqrt(max(ex * ex + ey * ey, 0.0f));
}

SDF_INLINE float sdf_gear_box_2d(float px, float py, float hx, float hy) {
    float qx = abs(px) - hx;
    float qy = abs(py) - hy;
    float ox = max(qx, 0.0f), oy = max(qy, 0.0f);
    return sqrt(max(ox * ox + oy * oy, 0.0f)) + min(max(qx, qy), 0.0f);
}

// Analytical O(1) 1-Lipschitz Gear SDF (Spur/Helical=0, InternalRing=1, Rack=2, Herringbone=3).
// v[0]=r_pitch (or pitch_mm for Rack), v[1]=thickness_z, v[2]=tooth_height,
// v[3]=pressure_angle_rad, v[4]=bevel_3d_mm, v[5]=helix_k, v[6]=aux_r, v[7]=packed_bits.
SDF_INLINE float sdf_gear_eval(float3 p, const float v[8]) {
    const float pi = 3.1415926535897932f;
    unsigned int bits = (unsigned int)(floor(max(v[7], 0.0f) + 0.5f));
    unsigned int N = clamp(bits & 127u, 4u, 96u);
    unsigned int kind = (bits >> 7u) & 3u;
    unsigned int profile = (bits >> 9u) & 1u;
    unsigned int tr_q = (bits >> 10u) & 63u;
    unsigned int ar_q = (bits >> 16u) & 63u;

    float add_ratio = (ar_q == 0u) ? (1.0f / 2.25f) : (0.15f + 0.70f * float(ar_q) / 63.0f);
    float p0 = max(v[0], 0.05f);
    float hz = 0.5f * max(v[1], 0.02f);
    float H = max(v[2], 0.02f);
    float pa = clamp(v[3], 0.05f, 0.70f);
    float cos_pa = max(cos(pa), 1e-4f);
    float tan_pa = sin(pa) / cos_pa;
    float helix_k = v[5];
    float aux_r = max(v[6], 0.0f);
    float add_h = H * add_ratio;
    float ded_h = H - add_h;
    float tr_norm = float(tr_q) / 63.0f;

    float px = float(p.x);
    float py = float(p.y);
    float pz = float(p.z);

    if (kind == 2u) {
        float P = p0;
        float half_len = 0.5f * float(N) * P;
        float back_h = max(aux_r, 0.1f * P);
        float y_top = add_h;
        float y_bot = -ded_h;
        float y_back = -ded_h - back_h;
        float w_p = 0.245f * P;
        float bev = clamp(v[4], 0.0f, min(0.45f * hz, 0.30f * min(w_p, min(H, back_h))));
        float hz_in = max(hz - bev, 0.0f);
        float z_tw = clamp(pz, -hz_in, hz_in);
        float px_s = px - helix_k * z_tw;
        float cos_beta = 1.0f / sqrt(1.0f + helix_k * helix_k);

        float w_t_off = clamp(w_p - add_h * tan_pa, 0.02f * P, 0.45f * P);
        float w_r_off = clamp(w_p + ded_h * tan_pa, w_t_off + 1e-4f, 0.485f * P);
        float r_tr = tr_norm * 0.28f * min(H, w_t_off);
        float ax_tip = max(w_t_off - r_tr, 0.005f * P);
        float ax_root = clamp(w_r_off - r_tr, ax_tip + 1e-4f, 0.49f * P);
        float ay_tip = y_top - r_tr;
        float ay_root = y_bot - r_tr;

        float u = px_s - P * floor(px_s / P + 0.5f);
        float ax = abs(u);
        float d_tip = (ax <= ax_tip) ? abs(py - ay_tip) : sqrt(max((ax - ax_tip) * (ax - ax_tip) + (py - ay_tip) * (py - ay_tip), 0.0f));
        float d_root = (ax >= ax_root) ? abs(py - ay_root) : sqrt(max((ax - ax_root) * (ax - ax_root) + (py - ay_root) * (py - ay_root), 0.0f));
        float d_flank = sdf_gear_seg_dist_2d(ax, py, ax_tip, ay_tip, ax_root, ay_root);
        float d_min = min(d_flank, min(d_tip, d_root));

        bool inside = false;
        if (py <= ay_root) {
            inside = true;
        } else if (py < ay_tip) {
            float t_y = (py - ay_tip) / min(ay_root - ay_tip, -1e-6f);
            float w_at = ax_tip + (ax_root - ax_tip) * t_y;
            inside = (ax <= w_at);
        }
        float d_tooth_2d = (inside ? -d_min : d_min) - r_tr;
        float y_mid = 0.5f * (y_top + y_back);
        float hy_box = 0.5f * (y_top - y_back);
        float d_box_in = sdf_gear_box_2d(px, py - y_mid, max(half_len - bev, 0.0f), max(hy_box - bev, 0.0f));
        float d_2d_in = max(cos_beta * d_tooth_2d + bev, d_box_in);
        float d_z = abs(pz) - hz_in;
        float ox = max(d_2d_in, 0.0f), oz = max(d_z, 0.0f);
        return min(max(d_2d_in, d_z), 0.0f) + sqrt(max(ox * ox + oz * oz, 0.0f)) - bev;
    }

    bool is_internal = (kind == 1u);
    bool is_herringbone = (kind == 3u);
    float r_tip = is_internal ? max(p0 - add_h, 0.12f * p0) : (p0 + add_h);
    float r_root = is_internal ? (p0 + ded_h) : max(p0 - ded_h, 0.12f * p0);
    float r_outer = is_internal ? max(aux_r, r_root + 0.10f * p0) : r_tip;
    float r_bore = (!is_internal && aux_r > 1e-4f) ? min(aux_r, max(r_root - 0.05f * p0, 0.02f * p0)) : 0.0f;

    float half_sec = pi / float(N);
    float sec = 2.0f * half_sec;
    float phi_p = 0.49f * half_sec;
    float tooth_arc = p0 * half_sec;
    float bev = clamp(v[4], 0.0f, min(0.45f * hz, 0.30f * min(H, tooth_arc)));
    float r_tr = tr_norm * 0.24f * min(H, tooth_arc);
    float hz_in = max(hz - bev, 0.0f);

    float z_tw = is_herringbone ? clamp(abs(pz), 0.0f, hz_in) : clamp(pz, -hz_in, hz_in);
    float rho = sqrt(max(px * px + py * py, 0.0f));
    float ang_raw = (rho > 1e-8f) ? atan2(py, px) : 0.0f;
    float ang = ang_raw - helix_k * z_tw;
    float u = ang - sec * floor(ang / sec + 0.5f);
    float phi = abs(u);
    float qx = rho * cos(phi);
    float qy = rho * sin(phi);

    float r_hi = is_internal ? (r_root + r_tr) : max(r_tip - r_tr, 0.06f * p0);
    float r_lo = is_internal ? (r_tip + r_tr) : max(r_root - r_tr, 0.05f * p0);
    if (r_hi < r_lo + 1e-4f) r_hi = r_lo + 1e-4f;

    float r_b = p0 * cos_pa;
    float g_p = sqrt(max((p0 / max(r_b, 1e-4f)) * (p0 / max(r_b, 1e-4f)) - 1.0f, 0.0f));
    float inv_p = g_p - atan(g_p);

    float rk[4], pk[4], xk[4], yk[4];
    for (int k = 0; k < 4; ++k) {
        float t = float(k) / 3.0f;
        float rk_raw = (is_internal ? r_root : r_tip) + ((is_internal ? r_tip : r_root) - (is_internal ? r_root : r_tip)) * t;
        float rk_ev = r_hi + (r_lo - r_hi) * t;
        float phi_base = phi_p;
        if (profile == 0u) {
            if (!is_internal) {
                if (rk_raw >= r_b) {
                    float gg = sqrt(max((rk_raw / max(r_b, 1e-4f)) * (rk_raw / max(r_b, 1e-4f)) - 1.0f, 0.0f));
                    phi_base = phi_p + (inv_p - (gg - atan(gg)));
                } else {
                    phi_base = phi_p + inv_p + (r_b - rk_raw) * 0.35f / max(rk_raw, 0.5f * r_b);
                }
            } else {
                if (rk_raw >= r_b) {
                    float gg = sqrt(max((rk_raw / max(r_b, 1e-4f)) * (rk_raw / max(r_b, 1e-4f)) - 1.0f, 0.0f));
                    phi_base = phi_p + ((gg - atan(gg)) - inv_p);
                } else {
                    phi_base = phi_p - inv_p - (r_b - rk_raw) * 0.35f / max(rk_raw, 0.5f * r_b);
                }
            }
        } else {
            float dir = is_internal ? 1.0f : -1.0f;
            phi_base = phi_p + dir * (rk_raw - p0) * tan_pa / max(rk_raw, 0.2f * p0);
        }
        float phi_cl = clamp(phi_base - r_tr / max(rk_ev, 0.1f * p0), 0.01f * half_sec, 0.97f * half_sec);
        rk[k] = rk_ev;
        pk[k] = phi_cl;
        xk[k] = rk_ev * cos(phi_cl);
        yk[k] = rk_ev * sin(phi_cl);
    }

    bool on_hi_arc = is_internal ? (phi >= pk[0]) : (phi <= pk[0]);
    bool on_lo_arc = is_internal ? (phi <= pk[3]) : (phi >= pk[3]);
    float d_hi = on_hi_arc ? abs(rho - rk[0]) : sqrt(max((qx - xk[0]) * (qx - xk[0]) + (qy - yk[0]) * (qy - yk[0]), 0.0f));
    float d_lo = on_lo_arc ? abs(rho - rk[3]) : sqrt(max((qx - xk[3]) * (qx - xk[3]) + (qy - yk[3]) * (qy - yk[3]), 0.0f));
    float d_s0 = sdf_gear_seg_dist_2d(qx, qy, xk[0], yk[0], xk[1], yk[1]);
    float d_s1 = sdf_gear_seg_dist_2d(qx, qy, xk[1], yk[1], xk[2], yk[2]);
    float d_s2 = sdf_gear_seg_dist_2d(qx, qy, xk[2], yk[2], xk[3], yk[3]);
    float d_min = min(min(d_s0, d_s1), min(d_s2, min(d_hi, d_lo)));

    bool inside = false;
    if (rho >= rk[0]) {
        inside = is_internal;
    } else if (rho <= rk[3]) {
        inside = !is_internal;
    } else {
        int seg_i = (rho >= rk[1]) ? 0 : ((rho >= rk[2]) ? 1 : 2);
        float ax_s = xk[seg_i], ay_s = yk[seg_i];
        float bx_s = xk[seg_i + 1], by_s = yk[seg_i + 1];
        float cr = (qx - ax_s) * (by_s - ay_s) - (qy - ay_s) * (bx_s - ax_s);
        inside = (cr <= 0.0f);
    }
    float d_tooth_2d = (inside ? -d_min : d_min) - r_tr;

    float r_hlx = min(rho, r_outer);
    float slope_hlx = r_hlx * helix_k;
    float cos_beta = 1.0f / sqrt(1.0f + slope_hlx * slope_hlx);
    float d_teeth_3d = cos_beta * d_tooth_2d;

    float d_2d_raw = d_teeth_3d;
    if (is_internal) {
        d_2d_raw = max(d_teeth_3d, rho - r_outer);
    } else {
        d_2d_raw = max(d_teeth_3d, rho - r_tip);
        if (r_bore > 1e-4f) {
            d_2d_raw = max(d_2d_raw, r_bore - rho);
        }
    }

    float d_2d_in = d_2d_raw + bev;
    float d_z = abs(pz) - hz_in;
    float ox = max(d_2d_in, 0.0f), oz = max(d_z, 0.0f);
    return min(max(d_2d_in, d_z), 0.0f) + sqrt(max(ox * ox + oz * oz, 0.0f)) - bev;
}

// ============================================================================
// BOOLEAN OPERATIONS
// ============================================================================

// Union (min)
SDF_INLINE float sdf_union(float d1, float d2) {
    return min(d1, d2);
}

// Subtraction (d1 - d2)
SDF_INLINE float sdf_subtract(float d1, float d2) {
    return max(d1, -d2);
}

// Intersection
SDF_INLINE float sdf_intersect(float d1, float d2) {
    return max(d1, d2);
}

// Полиномиальное сглаживание с конечной шириной перехода.
SDF_INLINE float sdf_smooth_union(float d1, float d2, float k) {
    float gap = abs(d1 - d2);
    if (k <= 0.0f || gap >= k) return sdf_union(d1, d2);
    float h = (k - gap) / k;
    return min(d1, d2) - h * h * k * 0.25f;
}

// Smooth subtraction
SDF_INLINE float sdf_smooth_subtract(float d1, float d2, float k) {
    // A минус B — это плавный максимум расстояний A и −B.
    if (k <= 0.0f || abs(d1 + d2) >= k) return sdf_subtract(d1, d2);
    return -sdf_smooth_union(-d1, d2, k);
}

// Smooth intersection
SDF_INLINE float sdf_smooth_intersect(float d1, float d2, float k) {
    float gap = abs(d1 - d2);
    if (k <= 0.0f || gap >= k) return sdf_intersect(d1, d2);
    float h = (k - gap) / k;
    return max(d1, d2) + h * h * k * 0.25f;
}

// ============================================================================
// DOMAIN OPERATIONS
// ============================================================================

// Translate: moves shape by offset
SDF_INLINE float3 sdf_translate(float3 p, float3 offset) {
    return p - offset;
}

// Rotate around Y axis by angle (radians)
SDF_INLINE float3 sdf_rotate_y(float3 p, float angle) {
    float c = cos(angle);
    float s = sin(angle);
    float2 xz = float2(
        p.x * c - p.z * s,
        p.x * s + p.z * c
    );
    return float3(xz.x, p.y, xz.y);
}

// Scale: uniform scaling (distance must be divided by scale after)
SDF_INLINE float3 sdf_scale(float3 p, float s) {
    return p / s;
}

// Mirror across plane (e.g., float3(1,0,0) mirrors X)
SDF_INLINE float3 sdf_mirror(float3 p, float3 plane_normal) {
    return p - 2.0f * min(float(dot(p, plane_normal)), 0.0f) * plane_normal;
}

#undef SDF_INLINE
#undef SDF_LOOP
#endif // SDF_CORE_HLSLI
