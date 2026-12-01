#ifndef SDF_SODERLUND_CELL_HLSLI
#define SDF_SODERLUND_CELL_HLSLI

struct Poly3 {
    float k0, k1, k2, k3, k4, k5, k6, k7;
};

struct CellResult {
    bool hit;
    bool solidFace;
    float u;
    float3 localPos;
};

inline Poly3 make_poly3(const float c[8]) {
    Poly3 poly;
    poly.k0 = c[0];
    poly.k1 = c[1] - c[0];
    poly.k2 = c[2] - c[0];
    poly.k3 = c[4] - c[0];
    poly.k4 = c[3] - c[1] - c[2] + c[0];
    poly.k5 = c[5] - c[1] - c[4] + c[0];
    poly.k6 = c[6] - c[2] - c[4] + c[0];
    poly.k7 = c[7] - c[3] - c[5] - c[6] + c[1] + c[2] + c[4] - c[0];
    return poly;
}

inline float eval_trilinear(Poly3 poly, float3 p) {
    precise float x = p.x, y = p.y, z = p.z;
    precise float zy = mad(poly.k7, x, poly.k6);
    precise float zTerm = mad(zy, y, mad(poly.k5, x, poly.k3));
    precise float yTerm = mad(mad(poly.k4, x, poly.k2), y, mad(poly.k1, x, poly.k0));
    return mad(zTerm, z, yTerm);
}

inline float3 eval_trilinear_grad(Poly3 poly, float3 p) {
    precise float x = p.x, y = p.y, z = p.z;
    precise float gx = mad(mad(poly.k7, z, poly.k4), y, mad(poly.k5, z, poly.k1));
    precise float gy = mad(mad(poly.k7, z, poly.k4), x, mad(poly.k6, z, poly.k2));
    precise float gz = mad(mad(poly.k7, y, poly.k5), x, mad(poly.k6, y, poly.k3));
    return float3(gx, gy, gz);
}

inline float eval_cubic(float c3, float c2, float c1, float c0, float u) {
    precise float t = u;
    return mad(t, mad(t, mad(t, c3, c2), c1), c0);
}

inline float eval_cubic_deriv(float c3, float c2, float c1, float u) {
    precise float t = u;
    return mad(t, mad(t, 3.0f * c3, 2.0f * c2), c1);
}

inline float solve_monotonic_bracket(float c3, float c2, float c1, float c0,
                                     float ua, float ub, float fa, float fb) {
    float lo = ua;
    float hi = ub;
    float flo = fa;
    float fhi = fb;
    const float denomInit = fhi - flo;
    float u = abs(denomInit) > 1e-12f
        ? clamp(lo - flo * (hi - lo) / denomInit, lo, hi)
        : 0.5f * (lo + hi);

    [unroll]
    for (uint iter = 0u; iter < 6u; ++iter) {
        const float fu = eval_cubic(c3, c2, c1, c0, u);
        if (abs(fu) <= 1e-6f || (hi - lo) <= 1e-6f) return u;
        if (fu > 0.0f) {
            lo = u;
            flo = fu;
        } else {
            hi = u;
            fhi = fu;
        }
        const float df = eval_cubic_deriv(c3, c2, c1, u);
        float nextU = abs(df) > 1e-8f ? (u - fu / df) : 0.5f * (lo + hi);
        if (nextU <= lo || nextU >= hi || !isfinite(nextU)) {
            nextU = 0.5f * (lo + hi);
        }
        u = nextU;
    }
    return 0.5f * (lo + hi);
}

