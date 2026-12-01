#ifndef SDF_DISPATCH_HLSLI
#define SDF_DISPATCH_HLSLI
#include "sdf_core.hlsli"

#define SDF_PRIMITIVE_ID(name, value) static const unsigned int sdf_type_##name = value;
#include "../include/sdf_primitive_ids.inc"
#undef SDF_PRIMITIVE_ID

#ifndef SDF_BAKE_BASIC_ONLY
#ifdef SDF_HAS_CONTOURS_BUFFER
inline float sdf_tc_abs(float x) { return (x < 0.0f) ? -x : x; }
inline float sdf_tc_frac_pos(float x) { return x - floor(x); }
inline float3 sdf_tc_cross3(float3 a, float3 b) {
    return float3(
        float(a.y) * float(b.z) - float(a.z) * float(b.y),
        float(a.z) * float(b.x) - float(a.x) * float(b.z),
        float(a.x) * float(b.y) - float(a.y) * float(b.x)
    );
}

// Even-Odd 2D contour SDF shared between Contour2D (22) and TubeCurve Custom2D/Profile (23).
inline float sdf_contour2d_seg_eval(float qx, float qy, unsigned int seg_start, unsigned int seg_count) {
    float d2 = 1.0e20f;
    unsigned int parity = 0u;
#ifndef __cplusplus
    [loop]
#endif
    for (unsigned int i = 0u; i < seg_count; ++i) {
        float4 s = SDF_CONTOUR_LOAD(seg_start + i);
        float ax = float(s.x), ay = float(s.y);
        float bx = float(s.z), by = float(s.w);
        float ex = bx - ax, ey = by - ay;
        float wx = qx - ax, wy = qy - ay;
        float ee = ex * ex + ey * ey;
        float h = (ee > 1.0e-10f) ? clamp((wx * ex + wy * ey) / ee, 0.0f, 1.0f) : 0.0f;
        float rx = wx - ex * h, ry = wy - ey * h;
        d2 = min(d2, rx * rx + ry * ry);
        if ((ay > qy) != (by > qy)) {
            float cx = ax + (qy - ay) * (bx - ax) / (by - ay);
            if (qx < cx) parity ^= 1u;
        }
    }
    return ((parity != 0u) ? -1.0f : 1.0f) * sqrt(max(d2, 0.0f));
}

// Physical 1-Lipschitz 2D SDF to periodic open top profile polyline (with CPU-wrapped t in [-0.5, 1.5]).
// Upward ray parity (+Y) correctly classifies interior points for arbitrary depths and overhangs.
inline float sdf_segment_profile_2d(float u_norm, float dn, float period_phys, float amp_mm,
                                    unsigned int prof_start, unsigned int prof_count) {
    float u_phys = u_norm * period_phys;
    float d2 = 1.0e20f;
    unsigned int parity = 0u;
#ifndef __cplusplus
    [loop]
#endif
    for (unsigned int i = 0u; i < prof_count; ++i) {
        float4 s = SDF_CONTOUR_LOAD(prof_start + i);
        float ax = float(s.x) * period_phys, ay = float(s.y) * amp_mm;
        float bx = float(s.z) * period_phys, by = float(s.w) * amp_mm;
        float ex = bx - ax, ey = by - ay;
        float wx = u_phys - ax, wy = dn - ay;
        float ee = ex * ex + ey * ey;
        float h = (ee > 1.0e-10f) ? clamp((wx * ex + wy * ey) / ee, 0.0f, 1.0f) : 0.0f;
        float rx = wx - ex * h, ry = wy - ey * h;
        d2 = min(d2, rx * rx + ry * ry);
        if ((ax > u_phys) != (bx > u_phys)) {
            float cy = ay + (u_phys - ax) * (by - ay) / (bx - ax);
            if (dn < cy) parity ^= 1u;
        }
    }
    return ((parity != 0u) ? -1.0f : 1.0f) * sqrt(max(d2, 0.0f));
}

// Direct signed 2D distance d_sec(qx, qy) without inversion on aspect < 1:
// 0=Circle, 1=Ellipse, 2=Rhombus, 3=NGon(3..64, corner round), 4=Custom2D (gContours + holes), plus optional hollow wall.
inline float sdf_tube_2d_section(float qx, float qy, float r_loc,
                                 unsigned int sec_kind, unsigned int sec_sides,
                                 float aspect, float sec_round, float wall_mm,
                                 unsigned int xsec_start, unsigned int xsec_count) {
    float rn = max(r_loc, 1e-4f);
    float a = clamp(aspect, 0.1f, 10.0f);
    float rnd = clamp(sec_round, 0.0f, 1.0f);
    float d_sec = 0.0f;

    if (sec_kind == 1u) {
        d_sec = sdf_ellipse_2d(qx, qy, rn, rn * a);
    } else if (sec_kind == 2u) {
        if (rnd > 1e-4f) {
            float ry = rn * a;
            float hyp = float(length(float2(rn, ry)));
            float rf = rnd * (rn * ry) / max(hyp, 1e-5f);
            d_sec = sdf_rhombus_kite_2d(qx, qy, rn, ry, 0.0f, rf) - rf;
        } else {
            d_sec = sdf_rhombus_2d_quarter(qx, qy, rn, rn * a);
        }
    } else if (sec_kind == 3u) {
        unsigned int n = (sec_sides < 3u) ? 3u : ((sec_sides > 64u) ? 64u : sec_sides);
        if (n == 4u) {
            float rf4 = rnd * rn * min(1.0f, a);
            d_sec = sdf_chamfer_rect_2d(qx, qy, rn, rn * a, 0.0f, rf4);
        } else {
            float rx = qx;
            float ry = qy / a;
            if ((n & 1u) == 0u) {
                float rot = 3.14159265359f / float(n);
                float cr = cos(rot), sr = sin(rot);
                float rx2 = rx * cr + ry * sr;
                float ry2 = -rx * sr + ry * cr;
                rx = rx2; ry = ry2;
            }
            float an = 3.14159265359f / float(n);
            float ca = cos(an);
            float h_ap = rn * ca;
            float rf = rnd * h_ap;
            float r_in = max(rn - rf / max(ca, 1e-4f), 0.0f);
            d_sec = min(1.0f, a) * (sdf_star_poly_2d(rx, ry, r_in, float(n), 0.0f) - rf);
        }
    } else if (sec_kind == 4u && xsec_count > 0u) {
        float sx = qx / rn;
        float sy = qy / (rn * a);
        float scale_min = rn * min(1.0f, a);
        d_sec = scale_min * sdf_contour2d_seg_eval(sx, sy, xsec_start, xsec_count) - rnd * 0.25f * scale_min;
    } else {
        d_sec = float(length(float2(qx, qy))) - rn;
    }

    if (wall_mm > 1e-4f) {
        float hw = 0.5f * min(wall_mm, 0.92f * rn * min(1.0f, a));
        d_sec = sdf_tc_abs(d_sec + hw) - hw;
    }
    return d_sec;
}

