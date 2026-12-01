#include "primitive_dispatch_check.h"

#include "compute_readback.h"
#include "primitive_dispatch_bytecode.h"
#include "sdf_cpu_api.h"
#include "../src/sdf_reference.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <limits>
#include <span>
#include <vector>

namespace {
using sdf_engine::PrimitiveType;

struct Sample {
    sdf::float3 point;
    uint32_t type;
    float params[8];
};
static_assert(sizeof(Sample) == 48);
static_assert(offsetof(Sample, type) == 12);
static_assert(offsetof(Sample, params) == 16);

struct Dimensions {
    float params[8];
    sdf::float3 feature;
};

struct Fixture {
    PrimitiveType type;
    Dimensions variants[2];
};

// Разные размеры и координаты выявляют перестановку параметров, неверную ось и ошибку полной высоты.
constexpr Fixture fixtures[] = {
    {PrimitiveType::Box, {{{18, 10, 26}, {9, 2, -4}}, {{5, 16, 8}, {1, 8, -2}}}},
    {PrimitiveType::RoundedBox, {{{18, 12, 24, 2}, {8, 5, 11}}, {{7, 14, 11, 1}, {3, 6, -5}}}},
    {PrimitiveType::Cylinder, {{{7, 22}, {7, -11, 0}}, {{11, 9}, {0, 4.5f, -11}}}},
    {PrimitiveType::RoundedCylinder, {{{8, 22, 3}, {7, 10, 0}}, {{5, 8, 1}, {0, -3.5f, -4}}}},
    {PrimitiveType::Cone, {{{8, 22}, {4, 11, 0}}, {{13, 6}, {0, 3, -6.5f}}}},
    {PrimitiveType::RoundedCone, {{{8, 3, 18, 2}, {7, 0, -8}}, {{4, 9, 12, 1}, {0, 8, 5}}}},
    {PrimitiveType::Capsule, {{{-2, 3, -5, 4, -7, 8, 2}, {-4, 3, -5}},
                              {{-3, -5, 4, 8, 2, -3, 4}, {12, 2, -3}}}},
    {PrimitiveType::RoundCone, {{{-5, 3, -4, 6, -3, 5, 2, 4}, {10, -3, 5}},
                                {{-8, -2, 5, 3, 6, -4, 5, 1.5f}, {-13, -2, 5}}}},
    {PrimitiveType::Torus, {{{9, 2}, {0, 2, 9}}, {{5, 1.25f}, {-6.25f, 0, 0}}}},
    {PrimitiveType::Link, {{{5, 4, 1.5f}, {0, 9, 1.5f}}, {{2, 6, 1}, {6, -1, 1}}}},
    {PrimitiveType::HexPrism, {{{6, 17}, {1, 6, 8.5f}}, {{9, 6}, {-3, -9, 3}}}},
    {PrimitiveType::Coin, {{{7, 3}, {7, 0, 0}}, {{11, 9}, {0, -11, 0}}}},
    {PrimitiveType::StretchedCylinder, {{{20, 3, 8}, {10, 0, 4}}, {{15, 5, 10}, {-7.5f, 0, -5}}}},
    {PrimitiveType::Bicapsule, {{{4, 2, 7}, {0, 0, 9}}, {{1.5f, 5, 9}, {0, 0, 14}}}},
    {PrimitiveType::Ellipsoid, {{{20, 10, 6}, {10, 0, 0}}, {{14, 0.5f, 14}, {0, 0.25f, 0}}}},
    {PrimitiveType::EllipticCylinder, {{{18, 10, 14, 2}, {9, 0, 0}}, {{8, 20, 10, 1}, {0, -10, 0}}}},
    {PrimitiveType::TriQuadPrism, {{{10, 4, 2, 7, 12, 1}, {2, 8, 0}}, {{8, 0, -3, 6, 10, 0}, {-3, 6, 5}}}},
    {PrimitiveType::Rhombus, {{{10, 12, 8, 2, 1}, {0, 0, 4}}, {{8, 10, 6, -1.5f, 0}, {4, -1.5f, 0}}}},
    {PrimitiveType::TubeSeg, {{{6, 2.5f, 3.5f, 1.2f, 2.5f, 0.6f, 0, 2054}, {0, 0, 9.5f}},
                              {{5, 4, 2, 1, 0, 0, 0, 80}, {4, 0, -5}}}},
    {PrimitiveType::TubeArc, {{{7, 1.0f, 2, 2, 1, 0, 0, 64}, {9, 0, 0}},
                              {{6, 1.0f, 2.5f, 2.0f, 1, 3.0f, 0.5f, 2129.0f},
                               {3.2418138f, 0, -5.0488259f}}}},
    {PrimitiveType::PolygonPrism, {{{8, 8, 12, 5, 0.5f, 0, 0}, {0, 8, 0}},
                                   {{2.5f, 2.5f, 7, 6, 0, 0, 2}, {7, 0, 2.5f}}}},
    {PrimitiveType::ProfileSweep, {{{6, 5, 4, 2, 0, 0, 0, 0}, {5, 4, 0}},
                                   {{2, 0, 0, 2, 7, 0, 0, 6}, {7, 0, 2}}}},
    {PrimitiveType::Contour2D, {{{0, 0, 8, 1, 10, 6, 0, 0}, {5, 0, 0}},
                                {{0, 0, 10, 0.5f, 6, 12, 0, 0}, {0, 6, 0}}}},
    {PrimitiveType::TubeCurve, {{{0, 0, 4, 3, 5, 0, 0, 0}, {4, 0, 0}},
                                {{0, 0, 2.5f, 6, 3.5f, 0, 0, 0}, {0, 6, 0}}}},
    {PrimitiveType::Gear, {{{7.0f, 6.0f, 2.2f, 0.34906585f, 0.25f, 0.06f, 2.0f, float(14u | (16u << 10u) | (28u << 16u))}, {7.0f, 0.0f, 2.5f}},
                           {{8.0f, 5.0f, 1.8f, 0.34906585f, 0.15f, -0.04f, 11.0f, float(16u | (1u << 7u) | (1u << 9u) | (8u << 10u))}, {8.0f, 2.0f, 0.0f}}}},
};

constexpr uint32_t invalid_type = std::numeric_limits<uint32_t>::max();
constexpr float invalid_distance = std::numeric_limits<float>::max();
constexpr float tolerance_mm = 1.0e-4f;

std::vector<Sample> test_samples() {
    constexpr sdf::float3 grid[] = {
        {-7, -5, -3}, {-7, -5, 6}, {-7, 4, -3}, {-7, 4, 6},
        {8, -5, -3}, {8, -5, 6}, {8, 4, -3}, {8, 4, 6}
    };
    static_assert(std::size(fixtures) == static_cast<size_t>(PrimitiveType::COUNT));
    constexpr size_t sample_count = 2 * std::size(fixtures) * (std::size(grid) + 1) + 1;
    static_assert(sample_count <= 8 * 64);
    std::vector<Sample> samples;
    samples.reserve(sample_count);
    for (size_t point = 0; point <= std::size(grid); ++point) {
        for (size_t variant = 0; variant < 2; ++variant) {
            for (const Fixture& fixture : fixtures) {
                const auto& dimensions = fixture.variants[variant];
                Sample sample{point == std::size(grid) ? dimensions.feature : grid[point],
                              static_cast<uint32_t>(fixture.type), {}};
                std::copy_n(dimensions.params, 8, sample.params);
                samples.push_back(sample);
            }
        }
    }
    samples.push_back({{1, -2, 3}, invalid_type, {7, 11, 13}});
    return samples;
}

float reference_distance(const Sample& sample) {
    const auto& p = sample.point;
    const float* a = sample.params;
    switch (static_cast<PrimitiveType>(sample.type)) {
        case PrimitiveType::Box: return sdf::box(p, {a[0] / 2, a[1] / 2, a[2] / 2});
        case PrimitiveType::RoundedBox: return sdf::rounded_box(p, {a[0] / 2, a[1] / 2, a[2] / 2}, a[3]);
        case PrimitiveType::Cylinder: return sdf::capped_cylinder_y(p, a[0], a[1] / 2);
        case PrimitiveType::RoundedCylinder: return sdf::rounded_cylinder_y(p, a[0], a[1] / 2, a[2]);
        case PrimitiveType::Cone: return sdf::cone_y(p, a[0], a[1]);
        case PrimitiveType::RoundedCone: return sdf::rounded_frustum_z(p, a[2] / 2, a[0], a[1], a[3]);
        case PrimitiveType::Capsule: return sdf::capsule(p, {a[0], a[1], a[2]}, {a[3], a[4], a[5]}, a[6]);
        case PrimitiveType::RoundCone: return sdf::round_cone(p, {a[0], a[1], a[2]}, {a[3], a[4], a[5]}, a[6], a[7]);
        case PrimitiveType::Torus: return sdf::torus_xz(p, a[0], a[1]);
        case PrimitiveType::Link: return sdf::link(p, a[0], a[1], a[2]);
        case PrimitiveType::HexPrism: return sdf::hex_prism_z(p, a[0], a[1] / 2);
        case PrimitiveType::Coin: return sdf::coin_z(p, a[0], a[1] / 2);
        case PrimitiveType::StretchedCylinder: return sdf::stretched_cylinder_z(p, a[0] / 2, a[1], a[2] / 2);
        case PrimitiveType::Bicapsule: return sdf::bicapsule_z(p, a[0], a[1], a[2]);
        case PrimitiveType::Ellipsoid: return sdf::ellipsoid(p, {a[0] / 2, a[1] / 2, a[2] / 2});
        case PrimitiveType::EllipticCylinder: return sdf::elliptic_cylinder_z(p, a[0] / 2, a[1] / 2, a[2] / 2, a[3]);
        case PrimitiveType::TriQuadPrism: return sdf::tri_quad_prism_z(p, a[0], a[1], a[2], a[3], a[4] / 2, a[5]);
        case PrimitiveType::Rhombus: return sdf::rhombus_z(p, a[0] / 2, a[1] / 2, a[2] / 2, a[3], a[4]);
        case PrimitiveType::TubeSeg: return sdf::tube_seg(p, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
        case PrimitiveType::TubeArc: return sdf::tube_arc(p, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
        case PrimitiveType::PolygonPrism: return sdf::polygon_prism_z(p, a[0], a[1], a[2], a[3], a[4], a[5], a[6]);
        case PrimitiveType::ProfileSweep: return sdf::profile_sweep_z(p, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
        case PrimitiveType::Contour2D: {
            const float hz = std::max(0.01f, 0.5f * a[2]);
            const float rr = std::clamp(a[3], 0.0f, std::max(0.0f, hz - 1.0e-4f));
            return sdf::box(p, {std::max(0.05f, 0.5f * a[4]), std::max(0.05f, 0.5f * a[5]), std::max(hz - rr, 0.0f)}) - rr;
        }
        case PrimitiveType::TubeCurve:
            return sdf::box(p, {std::max(a[2], 0.05f), std::max(a[3], 0.05f), std::max(a[4], 0.05f)});
        case PrimitiveType::Gear:
            return sdf::gear_z(p, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
        default: return invalid_distance;
    }
}

float error_mm(float a, float b) {
    if (!std::isfinite(a) || !std::isfinite(b)) return std::numeric_limits<float>::infinity();
    return std::abs(a - b);
}

constexpr uint32_t speed_sample_count = 1000;

std::vector<Sample> speed_samples() {
    std::vector<Sample> samples;
    samples.reserve(speed_sample_count);
    for (size_t i = 0; i < speed_sample_count; ++i) {
        const size_t fixture_index = i % std::size(fixtures);
        const size_t cycle = i / std::size(fixtures);
        const auto& fixture = fixtures[fixture_index];
        const auto& dimensions = fixture.variants[(cycle + fixture_index) % 2];
        const size_t point = cycle / 2;
        const sdf::float3 position{-7.0f + 5.0f * float(point % 4),
                                   -5.0f + 4.0f * float(point / 4 % 3),
                                   -3.0f + 4.0f * float(point / 12)};
        Sample sample{position, static_cast<uint32_t>(fixture.type), {}};
        std::copy_n(dimensions.params, 8, sample.params);
        samples.push_back(sample);
    }
    return samples;
}
} // namespace

int check_primitive_dispatch(BenchGpuBudget& budget) {
    const auto samples = test_samples();
    const auto count = static_cast<uint32_t>(samples.size());
    std::vector<float> gpu(samples.size());
    compute_readback(budget, primitive_dispatch_bytecode, std::as_bytes(std::span(samples)),
                     gpu, std::span(&count, 1), count, 8);

    float max_gpu_cpu = 0, max_gpu_ref = 0, max_cpu_ref = 0, worst_error = 0;
    size_t failures = 0, worst_sample = 0;
    for (size_t i = 0; i < samples.size(); ++i) {
        const auto& sample = samples[i];
        const auto& p = sample.point;
        const float cpu = sdf::eval_primitive(static_cast<PrimitiveType>(sample.type),
                                              sdf::Vec3(p.x, p.y, p.z), sample.params);
        const float ref = reference_distance(sample);
        const float gpu_cpu = error_mm(gpu[i], cpu);
        const float gpu_ref = error_mm(gpu[i], ref);
        const float cpu_ref = error_mm(cpu, ref);
        max_gpu_cpu = std::max(max_gpu_cpu, gpu_cpu);
        max_gpu_ref = std::max(max_gpu_ref, gpu_ref);
        max_cpu_ref = std::max(max_cpu_ref, cpu_ref);
        const float worst_pair = std::max({gpu_cpu, gpu_ref, cpu_ref});
        if (worst_pair > worst_error) {
            worst_error = worst_pair;
            worst_sample = i;
        }
        if (worst_pair > tolerance_mm) ++failures;
    }
    std::printf("G6 primitive dispatch: %zu GPU samples, %zu failures, tolerance %.6f mm\n",
                samples.size(), failures, tolerance_mm);
    std::printf("  max errors (mm): GPU-CPU %.8g, GPU-ref %.8g, CPU-ref %.8g\n",
                max_gpu_cpu, max_gpu_ref, max_cpu_ref);
    if (failures) {
        const auto& sample = samples[worst_sample];
        std::printf("  worst sample %zu, type %u, point (%.8g, %.8g, %.8g) mm\n",
                    worst_sample, sample.type, sample.point.x, sample.point.y, sample.point.z);
    }
    return failures == 0 ? 0 : 1;
}

int check_primitive_speed(BenchGpuBudget& budget) {
    constexpr double cpu_limit_ms = 10.0;
    constexpr double gpu_limit_ms = 0.5;
    constexpr size_t repeats = 3;
    const auto samples = speed_samples();
    const auto inputs = std::as_bytes(std::span(samples));
    const auto constants = std::span(&speed_sample_count, 1);
    std::vector<float> cpu(speed_sample_count), gpu(speed_sample_count), ref(speed_sample_count);
    for (size_t i = 0; i < samples.size(); ++i) {
        ref[i] = reference_distance(samples[i]);
        if (!std::isfinite(ref[i])) {
            std::printf("S1 primitive speed: non-finite reference at sample %zu, type %u\n", i, samples[i].type);
            return 1;
        }
    }

    std::array<double, repeats> cpu_ms{}, gpu_ms{};
    size_t total_failures = 0;
    std::printf("S1 primitive speed: %u evaluations per repeat, accuracy tolerance %.6f mm\n",
                speed_sample_count, tolerance_mm);
    for (size_t repeat = 0; repeat < repeats; ++repeat) {
        std::fill(cpu.begin(), cpu.end(), std::numeric_limits<float>::quiet_NaN());
        const auto started = std::chrono::steady_clock::now();
        for (size_t i = 0; i < samples.size(); ++i) {
            const auto& sample = samples[i];
            const auto& p = sample.point;
            cpu[i] = sdf::eval_primitive(static_cast<PrimitiveType>(sample.type),
                                         sdf::Vec3(p.x, p.y, p.z), sample.params);
        }
        const auto finished = std::chrono::steady_clock::now();
        cpu_ms[repeat] = std::chrono::duration<double, std::milli>(finished - started).count();
        gpu_ms[repeat] = 1000.0 * compute_readback(budget, primitive_dispatch_bytecode, inputs, gpu,
                                                  constants, speed_sample_count, 4);

        size_t failures = 0, worst_sample = 0;
        float max_error = 0;
        for (size_t i = 0; i < samples.size(); ++i) {
            const float error = std::max({error_mm(cpu[i], gpu[i]), error_mm(cpu[i], ref[i]),
                                          error_mm(gpu[i], ref[i])});
            if (error > max_error) {
                max_error = error;
                worst_sample = i;
            }
            if (error > tolerance_mm) ++failures;
        }
        total_failures += failures;
        std::printf("  repeat %zu: CPU %.6f ms, GPU Dispatch %.6f ms, max error %.8g mm, %zu failures\n",
                    repeat + 1, cpu_ms[repeat], gpu_ms[repeat], max_error, failures);
        if (failures) {
            const auto& sample = samples[worst_sample];
            const auto& p = sample.point;
            std::printf("    worst sample %zu, type %u, point (%.8g, %.8g, %.8g) mm, CPU %.8g, GPU %.8g, ref %.8g\n",
                        worst_sample, sample.type, p.x, p.y, p.z, cpu[worst_sample], gpu[worst_sample],
                        ref[worst_sample]);
        }
    }

    std::sort(cpu_ms.begin(), cpu_ms.end());
    std::sort(gpu_ms.begin(), gpu_ms.end());
    const double cpu_median = cpu_ms[repeats / 2];
    const double gpu_median = gpu_ms[repeats / 2];
    std::printf("  medians: CPU %.6f ms (< %.1f ms), GPU Dispatch %.6f ms (< %.1f ms)\n",
                cpu_median, cpu_limit_ms, gpu_median, gpu_limit_ms);
    return total_failures == 0 && cpu_median < cpu_limit_ms && gpu_median < gpu_limit_ms ? 0 : 1;
}
