#include "oracle_validator.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace {

struct Interval {
    double lo;
    double hi;
};

bool finite_edit(const OracleEdit& edit) {
    for (float value : edit.center) {
        if (!std::isfinite(value)) return false;
    }
    for (float value : edit.size) {
        if (!std::isfinite(value)) return false;
    }
    return true;
}

bool shape_interval(const OracleEdit& edit, double x, double y, Interval& out) {
    if (!finite_edit(edit)) return false;

    const double dx = x - static_cast<double>(edit.center[0]);
    const double dy = y - static_cast<double>(edit.center[1]);
    const double cz = static_cast<double>(edit.center[2]);
    double half_z = 0.0;

    switch (edit.shape) {
    case OracleShape::Box: {
        const double hx = std::abs(static_cast<double>(edit.size[0]));
        const double hy = std::abs(static_cast<double>(edit.size[1]));
        half_z = std::abs(static_cast<double>(edit.size[2]));
        if (std::abs(dx) > hx || std::abs(dy) > hy) return false;
        break;
    }
    case OracleShape::Sphere: {
        const double radius = std::abs(static_cast<double>(edit.size[0]));
        const double radial_sq = dx * dx + dy * dy;
        const double radius_sq = radius * radius;
        if (!std::isfinite(radial_sq) || radial_sq > radius_sq) return false;
        half_z = std::sqrt(std::max(0.0, radius_sq - radial_sq));
        break;
    }
    case OracleShape::CylinderZ: {
        const double radius = std::abs(static_cast<double>(edit.size[0]));
        const double radial_sq = dx * dx + dy * dy;
        if (!std::isfinite(radial_sq) || radial_sq > radius * radius) return false;
        half_z = std::abs(static_cast<double>(edit.size[1]));
        break;
    }
    default:
        return false;
    }

    out = {cz - half_z, cz + half_z};
    return std::isfinite(out.lo) && std::isfinite(out.hi);
}

void add_union(std::vector<Interval>& solid, Interval added) {
    solid.push_back(added);
    std::sort(solid.begin(), solid.end(), [](const Interval& a, const Interval& b) {
        return a.lo < b.lo || (a.lo == b.lo && a.hi < b.hi);
    });

    std::vector<Interval> merged;
    merged.reserve(solid.size());
    for (const Interval& current : solid) {
        if (merged.empty() || current.lo > merged.back().hi) {
            merged.push_back(current);
        } else {
            merged.back().hi = std::max(merged.back().hi, current.hi);
        }
    }
    solid.swap(merged);
}

void subtract_interval(std::vector<Interval>& solid, Interval cutter) {
    std::vector<Interval> remaining;
    remaining.reserve(solid.size() + 1);
    for (const Interval& source : solid) {
        if (cutter.hi < source.lo || cutter.lo > source.hi) {
            remaining.push_back(source);
            continue;
        }
        const double left_hi = std::min(source.hi, cutter.lo);
        if (source.lo < left_hi) remaining.push_back({source.lo, left_hi});
        const double right_lo = std::max(source.lo, cutter.hi);
        if (right_lo < source.hi) remaining.push_back({right_lo, source.hi});
    }
    solid.swap(remaining);
}

} // namespace

double oracle_reference_depth(std::span<const OracleEdit> edits, double x, double y) {
    if (!std::isfinite(x) || !std::isfinite(y)) {
        return std::numeric_limits<double>::infinity();
    }

    std::vector<Interval> solid;
    for (const OracleEdit& edit : edits) {
        Interval shape{};
        if (!shape_interval(edit, x, y, shape)) continue;

        if (edit.op == OracleOp::Union) {
            add_union(solid, shape);
        } else if (edit.op == OracleOp::Difference) {
            subtract_interval(solid, shape);
        }
    }
    for (const auto& interval : solid) {
        if (interval.lo >= -160.0) return interval.lo;
        if (interval.hi >= -160.0) return interval.hi;
    }
    return std::numeric_limits<double>::infinity();
}