inline float sdf_tube_loft_eval_station(float qx, float qy, float r_loc,
                                        float sx, float sy, float roll_rad,
                                        unsigned int seg_abs_start, unsigned int seg_cnt) {
    float cs = cos(roll_rad), sn = sin(roll_rad);
    float qx_r = qx * cs + qy * sn;
    float qy_r = -qx * sn + qy * cs;
    float rx = max(r_loc * max(sx, 0.05f), 1e-4f);
    float ry = max(r_loc * max(sy, 0.05f), 1e-4f);
    float rmin = min(rx, ry);
    unsigned int safe_cnt = min(seg_cnt, 32u);
    if (safe_cnt == 0u) {
        return float(length(float2(qx_r * (rmin / rx), qy_r * (rmin / ry)))) - rmin;
    }
    return rmin * sdf_contour2d_seg_eval(qx_r / rx, qy_r / ry, seg_abs_start, safe_cnt);
}

inline float sdf_tube_loft_section(float qx, float qy, float r_loc,
                                   float u_spine, unsigned int style_start,
                                   unsigned int loft_count, float lip_L,
                                   bool is_closed, float wall_mm) {
    unsigned int cnt = min(loft_count, 16u);
    if (cnt == 0u) {
        return float(length(float2(qx, qy))) - max(r_loc, 1e-4f);
    }
    unsigned int hdr_start = style_start + 4u;
    float4 h_first = SDF_CONTOUR_LOAD(hdr_start + 0u);
    float4 h_last = SDF_CONTOUR_LOAD(hdr_start + (cnt - 1u) * 2u);
    float u_first = float(h_first.x);
    float u_last = float(h_last.x);

    unsigned int k0 = 0u;
    unsigned int k1 = 0u;
    float w = 0.0f;

    if (cnt == 1u) {
        k0 = 0u; k1 = 0u; w = 0.0f;
    } else if (u_spine <= u_first) {
        if (is_closed) {
            k0 = cnt - 1u; k1 = 0u;
            float wrap_u = max(1.0f - (u_last - u_first), 1e-4f);
            w = clamp((u_spine + 1.0f - u_last) / wrap_u, 0.0f, 1.0f);
        } else {
            k0 = 0u; k1 = 0u; w = 0.0f;
        }
    } else if (u_spine >= u_last) {
        if (is_closed) {
            k0 = cnt - 1u; k1 = 0u;
            float wrap_u = max(1.0f - (u_last - u_first), 1e-4f);
            w = clamp((u_spine - u_last) / wrap_u, 0.0f, 1.0f);
        } else {
            k0 = cnt - 1u; k1 = k0; w = 0.0f;
        }
    } else {
        k0 = cnt - 2u; k1 = cnt - 1u; w = 1.0f;
#ifndef __cplusplus
        [loop]
#endif
        for (unsigned int k = 0u; k + 1u < cnt; ++k) {
            float4 ha = SDF_CONTOUR_LOAD(hdr_start + k * 2u);
            float4 hb = SDF_CONTOUR_LOAD(hdr_start + (k + 1u) * 2u);
            if (u_spine <= float(hb.x)) {
                k0 = k;
                k1 = k + 1u;
                w = clamp((u_spine - float(ha.x)) / max(float(hb.x) - float(ha.x), 1e-5f), 0.0f, 1.0f);
                break;
            }
        }
    }

    float4 ha0 = SDF_CONTOUR_LOAD(hdr_start + k0 * 2u + 0u);
    float4 ha1 = SDF_CONTOUR_LOAD(hdr_start + k0 * 2u + 1u);
    unsigned int seg_start0 = style_start + (unsigned int)(floor(max(float(ha1.x), 0.0f) + 0.5f));
    unsigned int seg_cnt0 = (unsigned int)(floor(max(float(ha1.y), 0.0f) + 0.5f));

    float d_raw = 0.0f;
    float eff_smin = min(max(float(ha0.y), 0.05f), max(float(ha0.z), 0.05f));
    if (k0 == k1 || w <= 1.0e-5f) {
        d_raw = sdf_tube_loft_eval_station(qx, qy, r_loc, float(ha0.y), float(ha0.z), float(ha0.w), seg_start0, seg_cnt0);
    } else {
        float4 hb0 = SDF_CONTOUR_LOAD(hdr_start + k1 * 2u + 0u);
        float4 hb1 = SDF_CONTOUR_LOAD(hdr_start + k1 * 2u + 1u);
        unsigned int seg_start1 = style_start + (unsigned int)(floor(max(float(hb1.x), 0.0f) + 0.5f));
        unsigned int seg_cnt1 = (unsigned int)(floor(max(float(hb1.y), 0.0f) + 0.5f));
        float sb_min = min(max(float(hb0.y), 0.05f), max(float(hb0.z), 0.05f));
        eff_smin = eff_smin + (sb_min - eff_smin) * w;
        if (w >= 1.0f - 1.0e-5f) {
            d_raw = sdf_tube_loft_eval_station(qx, qy, r_loc, float(hb0.y), float(hb0.z), float(hb0.w), seg_start1, seg_cnt1);
        } else {
            float d0 = sdf_tube_loft_eval_station(qx, qy, r_loc, float(ha0.y), float(ha0.z), float(ha0.w), seg_start0, seg_cnt0);
            float d1 = sdf_tube_loft_eval_station(qx, qy, r_loc, float(hb0.y), float(hb0.z), float(hb0.w), seg_start1, seg_cnt1);
            d_raw = d0 + (d1 - d0) * w;
        }
    }

    if (wall_mm > 1.0e-4f) {
        float hw = 0.5f * min(wall_mm, 0.92f * max(r_loc * eff_smin, 0.05f));
        d_raw = sdf_tc_abs(d_raw + hw) - hw;
    }
    return d_raw / max(1.0f, lip_L);
}

