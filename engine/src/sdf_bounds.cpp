#include "sdf_bounds.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace sdf {
namespace {
using sdf_engine::PrimitiveType;
using Point = std::array<double, 3>;
struct LocalBounds {
    Point lower, upper;
};

LocalBounds symmetric(double x, double y, double z) {
    return {{-x, -y, -z}, {x, y, z}};
}

LocalBounds end_spheres(Point a, Point b, double ra, double rb) {
    LocalBounds bounds;
    for (int i = 0; i < 3; ++i) {
        bounds.lower[i] = std::min(a[i] - ra, b[i] - rb);
        bounds.upper[i] = std::max(a[i] + ra, b[i] + rb);
    }
    return bounds;
}

LocalBounds local_bounds(PrimitiveType type, const float p[8]) {
    constexpr unsigned used[] = {3, 4, 2, 3, 2, 4, 7, 8, 2, 3, 2, 2, 3, 3, 3, 4, 6, 5, 8, 8, 7, 8, 8, 8, 8};
    static_assert(sizeof(used) / sizeof(*used) == static_cast<unsigned>(PrimitiveType::COUNT));
    const auto id = static_cast<unsigned>(type);
    if (id >= static_cast<unsigned>(PrimitiveType::COUNT))
        throw std::invalid_argument("Unknown SDF primitive type for bounds");
    const unsigned coordinate_count = type == PrimitiveType::Capsule || type == PrimitiveType::RoundCone ? 6 : 0;
    const unsigned ps_sub = (type == PrimitiveType::ProfileSweep && std::isfinite(p[7]))
        ? ((static_cast<unsigned>(std::floor(std::max(p[7], 0.0f) + 0.5f)) >> 2) & 3u)
        : 0u;
    for (unsigned i = 0; i < used[id]; ++i) {
        const bool allow_signed = (i < coordinate_count) ||
            (type == PrimitiveType::TriQuadPrism && i == 2u) ||
            (type == PrimitiveType::Rhombus && i == 3u) ||
            (type == PrimitiveType::ProfileSweep && ((ps_sub == 1u && i == 2u) || (ps_sub == 2u && i == 3u))) ||
            (type == PrimitiveType::Gear && i == 5u);
        if (!std::isfinite(p[i]) || (!allow_signed && p[i] < 0))
            throw std::invalid_argument("Invalid SDF primitive parameter for bounds");
    }
    const double a = p[0], b = p[1];
    switch (type) {
    case PrimitiveType::Box:
    case PrimitiveType::RoundedBox: return symmetric(a / 2, b / 2, p[2] / 2.0);
    case PrimitiveType::Cylinder:
    case PrimitiveType::RoundedCylinder: return symmetric(a, b / 2, a);
    case PrimitiveType::Cone: return {{-a, 0, -a}, {a, b, a}};
    case PrimitiveType::RoundedCone: return symmetric(std::max(a, b), std::max(a, b), p[2] / 2.0);
    case PrimitiveType::Capsule:
    case PrimitiveType::RoundCone:
        return end_spheres({a, b, p[2]}, {p[3], p[4], p[5]}, p[6], type == PrimitiveType::Capsule ? p[6] : p[7]);
    case PrimitiveType::Torus: return symmetric(a + b, b, a + b);
    case PrimitiveType::Link: return symmetric(b + p[2], a + b + p[2], p[2]);
    case PrimitiveType::HexPrism: return symmetric(2 * a / std::sqrt(3.0), a, b / 2);
    case PrimitiveType::Coin: return symmetric(a, a, b / 2);
    case PrimitiveType::StretchedCylinder: return symmetric(std::max(a / 2, b), b, p[2] / 2.0);
    case PrimitiveType::Bicapsule: return end_spheres({0, 0, 0}, {0, 0, p[2]}, a, b);
    case PrimitiveType::Ellipsoid: return symmetric(a / 2.0, b / 2.0, p[2] / 2.0);
    case PrimitiveType::EllipticCylinder: return symmetric(a / 2.0, b / 2.0, p[2] / 2.0);
    case PrimitiveType::TriQuadPrism: {
        const double r = std::max(0.0, static_cast<double>(p[5]));
        return symmetric(std::max(a, std::abs(static_cast<double>(p[2])) + b) + r,
                         static_cast<double>(p[3]) + r,
                         static_cast<double>(p[4]) / 2.0 + r);
    }
    case PrimitiveType::Rhombus:
        return symmetric(a / 2.0, b / 2.0, static_cast<double>(p[2]) / 2.0);
    case PrimitiveType::TubeSeg: {
        const double r0 = static_cast<double>(p[1]);
        const double r1 = static_cast<double>(p[2]);
        const double r_max = std::max(r0, r1);
        const double rn = 0.5 * (r0 + r1);
        const double aspect = std::clamp(static_cast<double>(p[3]), 0.1, 10.0);
        const unsigned flags = static_cast<unsigned>(std::floor(std::max(static_cast<double>(p[7]), 0.0) + 1e-6));
        const unsigned style = flags & 3u;
        const unsigned sec = (flags >> 2) & 3u;
        const unsigned cap_s = (flags >> 4) & 3u;
        const unsigned cap_e = (flags >> 6) & 3u;
        const double rx = r_max;
        const double ry = (sec == 0u) ? r_max : std::max(rn * aspect + (r_max - rn), r_max * aspect);
        const bool has_rib = (style != 0u && p[4] > 1e-4f && p[5] > 1e-4f);
        const double A_eff = has_rib ? std::min(static_cast<double>(p[5]), 0.88 * std::min(r0, r1)) : 0.0;
        const double ext0 = (cap_s == 1u) ? 0.0 : ((cap_s == 2u && has_rib) ? std::max(0.05 * r0, r0 - A_eff) : r0);
        const double ext1 = (cap_e == 1u) ? 0.0 : ((cap_e == 2u && has_rib) ? std::max(0.05 * r1, r1 - A_eff) : r1);
        return {{-rx, -ry, -a - ext0}, {rx, ry, a + ext1}};
    }
    case PrimitiveType::TubeArc: {
        const double R = a;
        const double theta_h = std::clamp(b, 1e-4, 1.5707963267948966);
        const double r0 = static_cast<double>(p[2]);
        const double r1 = static_cast<double>(p[3]);
        const double r_max = std::max(r0, r1);
        const double rn = 0.5 * (r0 + r1);
        const double aspect = std::clamp(static_cast<double>(p[4]), 0.1, 10.0);
        const unsigned flags = static_cast<unsigned>(std::floor(std::max(static_cast<double>(p[7]), 0.0) + 1e-6));
        const unsigned sec = (flags >> 2) & 3u;
        const double ry = (sec == 0u) ? r_max : std::max(rn * aspect + (r_max - rn), r_max * aspect);
        const double x_min = R * std::cos(theta_h) - r_max;
        const double x_max = R + r_max;
        const double z_ext = R * std::sin(theta_h) + r_max;
        return {{x_min, -ry, -z_ext}, {x_max, ry, z_ext}};
    }
    case PrimitiveType::PolygonPrism: {
        const int mode = static_cast<int>(std::floor(std::clamp(static_cast<double>(p[6]), 0.0, 2.0) + 0.5));
        if (mode == 0) {
            const double rm = std::max(a, b);
            return symmetric(rm, rm, static_cast<double>(p[2]) / 2.0);
        }
        const double R = static_cast<double>(p[2]);
        return symmetric(R + a, R + a, a);
    }
    case PrimitiveType::ProfileSweep: {
        const unsigned flags = static_cast<unsigned>(std::floor(std::max(static_cast<double>(p[7]), 0.0) + 0.5));
        const unsigned mode = flags & 3u;
        const unsigned subkind = (flags >> 2) & 3u;
        if (subkind == 0u) {
            if (mode == 0u) return symmetric(a, b, static_cast<double>(p[2]));
            const double R = static_cast<double>(p[2]);
            return symmetric(R + a, R + a, b);
        }
        if (subkind == 1u) {
            const double max_u = std::max(a, std::abs(static_cast<double>(p[2])) + b) + static_cast<double>(p[5]);
            const double max_v = static_cast<double>(p[3]) + static_cast<double>(p[5]);
            if (mode == 0u) return symmetric(max_u, max_v, static_cast<double>(p[4]) + static_cast<double>(p[5]));
            const double R = static_cast<double>(p[4]);
            return symmetric(R + max_u, R + max_u, max_v);
        }
        if (mode == 0u) return symmetric(a, b, static_cast<double>(p[2]));
        const double R = static_cast<double>(p[2]);
        return symmetric(R + a, R + a, b);
    }
    case PrimitiveType::Contour2D: {
        const unsigned seg_cnt = static_cast<unsigned>(std::floor(std::max(static_cast<double>(p[1]), 0.0) + 0.5));
        const double hz = std::max(0.01, 0.5 * static_cast<double>(p[2]));
        const unsigned c_mode = static_cast<unsigned>(std::floor(std::max(static_cast<double>(p[7]), 0.0) * 0.1 + 1e-5));
        const double rr_extrude = std::clamp(static_cast<double>(p[3]), 0.0, std::max(0.0, hz - 1e-4));
        const double r_eff = (c_mode == 1u && seg_cnt > 0u) ? std::max(0.0, static_cast<double>(p[3])) : rr_extrude;
        const double hx = std::max(0.05, 0.5 * static_cast<double>(p[4])) + r_eff;
        const double hy = std::max(0.05, 0.5 * static_cast<double>(p[5])) + r_eff;
        if (c_mode == 1u && seg_cnt > 0u) {
            const double rm = std::max(0.0, static_cast<double>(p[6])) + hx;
            return symmetric(rm, hy, rm);
        }
        return symmetric(hx, hy, hz);
    }
    case PrimitiveType::TubeCurve: {
        const double hx = std::max(0.05, static_cast<double>(p[2]));
        const double hy = std::max(0.05, static_cast<double>(p[3]));
        const double hz = std::max(0.05, static_cast<double>(p[4]));
        return symmetric(hx, hy, hz);
    }
    case PrimitiveType::Gear: {
        const unsigned bits = static_cast<unsigned>(std::floor(std::max(p[7], 0.0f) + 0.5f));
        const unsigned N = std::clamp(bits & 127u, 4u, 96u);
        const unsigned kind = (bits >> 7u) & 3u;
        const unsigned ar_q = (bits >> 16u) & 63u;
        const double add_ratio = (ar_q == 0u) ? (1.0 / 2.25) : (0.15 + 0.70 * double(ar_q) / 63.0);
        const double p0 = std::max(0.05, static_cast<double>(p[0]));
        const double hz = 0.5 * std::max(0.02, static_cast<double>(p[1]));
        const double H = std::max(0.02, static_cast<double>(p[2]));
        const double add_h = H * add_ratio;
        const double ded_h = H - add_h;
        const double aux_r = std::max(0.0, static_cast<double>(p[6]));
        if (kind == 2u) {
            const double hx = 0.5 * double(N) * p0;
            const double back_h = std::max(aux_r, 0.1 * p0);
            return {{-hx, -(ded_h + back_h), -hz}, {hx, add_h, hz}};
        }
        if (kind == 1u) {
            const double r_root = p0 + ded_h;
            const double r_out = std::max(aux_r, r_root + 0.10 * p0);
            return symmetric(r_out, r_out, hz);
        }
        const double r_tip = p0 + add_h;
        return symmetric(r_tip, r_tip, hz);
    }
    default: throw std::invalid_argument("Missing SDF primitive bounds");
    }
}

float world_edge(double origin, double offset, bool lower) {
    const double value = origin + offset;
    // Остаток TwoSum сохраняет сторону округления, даже если перенос больше
    // габарита настолько, что сложение в double вернуло исходный центр.
    const double added = value - origin;
    const double residual = (origin - (value - added)) + (offset - added);
    constexpr double limit = std::numeric_limits<float>::max();
    if (!std::isfinite(value) || std::abs(value) > limit)
        throw std::overflow_error("World SDF bounds exceed float range");
    float packed = static_cast<float>(value);
    const bool inward = lower ? packed > value : packed < value;
    const bool lost_edge = packed == value && (lower ? residual < 0 : residual > 0);
    if (inward || lost_edge) {
        const float infinity = std::numeric_limits<float>::infinity();
        packed = std::nextafter(packed, lower ? -infinity : infinity);
    }
    if (!std::isfinite(packed)) throw std::overflow_error("World SDF bounds exceed float range");
    return packed;
}
}

Bounds3 primitive_bounds(PrimitiveType type, const sdf_engine::Transform& pose, const float params[8]) {
    const LocalBounds local = local_bounds(type, params);
    const double scale = pose.uniform_scale;
    double size_sum = 0;
    for (int j = 0; j < 3; ++j)
        size_sum += std::max(std::abs(local.lower[j]), std::abs(local.upper[j]));
    // Запас относится к размерам в локальной системе. Поэтому близкие мировые
    // границы после компенсации большого локального смещения остаются консервативны.
    const double guard = 16 * std::numeric_limits<float>::epsilon() * scale * size_sum;
    Bounds3 bounds;
    for (int i = 0; i < 3; ++i) {
        double lower = 0, upper = 0;
        for (int j = 0; j < 3; ++j) {
            const double projection = scale * pose.to_local[j][i];
            const double first = projection * local.lower[j], last = projection * local.upper[j];
            lower += std::min(first, last);
            upper += std::max(first, last);
        }
        bounds.lower[i] = world_edge(pose.position[i], lower - guard, true);
        bounds.upper[i] = world_edge(pose.position[i], upper + guard, false);
    }
    return bounds;
}
}