namespace {

bool ray_slab_interval(double origin, double dir, double center, double half_extent, Interval& out) {
    if (dir == 0.0) {
        if (std::abs(origin - center) > half_extent) return false;
        out = {-std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity()};
        return true;
    }
    const double inv = 1.0 / dir;
    const double t0 = (center - half_extent - origin) * inv;
    const double t1 = (center + half_extent - origin) * inv;
    out = {std::min(t0, t1), std::max(t0, t1)};
    return std::isfinite(out.lo) && std::isfinite(out.hi);
}

bool ray_shape_interval(const OracleEdit& edit,
                        std::array<double, 3> origin,
                        std::array<double, 3> direction,
                        Interval& out) {
    if (!finite_edit(edit)) return false;
    const double mx = origin[0] - static_cast<double>(edit.center[0]);
    const double my = origin[1] - static_cast<double>(edit.center[1]);
    const double mz = origin[2] - static_cast<double>(edit.center[2]);

    switch (edit.shape) {
    case OracleShape::Box: {
        Interval ix{}, iy{}, iz{};
        if (!ray_slab_interval(origin[0], direction[0], edit.center[0], std::abs(double(edit.size[0])), ix) ||
            !ray_slab_interval(origin[1], direction[1], edit.center[1], std::abs(double(edit.size[1])), iy) ||
            !ray_slab_interval(origin[2], direction[2], edit.center[2], std::abs(double(edit.size[2])), iz))
            return false;
        out.lo = std::max({ix.lo, iy.lo, iz.lo});
        out.hi = std::min({ix.hi, iy.hi, iz.hi});
        return out.lo <= out.hi && std::isfinite(out.lo) && std::isfinite(out.hi);
    }
    case OracleShape::Sphere: {
        const double radius = std::abs(static_cast<double>(edit.size[0]));
        const double a = direction[0] * direction[0] + direction[1] * direction[1] + direction[2] * direction[2];
        if (!(a > 0.0) || !std::isfinite(a)) return false;
        const double b = mx * direction[0] + my * direction[1] + mz * direction[2];
        const double t_mid = -b / a;
        const double cx = mx + t_mid * direction[0];
        const double cy = my + t_mid * direction[1];
        const double cz = mz + t_mid * direction[2];
        const double d2 = cx * cx + cy * cy + cz * cz;
        if (!std::isfinite(d2) || d2 > radius * radius) return false;
        const double dt = std::sqrt(std::max(0.0, radius * radius - d2) / a);
        out = {t_mid - dt, t_mid + dt};
        return std::isfinite(out.lo) && std::isfinite(out.hi);
    }
    case OracleShape::CylinderZ: {
        const double radius = std::abs(static_cast<double>(edit.size[0]));
        const double half_z = std::abs(static_cast<double>(edit.size[1]));
        Interval iz{};
        if (!ray_slab_interval(origin[2], direction[2], edit.center[2], half_z, iz)) return false;
        const double a_xy = direction[0] * direction[0] + direction[1] * direction[1];
        Interval rxy{};
        if (a_xy == 0.0) {
            if (mx * mx + my * my > radius * radius) return false;
            rxy = {-std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity()};
        } else {
            const double b_xy = mx * direction[0] + my * direction[1];
            const double t_mid = -b_xy / a_xy;
            const double cx = mx + t_mid * direction[0];
            const double cy = my + t_mid * direction[1];
            const double d2 = cx * cx + cy * cy;
            if (!std::isfinite(d2) || d2 > radius * radius) return false;
            const double dt = std::sqrt(std::max(0.0, radius * radius - d2) / a_xy);
            rxy = {t_mid - dt, t_mid + dt};
        }
        out.lo = std::max(rxy.lo, iz.lo);
        out.hi = std::min(rxy.hi, iz.hi);
        return out.lo <= out.hi && std::isfinite(out.lo) && std::isfinite(out.hi);
    }
    default:
        return false;
    }
}

double oracle_primitive_distance(const OracleEdit& edit, std::array<double, 3> point) {
    const double x = point[0] - static_cast<double>(edit.center[0]);
    const double y = point[1] - static_cast<double>(edit.center[1]);
    const double z = point[2] - static_cast<double>(edit.center[2]);
    switch (edit.shape) {
    case OracleShape::Box: {
        const double dx = std::abs(x) - std::abs(static_cast<double>(edit.size[0]));
        const double dy = std::abs(y) - std::abs(static_cast<double>(edit.size[1]));
        const double dz = std::abs(z) - std::abs(static_cast<double>(edit.size[2]));
        const double inner = std::min(0.0, std::max({dx, dy, dz}));
        const double ox = std::max(0.0, dx), oy = std::max(0.0, dy), oz = std::max(0.0, dz);
        return inner + std::sqrt(ox * ox + oy * oy + oz * oz);
    }
    case OracleShape::Sphere:
        return std::sqrt(x * x + y * y + z * z) - std::abs(static_cast<double>(edit.size[0]));
    case OracleShape::CylinderZ: {
        const double radial = std::sqrt(x * x + y * y) - std::abs(static_cast<double>(edit.size[0]));
        const double axial = std::abs(z) - std::abs(static_cast<double>(edit.size[1]));
        const double inner = std::min(0.0, std::max(radial, axial));
        const double ox = std::max(0.0, radial), oz = std::max(0.0, axial);
        return inner + std::sqrt(ox * ox + oz * oz);
    }
    default:
        return std::numeric_limits<double>::infinity();
    }
}

} // namespace

double oracle_reference_ray_depth(std::span<const OracleEdit> edits,
                                  std::array<double, 3> origin,
                                  std::array<double, 3> direction,
                                  double near_t,
                                  double far_t) {
    for (size_t i = 0; i < 3; ++i) {
        if (!std::isfinite(origin[i]) || !std::isfinite(direction[i]))
            return std::numeric_limits<double>::infinity();
    }
    if (!std::isfinite(near_t) || !std::isfinite(far_t) || near_t > far_t)
        return std::numeric_limits<double>::infinity();

    std::vector<Interval> solid;
    for (const OracleEdit& edit : edits) {
        Interval shape{};
        if (!ray_shape_interval(edit, origin, direction, shape)) continue;
        if (edit.op == OracleOp::Union) {
            add_union(solid, shape);
        } else if (edit.op == OracleOp::Difference) {
            subtract_interval(solid, shape);
        }
    }
    for (const auto& interval : solid) {
        if (interval.lo >= near_t && interval.lo <= far_t) return interval.lo;
        if (interval.hi >= near_t && interval.lo < near_t) return near_t;
    }
    return std::numeric_limits<double>::infinity();
}

double oracle_scene_field(std::span<const OracleEdit> edits, std::array<double, 3> point) {
    double accumulated = std::numeric_limits<double>::infinity();
    for (const auto& edit : edits) {
        const double d = oracle_primitive_distance(edit, point);
        accumulated = edit.op == OracleOp::Union ? std::min(accumulated, d)
                                                 : std::max(accumulated, -d);
    }
    return accumulated;
}