// Monolithic G1-continuous 3D TubeCurve (LineSpan + ArcSpan chunks in gContours) with seamless cross-section,
// periodic segment profile, analytical CoilSpring (3-turn + 2 Newton), and folded WireBundle.
struct SdfTcSpanSample {
    float qx;
    float qy;
    float tu;
    float s;
    float dax_s;
    float J;
    float rloc;
    float score;
};

inline SdfTcSpanSample sdf_tc_span_eval(float3 pv, unsigned int base) {
    float4 f0 = SDF_CONTOUR_LOAD(base + 0u);
    float4 f1 = SDF_CONTOUR_LOAD(base + 1u);
    float4 f2 = SDF_CONTOUR_LOAD(base + 2u);
    float4 f3 = SDF_CONTOUR_LOAD(base + 3u);

    float r0 = max(float(f0.w), 0.02f);
    float r1 = max(float(f1.w), 0.02f);
    float s0 = float(f2.w);
    float phi0 = float(f3.z);
    float dphi = float(f3.w);

    float qx_raw = 0.0f, qy_raw = 0.0f, t_u = 0.0f, s_val = s0;
    float dax_s = 0.0f, J_val = 1.0f, dist2 = 0.0f;

    if (float(f3.y) <= 0.0f) {
        float3 A = float3(float(f0.x), float(f0.y), float(f0.z));
        float3 B = float3(float(f1.x), float(f1.y), float(f1.z));
        float3 N0 = float3(float(f2.x), float(f2.y), float(f2.z));
        float len = max(float(f3.x), 1e-4f);
        float3 T = float3((float(B.x) - float(A.x)) / len,
                          (float(B.y) - float(A.y)) / len,
                          (float(B.z) - float(A.z)) / len);
        float3 B0 = sdf_tc_cross3(T, N0);
        float3 d = pv - A;
        float ax = float(dot(d, T));
        float ax_cl = clamp(ax, 0.0f, len);
        t_u = ax_cl / len;
        s_val = s0 + ax_cl;
        if (ax < 0.0f) dax_s = ax;
        else if (ax > len) dax_s = ax - len;
        qx_raw = float(dot(d, N0));
        qy_raw = float(dot(d, B0));
        dist2 = qx_raw * qx_raw + qy_raw * qy_raw + dax_s * dax_s;
        J_val = 1.0f;
    } else {
        float3 C = float3(float(f0.x), float(f0.y), float(f0.z));
        float3 U = float3(float(f1.x), float(f1.y), float(f1.z));
        float3 W = float3(float(f2.x), float(f2.y), float(f2.z));
        float3 Y = sdf_tc_cross3(W, U);
        float Rb = max(float(f3.x), 1e-3f);
        float th_h = clamp(float(f3.y), 1e-4f, 1.57079632679f);
        float3 d = pv - C;
        float vu = float(dot(d, U));
        float vw = float(dot(d, W));
        float vy = float(dot(d, Y));
        float r_uw = sqrt(max(vu * vu + vw * vw, 0.0f));
        float ang = (r_uw > 1e-9f) ? atan2(vw, vu) : 0.0f;
        float th_c = clamp(ang, -th_h, th_h);
        float ct = cos(th_c), st = sin(th_c);
        qx_raw = vu * ct + vw * st - Rb;
        qy_raw = vy;
        dax_s = -vu * st + vw * ct;
        if (ang >= -th_h && ang <= th_h) dax_s = 0.0f;
        t_u = (th_c + th_h) / (2.0f * th_h);
        s_val = s0 + Rb * (th_c + th_h);
        dist2 = qx_raw * qx_raw + qy_raw * qy_raw + dax_s * dax_s;
        J_val = (ang >= -th_h && ang <= th_h) ? (r_uw / Rb) : 1.0f;
    }

    float r_loc = r0 + (r1 - r0) * t_u;
    float phi = phi0 + t_u * dphi;
    float cp = cos(phi), sp = sin(phi);
    SdfTcSpanSample sp_out;
    sp_out.qx = qx_raw * cp + qy_raw * sp;
    sp_out.qy = -qx_raw * sp + qy_raw * cp;
    sp_out.tu = t_u;
    sp_out.s = s_val;
    sp_out.dax_s = dax_s;
    sp_out.J = J_val;
    sp_out.rloc = r_loc;
    sp_out.score = sqrt(max(dist2, 0.0f)) - r_loc;
    return sp_out;
}