inline CellResult intersect_cell_fp32(const float c[8], float3 a, float3 b,
                                      bool fromVoid, inout bool inAir,
                                      bool allowVoidSolid, bool seamGuard) {
    CellResult res;
    res.hit = false;
    res.solidFace = false;
    res.u = 0.0f;
    res.localPos = a;

    const Poly3 poly = make_poly3(c);
    const float3 d = b - a;
    precise float c0 = eval_trilinear(poly, a);
    precise float fEnd = eval_trilinear(poly, b);

    if (c0 <= 0.0f) {
        if (fromVoid && allowVoidSolid) {
            res.hit = true;
            res.solidFace = (c0 < -1e-4f);
            res.u = 0.0f;
            res.localPos = a;
            return res;
        }
        if (inAir && (seamGuard || c0 >= -1e-3f)) {
            res.hit = true;
            res.solidFace = false;
            res.u = 0.0f;
            res.localPos = a;
            return res;
        }
        inAir = false;
    } else {
        inAir = true;
    }

    const float3 gradA = eval_trilinear_grad(poly, a);
    precise float c1 = dot(d, gradA);
    precise float c2 = mad(d.x * d.y, mad(poly.k7, a.z, poly.k4),
                       mad(d.x * d.z, mad(poly.k7, a.y, poly.k5),
                           d.y * d.z * mad(poly.k7, a.x, poly.k6)));
    precise float c3 = poly.k7 * (d.x * d.y * d.z);

    float segs[4];
    uint segCount = 1u;
    segs[0] = 0.0f;

    if (abs(c3) > 1e-6f) {
        precise float disc = mad(-3.0f * c3, c1, c2 * c2);
        if (disc > 0.0f) {
            const float s = sqrt(disc);
            const float q = -(c2 + (c2 >= 0.0f ? s : -s));
            if (abs(q) > 0.0f) {
                const float r0 = q / (3.0f * c3);
                const float r1 = c1 / q;
                const float rLo = min(r0, r1);
                const float rHi = max(r0, r1);
                if (rLo > 0.0f && rLo < 1.0f) segs[segCount++] = rLo;
                if (rHi > 0.0f && rHi < 1.0f && rHi > rLo + 1e-6f) segs[segCount++] = rHi;
            }
        }
    } else if (abs(c2) > 1e-6f) {
        const float r = -c1 / (2.0f * c2);
        if (r > 0.0f && r < 1.0f) segs[segCount++] = r;
    }
    segs[segCount] = 1.0f;

    static const float quantTol = 0.5f / 32767.0f;

    float ua = 0.0f;
    float fa = c0;
    for (uint s = 0u; s < segCount; ++s) {
        const float ub = segs[s + 1u];
        const float fb = (s + 1u == segCount) ? fEnd : eval_cubic(c3, c2, c1, c0, ub);

        if (!inAir) {
            if (fb > 0.0f) {
                inAir = true;
            }
            ua = ub;
            fa = fb;
            continue;
        }

        if (fa > 0.0f && fb <= 0.0f) {
            const float u = solve_monotonic_bracket(c3, c2, c1, c0, ua, ub, fa, fb);
            res.hit = true;
            res.solidFace = false;
            res.u = u;
            res.localPos = clamp(mad(u, d, a), 0.0f, 1.0f);
            return res;
        }

        if ((s + 1u) < segCount && fb > 0.0f && fa > fb && fb <= quantTol) {
            res.hit = true;
            res.solidFace = false;
            res.u = ub;
            res.localPos = clamp(mad(ub, d, a), 0.0f, 1.0f);
            return res;
        }

        ua = ub;
        fa = fb;
    }

    return res;
}

