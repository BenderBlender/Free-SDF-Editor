#include "atlas_texture_readback.h"
#include "brick_atlas_layout.h"
#include "s4_atlas_bake_bytecode.h"
#include "s4_atlas_sample_bytecode.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <numbers>
#include <span>
#include <stdexcept>
#include <vector>

namespace {
using Index = std::array<uint32_t, 3>;
using Point = std::array<double, 3>;

constexpr uint32_t side = 8;
constexpr uint32_t pitch = side - 1;
constexpr Index extent{2 * side, 2 * side, 2 * side};
constexpr size_t texel_count = static_cast<size_t>(extent[0]) * extent[1] * extent[2];
constexpr size_t direction_count = 10'000;
constexpr uint32_t brick_count = 8;
constexpr size_t histogram_bins = 40;
constexpr double histogram_width = 1.0 / histogram_bins;
constexpr float spacing = 1;
constexpr float band = 0.8660254037844386f;
constexpr float radius = 4.3f;
constexpr Point center{0.3125, -0.4375, 0.6875};
constexpr double bracket_half_width = 1.5 * spacing;
constexpr double texel_tolerance = 0.5 * static_cast<double>(band) / 32767.0 + 2.0e-6;
// Для дробной аппаратной выборки используем тот же абсолютный допуск, что и
// в стенде слотов R16_SNORM: половина шага формата плюс запас на float.
constexpr double probe_tolerance = texel_tolerance;

static_assert(radius > bracket_half_width);
static_assert(radius + bracket_half_width + 0.6875 < pitch * spacing);

constexpr auto placements() {
    std::array<sdf::AtlasBrickPlacement, brick_count> result{};
    for (uint32_t job = 0; job < brick_count; ++job) {
        // Каждая пара логических соседей расходится минимум по двум осям атласа.
        const uint32_t slot = 6 ^ ((job & 1) ? 3 : 0) ^ ((job & 2) ? 5 : 0) ^ ((job & 4) ? 7 : 0);
        for (size_t axis = 0; axis < 3; ++axis) {
            result[job].brick[axis] = (job & (1u << axis)) ? 0 : -1;
            result[job].slot[axis] = (slot >> axis) & 1u;
        }
    }
    return result;
}

constexpr auto bricks = placements();

sdf_engine::Edit make_sphere() {
    sdf_engine::Edit edit{};
    // Совпадающие концы бикапсулы переходят в точную сферу в sdf_round_cone.
    edit.type = sdf_engine::PrimitiveType::Bicapsule;
    edit.params[0] = radius;
    edit.params[1] = radius;
    for (size_t axis = 0; axis < 3; ++axis) {
        edit.transform.position[axis] = static_cast<float>(center[axis]);
    }
    return edit;
}

double reference_distance(const Point& point) {
    const double x = point[0] - center[0], y = point[1] - center[1], z = point[2] - center[2];
    return std::sqrt(x * x + y * y + z * z) - radius;
}

size_t atlas_offset(uint32_t job, Index local) {
    for (size_t axis = 0; axis < 3; ++axis) {
        local[axis] += bricks[job].slot[axis] * side;
    }
    return (static_cast<size_t>(local[2]) * extent[1] + local[1]) * extent[0] + local[0];
}

double decoded(int16_t value) {
    return std::clamp(static_cast<double>(value) / 32767.0, -1.0, 1.0) * band;
}

double trilinear(std::span<const int16_t> texels, uint32_t job, const Point& local) {
    Index lower{};
    Point fraction{};
    for (size_t axis = 0; axis < 3; ++axis) {
        const double coordinate = std::clamp(local[axis], 0.0, static_cast<double>(pitch));
        // На последнем texel используем последнюю ячейку с весом 1 правой грани.
        lower[axis] = std::min(pitch - 1, static_cast<uint32_t>(coordinate));
        fraction[axis] = coordinate - lower[axis];
    }
    double value = 0;
    for (uint32_t z = 0; z < 2; ++z) {
        for (uint32_t y = 0; y < 2; ++y) {
            for (uint32_t x = 0; x < 2; ++x) {
                const double weight = (x ? fraction[0] : 1 - fraction[0]) *
                                      (y ? fraction[1] : 1 - fraction[1]) *
                                      (z ? fraction[2] : 1 - fraction[2]);
                value += weight * decoded(texels[atlas_offset(job, {lower[0] + x, lower[1] + y, lower[2] + z})]);
            }
        }
    }
    return value;
}

double sample_world(std::span<const int16_t> texels, const Point& point) {
    Point local{};
    uint32_t job = 0;
    for (size_t axis = 0; axis < 3; ++axis) {
        const double coordinate = point[axis] / spacing;
        if (coordinate < -static_cast<double>(pitch) || coordinate > pitch) {
            return std::numeric_limits<double>::quiet_NaN();
        }
        if (coordinate >= 0) {
            job |= 1u << axis;
            local[axis] = coordinate;
        } else {
            local[axis] = coordinate + pitch;
        }
    }
    return trilinear(texels, job, local);
}

constexpr sdf::AtlasSample probe_for(uint32_t job, const Point& distance_from_origin) {
    sdf::AtlasSample sample{{}, job};
    for (size_t axis = 0; axis < 3; ++axis) {
        const float distance = static_cast<float>(distance_from_origin[axis]);
        sample.local[axis] = bricks[job].brick[axis] == 0 ? distance : pitch - distance;
    }
    return sample;
}

std::vector<sdf::AtlasSample> make_probes() {
    std::vector<sdf::AtlasSample> probes;
    for (uint32_t job = 0; job < brick_count; ++job) {
        for (const auto p : {Point{2.125, 2.5, 2.875}, Point{0.5, 1.5, 2}, Point{4.25, 1.125, 2.625}}) {
            probes.push_back(probe_for(job, p));
        }
    }
    for (uint32_t job = 0; job < brick_count; ++job) {
        for (size_t axis = 0; axis < 3; ++axis) {
            const uint32_t other = job | (1u << axis);
            if (other == job) continue;
            for (const auto uv : {std::array{3.25, 2.375}, std::array{4.875, 0.625}}) {
                // Двоичные доли и атлас 16³ задают точно представимые координаты фильтра.
                Point p{};
                p[(axis + 1) % 3] = uv[0];
                p[(axis + 2) % 3] = uv[1];
                probes.push_back(probe_for(job, p));
                probes.push_back(probe_for(other, p));
            }
        }
    }
    return probes;
}

double verify_texels(std::span<const int16_t> texels) {
    double maximum = 0;
    for (uint32_t job = 0; job < brick_count; ++job) {
        for (uint32_t z = 0; z < side; ++z) {
            for (uint32_t y = 0; y < side; ++y) {
                for (uint32_t x = 0; x < side; ++x) {
                    const Index local{x, y, z};
                    Point point{};
                    for (size_t axis = 0; axis < 3; ++axis) {
                        point[axis] = (static_cast<double>(bricks[job].brick[axis]) * pitch + local[axis]) * spacing;
                    }
                    const double expected = std::clamp(reference_distance(point), -static_cast<double>(band),
                                                       static_cast<double>(band));
                    const int16_t code = texels[atlas_offset(job, local)];
                    const double error = std::abs(decoded(code) - expected);
                    if (error > texel_tolerance) {
                        std::fprintf(stderr, "S4_SPHERE_TEXEL_MISMATCH job=%u local=%u,%u,%u code=%d error_mm=%.9g\n",
                                     job, x, y, z, code, error);
                        throw std::runtime_error("Atlas texel differs from the analytical sphere");
                    }
                    for (size_t axis = 0; axis < 3; ++axis) {
                        if (local[axis] != pitch || bricks[job].brick[axis] == 0) continue;
                        Index adjacent = local;
                        adjacent[axis] = 0;
                        if (code != texels[atlas_offset(job | (1u << axis), adjacent)]) {
                            throw std::runtime_error("Shared sphere texel differs between bricks");
                        }
                    }
                    maximum = std::max(maximum, error);
                }
            }
        }
    }
    return maximum;
}

double verify_probes(const AtlasTextureResult& atlas, std::span<const sdf::AtlasSample> probes) {
    double maximum = 0;
    for (size_t i = 0; i < probes.size(); ++i) {
        const auto& p = probes[i];
        const double expected = trilinear(atlas.texels, p.job_index, {p.local[0], p.local[1], p.local[2]});
        const double actual = atlas.samples[i];
        const double error = std::abs(actual - expected);
        if (!std::isfinite(actual) || error > probe_tolerance) {
            std::fprintf(stderr, "S4_SPHERE_PROBE_MISMATCH probe=%zu job=%u actual_mm=%.9g expected_mm=%.9g\n",
                         i, p.job_index, actual, expected);
            throw std::runtime_error("Hardware probe differs from decoded trilinear field");
        }
        maximum = std::max(maximum, error);
    }
    return maximum;
}

double radial_error(std::span<const int16_t> texels, const Point& direction) {
    const auto along = [&](double r) {
        return sample_world(texels, {center[0] + r * direction[0], center[1] + r * direction[1],
                                     center[2] + r * direction[2]});
    };
    double inner = radius - bracket_half_width, outer = radius + bracket_half_width;
    // Даже с зажимом запас 1.5h держит знаки на концах отрезка.
    // Проверяем знаки по считанному атласу, чтобы учесть пропуски и повреждение данных.
    if (!(along(inner) < 0 && along(outer) > 0)) return std::numeric_limits<double>::infinity();
    for (unsigned step = 0; step < 26; ++step) {
        const double middle = (inner + outer) * 0.5;
        const double value = along(middle);
        if (!std::isfinite(value)) return std::numeric_limits<double>::infinity();
        if (value == 0) return std::abs(middle - radius) / spacing;
        if (value < 0) inner = middle;
        else outer = middle;
    }
    return std::abs((inner + outer) * 0.5 - radius) / spacing;
}

int run(BenchGpuBudget& budget) {
    const std::array edits{make_sphere()};
    const std::array source{sdf::BrickInstruction{sdf::BrickInstructionKind::Edit, 0}};
    const auto probes = make_probes();
    const auto packed = sdf::pack_atlas_bake(edits, source, spacing, band, bricks, extent, probes);
    const auto constants = std::bit_cast<std::array<uint32_t, 8>>(packed.constants);
    const auto atlas = atlas_texture_readback(budget, s4_atlas_bake_bytecode, s4_atlas_sample_bytecode,
                                              packed.bytes, constants, extent, packed.constants.job_count,
                                              packed.constants.sample_count);
    if (atlas.texels.size() != texel_count || atlas.samples.size() != probes.size()) {
        throw std::runtime_error("Unexpected sphere atlas readback size");
    }
    const double max_texel_error = verify_texels(atlas.texels);
    const double max_probe_error = verify_probes(atlas, probes);

    std::array<double, direction_count> errors{};
    std::array<size_t, histogram_bins + 1> histogram{};
    size_t misses = 0, over_half = 0, over_one = 0;
    const double golden_angle = std::numbers::pi * (3.0 - std::sqrt(5.0));
    for (size_t i = 0; i < errors.size(); ++i) {
        const double z = 1.0 - 2.0 * (static_cast<double>(i) + 0.5) / direction_count;
        const double horizontal = std::sqrt(1.0 - z * z);
        const double phi = golden_angle * static_cast<double>(i);
        const double error = radial_error(atlas.texels, {horizontal * std::cos(phi), horizontal * std::sin(phi), z});
        errors[i] = error;
        over_half += error > 0.5;
        over_one += error > 1.0;
        if (std::isfinite(error)) {
            const size_t bin = static_cast<size_t>(std::min(1.0, error) * histogram_bins);
            ++histogram[bin];
        } else {
            ++misses;
        }
    }
    std::sort(errors.begin(), errors.end());
    constexpr size_t percentile_rank = (99 * direction_count + 99) / 100;
    const double p99 = errors[percentile_rank - 1], maximum = errors.back();
    const bool passed = misses == 0 && p99 <= 0.5 && maximum <= 1.0;

    std::printf("S4_SPHERE_HISTOGRAM bin_width_h=%.9g first_lower_h=0 overflow_lower_h=1 missing=%zu counts=",
                 histogram_width, misses);
    for (size_t bin = 0; bin < histogram.size(); ++bin) {
        std::printf("%s%zu", bin ? "," : "", histogram[bin]);
    }
    std::putchar('\n');
    std::printf("S4_SPHERE_%s points=%zu roots=%zu misses=%zu p99_h=%.9g max_h=%.9g over_0_5_h=%zu over_1_h=%zu "
                "fraction_over_0_5_h=%.9g fraction_over_1_h=%.9g center_mm=%.9g,%.9g,%.9g radius_mm=%.9g "
                "spacing_mm=%.9g band_mm=%.9g bricks=%u texels=%zu probes=%zu "
                "max_texel_error_mm=%.9g max_probe_error_mm=%.9g\n",
                passed ? "PASS" : "FAIL", direction_count, direction_count - misses, misses, p99, maximum,
                over_half, over_one, static_cast<double>(over_half) / direction_count,
                static_cast<double>(over_one) / direction_count, center[0], center[1], center[2], radius, spacing,
                band, brick_count, texel_count, probes.size(), max_texel_error, max_probe_error);
    return passed ? 0 : 1;
}
} // namespace

int main(int argc, char**) {
    if (argc == 1) return run_guarded_bench(run);
    std::fprintf(stderr, "Usage: atlas_surface_bench\n");
    return 1;
}