inline float sdf_eval_tube_curve(float3 p, const float v[8]) {
    unsigned int chunk_start = (unsigned int)(floor(max(v[0], 0.0f) + 0.5f));
    unsigned int chunk_f4 = (unsigned int)(floor(max(v[1], 0.0f) + 0.5f));
    float fbx = max(v[2], 0.05f), fby = max(v[3], 0.05f), fbz = max(v[4], 0.05f);
    if (chunk_f4 < 4u) {
        return sdf_box(p, float3(fbx, fby, fbz));
    }

    unsigned int style_start = (unsigned int)(floor(max(v[5], 0.0f) + 0.5f));
    unsigned int cflags = (unsigned int)(floor(max(v[7], 0.0f) + 0.5f));
    unsigned int span_count = min(cflags & 63u, chunk_f4 / 4u);
    if (span_count == 0u) {
        return sdf_box(p, float3(fbx, fby, fbz));
    }
    bool has_cap_s = ((cflags >> 6u) & 1u) != 0u;
    bool has_cap_e = ((cflags >> 7u) & 1u) != 0u;
    bool cap_s_flat = ((cflags >> 8u) & 1u) != 0u;
    bool cap_e_flat = ((cflags >> 9u) & 1u) != 0u;
    bool is_closed = ((cflags >> 10u) & 1u) != 0u;

    float4 st0 = SDF_CONTOUR_LOAD(style_start + 0u);
    float4 st1 = SDF_CONTOUR_LOAD(style_start + 1u);
    float4 st2 = SDF_CONTOUR_LOAD(style_start + 2u);

    unsigned int sflags = (unsigned int)(floor(max(float(st0.x), 0.0f) + 0.5f));
    unsigned int sec_kind = sflags & 7u;
    unsigned int sec_sides = ((sflags >> 3u) & 63u) + 3u;
    unsigned int rib_style = (sflags >> 9u) & 7u;
    unsigned int struct_mode = (sflags >> 12u) & 3u;
    unsigned int bundle_strands = max(1u, (sflags >> 14u) & 63u);
    unsigned int bundle_layout = (sflags >> 20u) & 3u;
    bool coil_flat_ends = ((sflags >> 22u) & 1u) != 0u;
    bool has_st3 = ((sflags >> 23u) & 1u) != 0u;

    float aspect = float(st0.y);
    float sec_round = float(st0.z);
    float wall_mm = max(float(st0.w), 0.0f);
    float rib_P = max(float(st1.x), 0.25f);
    float rib_amp = max(float(st1.y), 0.0f);
    float rib_duty = clamp(float(st1.z), 0.05f, 0.95f);
    float total_len = max(float(st1.w), 1e-3f);

    float s2_param0 = float(st2.x);
    float s2_param1 = float(st2.y);
    float s2_phase = float(st2.z);
    unsigned int seg_pack = (unsigned int)(floor(max(float(st2.w), 0.0f) + 0.5f));
    unsigned int xsec_count = seg_pack & 4095u;
    unsigned int prof_count = seg_pack >> 12u;
    float s3_sub_twist = 0.0f;
    float s3_sub_gap = 0.0f;
    if (has_st3) {
        float4 st3 = SDF_CONTOUR_LOAD(style_start + 3u);
        s3_sub_twist = float(st3.x);
        s3_sub_gap = max(float(st3.y), 0.0f);
    }
    unsigned int xsec_start = style_start + (has_st3 ? 4u : 3u);
    unsigned int prof_start = xsec_start + xsec_count;

    float best_score = 1.0e30f;
    float best_qx = 0.0f, best_qy = 0.0f;
    float best_s = 0.0f, best_rloc = 1.0f, best_J = 1.0f;
    float best_dax_s = 0.0f, best_tu = 0.5f;
    unsigned int best_i = 0u;

    SdfTcSpanSample r0_cand, r1_cand, r2_cand;
    r0_cand.qx = 0.0f; r0_cand.qy = 0.0f; r0_cand.tu = 0.0f; r0_cand.s = 0.0f;
    r0_cand.dax_s = 0.0f; r0_cand.J = 1.0f; r0_cand.rloc = 1.0f; r0_cand.score = 1.0e30f;
    r1_cand = r0_cand;
    r2_cand = r0_cand;
    unsigned int r0_idx = 0u, r1_idx = 0u, r2_idx = 0u;
    bool track_ribs = (struct_mode == 0u && rib_style != 0u && rib_amp > 1e-4f);

    float px = float(p.x), py = float(p.y), pz = float(p.z);
    float3 pv = float3(px, py, pz);

#ifndef __cplusplus
    [loop]
#endif
    for (unsigned int i = 0u; i < span_count; ++i) {
        SdfTcSpanSample c = sdf_tc_span_eval(pv, chunk_start + i * 4u);
        if (c.score < best_score) {
            best_score = c.score; best_qx = c.qx; best_qy = c.qy; best_s = c.s;
            best_rloc = c.rloc; best_J = c.J; best_dax_s = c.dax_s; best_tu = c.tu; best_i = i;
        }
        if (track_ribs) {
            bool c_cap_s = (i == 0u && c.dax_s < -1e-6f);
            bool c_cap_e = (i + 1u == span_count && c.dax_s > 1e-6f);
            if (is_closed || ((!c_cap_s || has_cap_s) && (!c_cap_e || has_cap_e))) {
                if (c.score < r0_cand.score) {
                    r2_cand = r1_cand; r2_idx = r1_idx;
                    r1_cand = r0_cand; r1_idx = r0_idx;
                    r0_cand = c;       r0_idx = i;
                } else if (c.score < r1_cand.score) {
                    r2_cand = r1_cand; r2_idx = r1_idx;
                    r1_cand = c;       r1_idx = i;
                } else if (c.score < r2_cand.score) {
                    r2_cand = c;       r2_idx = i;
                }
            }
        }
    }

    float d_ax_abs = sdf_tc_abs(best_dax_s);
    bool past_start = (best_i == 0u && best_dax_s < -1e-6f);
    bool past_end = (best_i + 1u == span_count && best_dax_s > 1e-6f);
    bool at_chunk_seam = (!is_closed && ((past_start && !has_cap_s) || (past_end && !has_cap_e)));

    float eval_qx = best_qx;
    float eval_qy = best_qy;
    float eval_r = best_rloc;

    if (struct_mode == 1u) {
        float pitch = max(sdf_tc_abs(s2_param0), 0.25f);
        float r_wire = max(s2_param1, 0.04f);
        float J_m = clamp(best_J, 0.08f, 1.0f);
        float kw = 6.28318530718f / pitch;
        float s_cont = best_s + best_dax_s;
        float rho = sqrt(max(best_qx * best_qx + best_qy * best_qy, 0.0f));
        float alpha = (rho > 1e-6f) ? atan2(best_qy, best_qx) : 0.0f;
        float tau_min = s2_phase;
        float tau_max = s2_phase + kw * total_len;
        float tau_nom = clamp(s2_phase + kw * s_cont, tau_min, tau_max);
        float k_base = floor((tau_nom - alpha) / 6.28318530718f + 0.5f);

        float best_tau = tau_nom;
        float best_d2 = 1.0e30f;
        for (int m = -1; m <= 1; ++m) {
            float tau = (rho < 0.05f * best_rloc)
                ? tau_nom
                : clamp(alpha + 6.28318530718f * (k_base + float(m)), tau_min, tau_max);
            for (int it = 0; it < 2; ++it) {
                float diff_a = tau - alpha;
                float ds_m = s_cont - (tau - s2_phase) / kw;
                float fp = 2.0f * rho * best_rloc * sin(diff_a) - 2.0f * (J_m * J_m / kw) * ds_m;
                float fpp = 2.0f * rho * best_rloc * cos(diff_a) + 2.0f * (J_m * J_m / (kw * kw));
                if (fpp > 1e-5f) {
                    tau = clamp(tau - fp / fpp, tau_min, tau_max);
                }
            }
            float ds_m = J_m * (s_cont - (tau - s2_phase) / kw);
            float cd = cos(tau - alpha);
            float d2_m = rho * rho + best_rloc * best_rloc - 2.0f * rho * best_rloc * cd + ds_m * ds_m;
            if (d2_m < best_d2) {
                best_d2 = d2_m;
                best_tau = tau;
            }
        }
        float ct = cos(best_tau), st = sin(best_tau);
        float dx = best_qx - best_rloc * ct;
        float dy = best_qy - best_rloc * st;
        float dz = J_m * (s_cont - (best_tau - s2_phase) / kw);
        float tx = -best_rloc * st, ty = best_rloc * ct, tz = J_m / kw;
        float tl = sqrt(max(tx * tx + ty * ty + tz * tz, 1e-8f));
        tx /= tl; ty /= tl; tz /= tl;
        float nx = -ct, ny = -st;
        float bx = -tz * ny, by = tz * nx, bz = tx * ny - ty * nx;
        eval_qx = dx * nx + dy * ny;
        eval_qy = dx * bx + dy * by + dz * bz;
        eval_r = r_wire;
    } else if (struct_mode == 2u) {
        float twist_pitch = s2_param0;
        float gap = max(s2_param1, 0.0f);
        float J_m = clamp(best_J, 0.08f, 1.0f);
        float s_cont = best_s + best_dax_s;
        float omega = (sdf_tc_abs(twist_pitch) > 1e-4f) ? (6.28318530718f / twist_pitch) : 0.0f;
        float tw_ang = s2_phase + omega * s_cont;
        float cw = cos(tw_ang), sw = sin(tw_ang);
        float ux = best_qx * cw + best_qy * sw;
        float uy = -best_qx * sw + best_qy * cw;

        float r_w = best_rloc;
        float cand_qx = ux, cand_qy = uy, cand_R = 0.0f;
        float tan2_sum = 0.0f;

#ifndef __cplusplus
        [branch]
#endif
        if (bundle_layout == 2u) {
            // 7x7 double-lay helical steel wire rope (7 strands x 7 wires = 49 wires)
            float r_strand = max((best_rloc - gap) / 3.0f, 0.04f);
            float R_strand = 2.0f * r_strand + gap;
            float r_p = sqrt(max(ux * ux + uy * uy, 0.0f));
            float a_p = (r_p > 1e-8f) ? atan2(uy, ux) : 0.0f;
            float sec1 = 6.28318530718f / 6.0f;
            float a1 = a_p - sec1 * floor(a_p / sec1 + 0.5f);
            float fx1 = r_p * cos(a1) - R_strand, fy1 = r_p * sin(a1);
            if (fx1 * fx1 + fy1 * fy1 < r_p * r_p) {
                cand_qx = fx1; cand_qy = fy1; cand_R = R_strand;
            }
            float sub_gap = has_st3 ? s3_sub_gap : (0.25f * gap);
            float sub_pitch = (has_st3 && sdf_tc_abs(s3_sub_twist) > 1e-4f) ? s3_sub_twist : (-0.35f * twist_pitch);
            float r_wire7 = max((r_strand - sub_gap) / 3.0f, 0.025f);
            float R_wire = 2.0f * r_wire7 + sub_gap;
            float omega2 = (sdf_tc_abs(sub_pitch) > 1e-4f) ? (6.28318530718f / sub_pitch) : 0.0f;
            float tw2 = omega2 * s_cont;
            float c2w = cos(tw2), s2w = sin(tw2);
            float vx = cand_qx * c2w + cand_qy * s2w;
            float vy = -cand_qx * s2w + cand_qy * c2w;
            float r_vp = sqrt(max(vx * vx + vy * vy, 0.0f));
            float a_vp = (r_vp > 1e-8f) ? atan2(vy, vx) : 0.0f;
            float aw1 = a_vp - sec1 * floor(a_vp / sec1 + 0.5f);
            float wx1 = r_vp * cos(aw1) - R_wire, wy1 = r_vp * sin(aw1);
            float R_w_eff = 0.0f;
            cand_qx = vx; cand_qy = vy;
            if (wx1 * wx1 + wy1 * wy1 < r_vp * r_vp) {
                cand_qx = wx1; cand_qy = wy1; R_w_eff = R_wire;
            }
            r_w = r_wire7;
            float t1 = omega * cand_R / J_m;
            float t2 = omega2 * R_w_eff / J_m;
            tan2_sum = t1 * t1 + t2 * t2;
        } else {
            if (bundle_layout == 1u && bundle_strands > 4u) {
                bool use_19 = (bundle_strands > 7u);
                r_w = use_19 ? max((best_rloc - 2.0f * gap) / 5.0f, 0.04f)
                             : max((best_rloc - gap) / 3.0f, 0.04f);
                float R1 = 2.0f * r_w + gap;
                float r_p = sqrt(max(ux * ux + uy * uy, 0.0f));
                float a_p = (r_p > 1e-8f) ? atan2(uy, ux) : 0.0f;
                float best_cand2 = r_p * r_p;
                float sec1 = 6.28318530718f / 6.0f;
                float a1 = a_p - sec1 * floor(a_p / sec1 + 0.5f);
                float fx1 = r_p * cos(a1) - R1, fy1 = r_p * sin(a1);
                float d12 = fx1 * fx1 + fy1 * fy1;
                if (d12 < best_cand2) {
                    best_cand2 = d12;
                    cand_qx = fx1; cand_qy = fy1; cand_R = R1;
                }
                if (use_19) {
                    float n2 = 12.0f;
                    float R2 = 3.464101615f * r_w + 1.8f * gap;
                    float sec2 = 6.28318530718f / n2;
                    float sh = 0.5f * sec2;
                    float a2 = (a_p - sh) - sec2 * floor((a_p - sh) / sec2 + 0.5f);
                    float fx2 = r_p * cos(a2) - R2, fy2 = r_p * sin(a2);
                    float d22 = fx2 * fx2 + fy2 * fy2;
                    if (d22 < best_cand2) {
                        cand_qx = fx2; cand_qy = fy2; cand_R = R2;
                    }
                }
            } else if (bundle_strands > 1u) {
                float nf = float(bundle_strands);
                float sn = sin(3.14159265359f / nf);
                r_w = max((best_rloc - 0.5f * gap) * sn / (1.0f + sn), 0.04f);
                float R_ring = max(best_rloc - r_w, 0.0f);
                float r_p = sqrt(max(ux * ux + uy * uy, 0.0f));
                float a_p = (r_p > 1e-8f) ? atan2(uy, ux) : 0.0f;
                float sec = 6.28318530718f / nf;
                float af = a_p - sec * floor(a_p / sec + 0.5f);
                cand_qx = r_p * cos(af) - R_ring;
                cand_qy = r_p * sin(af);
                cand_R = R_ring;
            }
            float slope_tw = omega * cand_R / J_m;
            tan2_sum = slope_tw * slope_tw;
        }
        float cos_beta = 1.0f / sqrt(1.0f + tan2_sum);
        eval_qx = cand_qx;
        eval_qy = cand_qy * cos_beta;
        eval_r = r_w;
    }

    float d_sec = 0.0f;
    if (struct_mode == 3u) {
        unsigned int loft_cnt = (unsigned int)(floor(max(s2_param0, 0.0f) + 0.5f));
        float loft_lip = max(1.0f, s2_param1);
        float u_loft = clamp(best_s / total_len, 0.0f, 1.0f);
        d_sec = sdf_tube_loft_section(eval_qx, eval_qy, eval_r, u_loft, style_start, loft_cnt, loft_lip, is_closed, wall_mm);
    } else {
        d_sec = sdf_tube_2d_section(eval_qx, eval_qy, eval_r,
                                    sec_kind, sec_sides, aspect, sec_round, wall_mm,
                                    xsec_start, xsec_count);
    }

    float d_wall = d_sec;
    bool best_cap_s = (best_i == 0u && best_dax_s < -1e-6f);
    bool best_cap_e = (best_i + 1u == span_count && best_dax_s > 1e-6f);
    if ((struct_mode == 0u || struct_mode == 3u) && !best_cap_s && !best_cap_e && sdf_tc_abs(best_dax_s) > 1e-6f && rib_style == 0u) {
        float r_jb = max(best_rloc, 0.1f);
        d_wall = float(length(float2(max(d_wall + r_jb, 0.0f), sdf_tc_abs(best_dax_s)))) - r_jb;
    }
    if (struct_mode == 0u && rib_style != 0u && rib_amp > 1e-4f) {
        d_wall = 1.0e30f;
        SdfTcSpanSample cands[3];
        cands[0] = r0_cand;
        cands[1] = r1_cand;
        cands[2] = r2_cand;
        unsigned int cidx[3];
        cidx[0] = r0_idx;
        cidx[1] = r1_idx;
        cidx[2] = r2_idx;
        for (unsigned int k = 0u; k < 3u; ++k) {
            SdfTcSpanSample cs = cands[k];
            if (cs.score > 1.0e29f) break;
            float max_in_s = (wall_mm > 1e-4f) ? (0.4f * wall_mm) : (0.85f * cs.rloc);
            float A_s = min(rib_amp, max(max_in_s, 0.05f));
            if (k > 0u && cs.score > best_score + 2.0f * A_s + 0.5f) break;
            unsigned int si = cidx[k];
            bool c_cap_s = (si == 0u && cs.dax_s < -1e-6f);
            bool c_cap_e = (si + 1u == span_count && cs.dax_s > 1e-6f);
            float d_sc = (si == best_i)
                ? d_sec
                : sdf_tube_2d_section(cs.qx, cs.qy, cs.rloc, sec_kind, sec_sides, aspect, sec_round, wall_mm, xsec_start, xsec_count);
            float d_wi = d_sc;
            if (rib_style == 4u && prof_count > 0u) {
                float u_n = sdf_tc_frac_pos(cs.s / rib_P);
                d_wi = sdf_segment_profile_2d(u_n, d_sc, rib_P, A_s, prof_start, prof_count);
            } else {
                float u_h = sdf_tc_abs(cs.s - rib_P * floor(cs.s / rib_P + 0.5f));
                d_wi = sdf_tube_profile_wall(u_h, d_sc, 0.5f * rib_P, A_s, rib_style, rib_duty);
            }
            if (!c_cap_s && !c_cap_e && sdf_tc_abs(cs.dax_s) > 1e-6f) {
                float r_jb = max(cs.rloc + A_s, 0.1f);
                d_wi = float(length(float2(max(d_wi + r_jb, 0.0f), sdf_tc_abs(cs.dax_s)))) - r_jb;
            }
            d_wall = min(d_wall, d_wi);
        }
        if (d_wall > 1.0e29f) d_wall = d_sec;
    }

    if (at_chunk_seam) {
        return float(length(float2(max(d_wall, 0.0f), d_ax_abs)));
    }
    if (struct_mode == 1u) {
        float d_coil = d_sec;
        if (coil_flat_ends) {
            float s_cont = best_s + best_dax_s;
            float d_ends = max(-s_cont, s_cont - total_len);
            if (d_ends > -best_rloc) {
                float mx = max(d_coil, d_ends);
                d_coil = min(mx, 0.0f) + float(length(float2(max(d_coil, 0.0f), max(d_ends, 0.0f))));
            }
        }
        return d_coil;
    }
    if ((past_start && has_cap_s) || (past_end && has_cap_e)) {
        bool flat_c = past_start ? cap_s_flat : cap_e_flat;
        if (flat_c || wall_mm > 1e-4f || sec_kind == 4u || struct_mode == 3u) {
            float r_cap = (wall_mm > 1e-4f) ? min(0.5f * wall_mm, 0.4f * eval_r) : 0.0f;
            if (!flat_c && r_cap > 1e-4f) {
                return float(length(float2(d_ax_abs, max(d_wall + r_cap, 0.0f)))) - r_cap;
            }
            return min(max(d_wall, d_ax_abs), 0.0f) + float(length(float2(max(d_wall, 0.0f), d_ax_abs)));
        }
        float cap_r = (rib_style != 0u) ? max(eval_r - rib_amp, 0.15f * eval_r) : eval_r;
        return float(length(float2(d_ax_abs, max(d_wall + cap_r, 0.0f)))) - cap_r;
    }
    return d_wall;
}
#endif
#endif