// Dedicated LOD cell solver with clean fromVoid / seenAir separation:
// - seenAir == true guarantees any c0 <= 0 entry triggers a surface hit (level-invariant, no seam holes).
// - fromVoid && !seenAir prevents false AABB domain walls when allowVoidSolid == false,
//   catching only true boundary zero crossings within quantization tolerance.
inline CellResult intersect_cell_fp32_lod(const float c[8], float3 a, float3 b,
                                          bool fromVoid, inout bool seenAir,
                                          bool allowVoidSolid) {
    CellResult res;
    res.hit = false;
    res.solidFace = false;
    res.u = 0.0f;
    res.localPos = a;

    const Poly3 poly = make_poly3(c);
    const float3 d = b - a;
    precise float c0 = eval_trilinear(poly, a);
    precise float fEnd = eval_trilinear(poly, b);
    static const float quantTol = 0.5f / 32767.0f;
    const float cMax = max(max(max(c[0], c[1]), max(c[2], c[3])),
                           max(max(c[4], c[5]), max(c[6], c[7])));

    if (c0 <= 0.0f) {
        if (fromVoid && allowVoidSolid) {
            res.hit = true;
            res.solidFace = (c0 < -1e-4f);
            res.u = 0.0f;
            res.localPos = a;
            return res;
        }
        if (seenAir || (fromVoid && cMax > 0.0f && c0 >= -quantTol)) {
            res.hit = true;
            res.solidFace = false;
            res.u = 0.0f;
            res.localPos = a;
            return res;
        }
    } else {
        seenAir = true;
    }

    const float3 gradA = eval_trilinear_grad(poly, a);
    precise float c1 = dot(d, gradA);
    precise float c2 = mad(d.x * d.y, mad(poly.k7, a.z, poly.k4),
                       mad(d.x * d.z, mad(poly.k7, a.y, poly.k5),
                           d.y * d.z * mad(poly.k7, a.x, poly.k6)));
    precise float c3 = poly.k7 * (d.x * d.y * d.z);

    float segs[4];
    uint segCount = 1u;
    segs[0] = 0.0f;

    if (abs(c3) > 1e-6f) {
        precise float disc = mad(-3.0f * c3, c1, c2 * c2);
        if (disc > 0.0f) {
            const float s = sqrt(disc);
            const float q = -(c2 + (c2 >= 0.0f ? s : -s));
            if (abs(q) > 0.0f) {
                const float r0 = q / (3.0f * c3);
                const float r1 = c1 / q;
                const float rLo = min(r0, r1);
                const float rHi = max(r0, r1);
                if (rLo > 0.0f && rLo < 1.0f) segs[segCount++] = rLo;
                if (rHi > 0.0f && rHi < 1.0f && rHi > rLo + 1e-6f) segs[segCount++] = rHi;
            }
        }
    } else if (abs(c2) > 1e-6f) {
        const float r = -c1 / (2.0f * c2);
        if (r > 0.0f && r < 1.0f) segs[segCount++] = r;
    }
    segs[segCount] = 1.0f;

    float ua = 0.0f;
    float fa = c0;
    for (uint s = 0u; s < segCount; ++s) {
        const float ub = segs[s + 1u];
        const float fb = (s + 1u == segCount) ? fEnd : eval_cubic(c3, c2, c1, c0, ub);

        if (!seenAir) {
            if (fb > 0.0f) {
                seenAir = true;
            }
            ua = ub;
            fa = fb;
            continue;
        }

        if (fa > 0.0f && fb <= 0.0f) {
            const float u = solve_monotonic_bracket(c3, c2, c1, c0, ua, ub, fa, fb);
            res.hit = true;
            res.solidFace = false;
            res.u = u;
            res.localPos = clamp(mad(u, d, a), 0.0f, 1.0f);
            return res;
        }

        if ((s + 1u) < segCount && fb > 0.0f && fa > fb && fb <= quantTol) {
            res.hit = true;
            res.solidFace = false;
            res.u = ub;
            res.localPos = clamp(mad(ub, d, a), 0.0f, 1.0f);
            return res;
        }

        ua = ub;
        fa = fb;
    }

    return res;
}

inline float3 box_axis_normal(uint axis, int stepVal) {
    float3 n = float3(0.0f, 0.0f, 0.0f);
    if (axis == 0u) n.x = stepVal > 0 ? -1.0f : 1.0f;
    else if (axis == 1u) n.y = stepVal > 0 ? -1.0f : 1.0f;
    else n.z = stepVal > 0 ? -1.0f : 1.0f;
    return n;
}

#endif