// Запись примитива хранит полные размеры в мм. Половины нужны только внутри ядер.
inline float sdf_eval_primitive(unsigned int type, float3 p, const float v[8]) {
#ifndef __cplusplus
    [branch]
#endif
    if (type < sdf_type_Ellipsoid) {
#ifndef __cplusplus
        [branch]
#endif
        switch (type) {
        case sdf_type_Box:             return sdf_box(p, 0.5f * float3(v[0], v[1], v[2]));
        case sdf_type_RoundedBox:      return sdf_rounded_box(p, 0.5f * float3(v[0], v[1], v[2]), v[3]);
        case sdf_type_Cylinder:        return sdf_capped_cylinder_y(p, v[0], 0.5f * v[1]);
        case sdf_type_RoundedCylinder: return sdf_rounded_cylinder_y(p, v[0], 0.5f * v[1], v[2]);
        case sdf_type_Cone:            return sdf_cone_y(p, v[0], v[1]);
        case sdf_type_RoundedCone:     return sdf_rounded_frustum_z(p, 0.5f * v[2], v[0], v[1], v[3]);
        case sdf_type_Capsule:         return sdf_capsule(p, float3(v[0], v[1], v[2]), float3(v[3], v[4], v[5]), v[6]);
        case sdf_type_RoundCone:       return sdf_round_cone(p, float3(v[0], v[1], v[2]), float3(v[3], v[4], v[5]), v[6], v[7]);
        case sdf_type_Torus:           return sdf_torus_xz(p, v[0], v[1]);
        case sdf_type_Link:            return sdf_link(p, v[0], v[1], v[2]);
        case sdf_type_HexPrism:        return sdf_hex_prism_z(p, v[0], 0.5f * v[1]);
        case sdf_type_Coin:            return sdf_coin_z(p, v[0], 0.5f * v[1]);
        case sdf_type_StretchedCylinder: return sdf_stretched_cylinder_z(p, 0.5f * v[0], v[1], 0.5f * v[2]);
        case sdf_type_Bicapsule:        return sdf_bicapsule_z(p, v[0], v[1], v[2]);
        default:                        return 3.402823466e38f;
        }
    }

#ifndef SDF_BAKE_BASIC_ONLY
    // Share a SINGLE sdf_ellipse_2d call site across EllipticCylinder, TubeSeg, and TubeArc
    // so DXC never duplicates the 32-iteration Newton loop inside brick baking shaders.
#ifndef __cplusplus
    [branch]
#endif
    if (type == sdf_type_EllipticCylinder || type == sdf_type_TubeSeg || type == sdf_type_TubeArc) {
        float ex = float(p.x);
        float ey = float(p.y);
        float erx = 1.0f;
        float ery = 1.0f;
        bool need_el = (type == sdf_type_EllipticCylinder);
        float ec_rr = 0.0f;
        float ec_hz_in = 0.0f;
        float ec_cos_a = 1.0f;
        if (type == sdf_type_EllipticCylinder) {
            float rx = 0.5f * v[0], ry = 0.5f * v[1], hz = 0.5f * v[2];
            float ec_cone = clamp(v[4], 0.0f, 1.0f);
            ec_rr = clamp(v[3], 0.0f, min(min(rx, ry), hz));
            ec_hz_in = max(hz - ec_rr, 0.0f);
            float rx_b = max(rx - ec_rr, 0.0f);
            float ry_b = max(ry - ec_rr, 0.0f);
            float rx_t = max(rx * (1.0f - ec_cone) - ec_rr, 0.0f);
            float ry_t = max(ry * (1.0f - ec_cone) - ec_rr, 0.0f);
            float span = 2.0f * ec_hz_in;
            float u_z = (ec_cone > 1e-4f && span > 1e-5f) ? clamp((float(p.z) + ec_hz_in) / span, 0.0f, 1.0f) : 0.0f;
            erx = rx_b + (rx_t - rx_b) * u_z;
            ery = ry_b + (ry_t - ry_b) * u_z;
            if (ec_cone > 1e-4f && span > 1e-5f) {
                float slope = float(length(float2(rx_t - rx_b, ry_t - ry_b))) / span;
                ec_cos_a = 1.0f / sqrt(1.0f + slope * slope);
            }
        } else {
            unsigned int flags = (unsigned int)(floor(max(v[7], 0.0f) + 1e-6f));
            unsigned int sec_kind = (flags >> 2) & 3u;
            if (sec_kind == 1u) {
                need_el = true;
                bool is_arc = (type == sdf_type_TubeArc);
                float r0 = max(is_arc ? v[2] : v[1], 1e-5f);
                float r1 = max(is_arc ? v[3] : v[2], 1e-5f);
                float rn = max(0.5f * (r0 + r1), 1e-4f);
                float a = clamp(is_arc ? v[4] : v[3], 0.1f, 10.0f);
                erx = rn;
                ery = rn * a;
                if (is_arc) {
                    float R = max(v[0], 1e-4f);
                    float theta_h = clamp(v[1], 1e-4f, 1.57079632679f);
                    float st = sin(theta_h), ct = cos(theta_h);
                    float px = float(p.x), pz = float(p.z);
                    float d_cap0 = -px * st - pz * ct;
                    float d_cap1 = -px * st + pz * ct;
                    bool in_w = (d_cap0 <= 0.0f && d_cap1 <= 0.0f);
                    ex = in_w ? (float(length(float2(px, pz))) - R)
                              : (((pz <= 0.0f) ? (px * ct - pz * st) : (px * ct + pz * st)) - R);
                }
            }
        }
        float d_el = 0.0f;
#ifndef __cplusplus
        [branch]
#endif
        if (need_el) {
            d_el = sdf_ellipse_2d(ex, ey, erx, ery);
        }
        if (type == sdf_type_EllipticCylinder) {
            float dz = abs(float(p.z)) - ec_hz_in;
            float d2_s = ec_cos_a * d_el;
            return min(max(d2_s, dz), 0.0f) + float(length(float2(max(d2_s, 0.0f), max(dz, 0.0f)))) - ec_rr;
        }
        return sdf_tube_common_with_rho((type == sdf_type_TubeArc), p, v[0], v[1], v[2], v[3],
                                        v[4], v[5], v[6], v[7], true, d_el);
    }

#ifndef __cplusplus
    [branch]
#endif
    if (type == sdf_type_Ellipsoid) {
        return (v[3] > 0.0f && abs(v[3] - 2.0f) > 0.01f)
            ? sdf_superellipsoid(p, 0.5f * float3(v[0], v[1], v[2]), v[3])
            : sdf_ellipsoid(p, 0.5f * float3(v[0], v[1], v[2]));
    }

#ifndef __cplusplus
    [branch]
#endif
    if (type == sdf_type_PolygonPrism) {
        return sdf_polygon_prism_z(p, v[0], v[1], v[2], v[3], v[4], v[5], v[6]);
    }

    // Single call-site for TriQuadPrism (16), Rhombus (17), and ProfileSweep (21) so DXC never
    // duplicates 2D trapezoid/kite profile math in lod_bake_bricks_cs.
#ifndef __cplusplus
    [branch]
#endif
    if (type == sdf_type_TriQuadPrism || type == sdf_type_Rhombus || type == sdf_type_ProfileSweep) {
        float s0 = v[0], s1 = v[1], s2 = v[2], s3 = v[3];
        float s4 = v[4], s5 = v[5], s6 = v[6], s7 = v[7];
        if (type == sdf_type_TriQuadPrism) {
            s4 = 0.5f * v[4]; s5 = v[5]; s6 = 0.0f; s7 = 4.0f;
        } else if (type == sdf_type_Rhombus) {
            s0 = 0.5f * v[0]; s1 = 0.5f * v[1]; s2 = 0.5f * v[2];
            s3 = v[3]; s4 = v[4]; s5 = 0.0f; s6 = 0.0f; s7 = 8.0f;
        }
        return sdf_profile_sweep_eval(p, s0, s1, s2, s3, s4, s5, s6, s7);
    }

#ifndef __cplusplus
    [branch]
#endif
    if (type == sdf_type_Contour2D) {
        const unsigned int seg_start = (unsigned int)(floor(max(v[0], 0.0f) + 0.5f));
        const unsigned int seg_count = (unsigned int)(floor(max(v[1], 0.0f) + 0.5f));
        const float hz = max(0.01f, 0.5f * v[2]);
        const float rr = clamp(v[3], 0.0f, max(0.0f, hz - 1e-4f));
        const float hz_in = max(hz - rr, 0.0f);
        const float bhx = max(0.05f, 0.5f * v[4]);
        const float bhy = max(0.05f, 0.5f * v[5]);
        const float rev_r = max(v[6], 0.0f);
        const float mv = max(v[7], 0.0f);
        const unsigned int c_mode = (unsigned int)(floor(mv * 0.1f + 1e-5f));
        const float c_cone = clamp(mv - float(c_mode) * 10.0f, 0.0f, 0.98f);

#ifdef SDF_HAS_CONTOURS_BUFFER
        if (seg_count > 0u) {
            const float2 q2 = (c_mode == 1u)
                ? float2(float(length(float2(float(p.x), float(p.z)))) - rev_r, float(p.y))
                : float2(float(p.x), float(p.y));
            const float d2d = sdf_contour2d_seg_eval(float(q2.x), float(q2.y), seg_start, seg_count);
            if (c_mode == 1u) {
                return d2d - v[3];
            }
            float d_xy = d2d;
            if (c_cone > 1.0e-4f && hz_in > 1.0e-4f) {
                const float inset = c_cone * min(bhx, bhy);
                const float u_z = clamp((float(p.z) + hz_in) / (2.0f * hz_in), 0.0f, 1.0f);
                const float slope = inset / (2.0f * hz_in);
                d_xy = (d2d + u_z * inset) / sqrt(1.0f + slope * slope);
            }
            const float wx = d_xy;
            const float wy = abs(float(p.z)) - hz_in;
            return min(max(wx, wy), 0.0f) + float(length(float2(max(wx, 0.0f), max(wy, 0.0f)))) - rr;
        }
#endif
        return sdf_box(p, float3(bhx, bhy, hz_in)) - rr;
    }

#ifndef __cplusplus
    [branch]
#endif
    if (type == sdf_type_TubeCurve) {
#ifdef SDF_HAS_CONTOURS_BUFFER
        return sdf_eval_tube_curve(p, v);
#else
        return sdf_box(p, float3(max(v[2], 0.05f), max(v[3], 0.05f), max(v[4], 0.05f)));
#endif
    }
#ifndef __cplusplus
    [branch]
#endif
    if (type == sdf_type_Gear) {
        return sdf_gear_eval(p, v);
    }
#endif
    return 3.402823466e38f;
}
#endif
