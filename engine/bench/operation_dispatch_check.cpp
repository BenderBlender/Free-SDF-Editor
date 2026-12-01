#include "operation_dispatch_check.h"

#include "compute_readback.h"
#include "operation_dispatch_bytecode.h"
#include "sdf_cpu_api.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <limits>
#include <numeric>
#include <random>
#include <span>
#include <vector>

namespace {
using sdf_engine::BlendMode;
using sdf_engine::Operation;

struct Sample {
    uint32_t operation;
    uint32_t blend;
    float a;
    float b;
    float k;
    float band = 0;
};
static_assert(sizeof(Sample) == 24);
static_assert(offsetof(Sample, blend) == 4);
static_assert(offsetof(Sample, a) == 8);
static_assert(offsetof(Sample, b) == 12);
static_assert(offsetof(Sample, k) == 16);
static_assert(offsetof(Sample, band) == 20);

constexpr uint32_t operation_count = static_cast<uint32_t>(Operation::COUNT);
constexpr uint32_t blend_count = static_cast<uint32_t>(BlendMode::COUNT);
constexpr uint32_t combination_count = operation_count * blend_count;
constexpr double tolerance_mm = 1.0e-4;

std::vector<Sample> test_samples() {
    constexpr float step = 1.0f / 1024;
    constexpr float points[][3] = {
        {-2.0f, -3.0f, 2.5f}, {3.0f, 2.0f, 2.5f},
        {-1.0f, 0.75f, 2.5f}, {0.75f, -1.0f, 2.5f},
        {0.0f, 0.0f, 2.5f}, {-2.25f, -2.25f, 1.125f}, {2.25f, -2.25f, 1.125f},
        {0.125f, 1.125f - step, 1.0f}, {0.125f, 1.125f, 1.0f}, {0.125f, 1.125f + step, 1.0f},
        {-0.125f, 1.125f - step, 1.0f}, {-0.125f, 1.125f, 1.0f}, {-0.125f, 1.125f + step, 1.0f},
        {0.35f, -0.7f, 0.0f}, {0.4f, 1.1f, -1.5f},
    };
    constexpr uint32_t invalid = std::numeric_limits<uint32_t>::max();
    constexpr Sample invalid_samples[] = {
        {operation_count, 0, 2, -1, 1}, {invalid, 1, 2, -1, 1},
        {256, 2, 2, -1, 1}, {operation_count, 3, 2, -1, 1},
        {0, blend_count, 2, -1, 1}, {1, invalid, -2, -1, 1},
        {2, 256, -2, 1, 1}, {3, blend_count, -2, -1, 1},
        {invalid, invalid, -2, 1, 1},
    };
    constexpr float band = 8.0f;
    constexpr float band_k = 2.0f;
    constexpr float band_a[] = {-band, -0.0f, 0.0f, 3.5f, band};
    constexpr float band_b[] = {band + band_k, band + band_k + 1.0f};
    constexpr size_t sample_count = combination_count * (std::size(points) + std::size(band_a) * std::size(band_b))
                                  + std::size(invalid_samples);
    static_assert(combination_count == 20);
    static_assert(sample_count <= 2 * 4 * 64);
    std::vector<Sample> samples;
    samples.reserve(sample_count);
    for (uint32_t operation = 0; operation < operation_count; ++operation) {
        for (uint32_t blend = 0; blend < blend_count; ++blend) {
            for (const auto& point : points) {
                samples.push_back({operation, blend, point[0], point[1], point[2]});
            }
            for (float b : band_b) {
                for (float a : band_a) samples.push_back({operation, blend, a, b, band_k, band});
            }
        }
    }
    samples.insert(samples.end(), std::begin(invalid_samples), std::end(invalid_samples));
    // Перемешивание заставляет соседние потоки читать разные ID и параметры из буфера.
    std::mt19937 order(0x6a480021u);
    std::shuffle(samples.begin(), samples.end(), order);
    return samples;
}

double inverted_round_union(double a, double b, double k) {
    double hi = std::min(a, b);
    const double radius_squared = k * k;
    const auto inside_arc = [=](double level) {
        const double x = a - level;
        const double y = b - level;
        return x * x + y * y <= radius_squared;
    };
    if (!inside_arc(hi)) return hi;
    double lo = hi - k;
    // Сдвигаем обе координаты до первого пересечения с окружностью в положительном квадранте.
    for (int i = 0; i < 48; ++i) {
        const double mid = std::midpoint(lo, hi);
        if (inside_arc(mid)) hi = mid;
        else lo = mid;
    }
    return std::midpoint(lo, hi);
}

double round_union(double a, double b, double k) {
    double hi = std::min(a, b);
    double lo = std::max(a, b) - k;
    if (lo >= hi) return hi;
    // Ищем уровень, при котором точки в квадрате [0, k] лежат на дуге с центром (k, k).
    for (int i = 0; i < 48; ++i) {
        const double mid = std::midpoint(lo, hi);
        const double x = k - (a - mid);
        const double y = k - (b - mid);
        if (x * x + y * y <= k * k) lo = mid;
        else hi = mid;
    }
    return std::midpoint(lo, hi);
}

double reference_union(BlendMode blend, double a, double b, double k) {
    const double hard = std::min(a, b);
    if (k <= 0) return hard;
    switch (blend) {
        case BlendMode::Smooth: {
            const double t = std::clamp(0.5 + (b - a) / (2 * k), 0.0, 1.0);
            return std::lerp(b, a, t) - k * t * (1 - t);
        }
        case BlendMode::Chamfer: return std::min(hard, (a + b - k) / 2);
        case BlendMode::InvertedRound: return inverted_round_union(a, b, k);
        default: return hard;
    }
}

double reference_distance(const Sample& sample) {
    const double a = sample.a;
    const double b = sample.b;
    const double k = sample.k;
    if (sample.operation >= operation_count || sample.blend >= blend_count) return a;
    const auto blend = static_cast<BlendMode>(sample.blend);
    switch (static_cast<Operation>(sample.operation)) {
        case Operation::Union: return reference_union(blend, a, b, k);
        case Operation::Difference: return -reference_union(blend, -a, b, k);
        case Operation::Intersect: return -reference_union(blend, -a, -b, k);
        case Operation::Inset: {
            if (k <= 0) return a;
            const double cut = blend == BlendMode::Smooth ? -round_union(-a, b, k)
                                                          : -reference_union(blend, -a, b, k);
            return std::min(a + k, cut);
        }
        case Operation::Replace: return a;
        default: return a;
    }
}

struct Comparison {
    const char* name;
    double max_error = 0;
    size_t failures = 0;
    size_t worst_sample = 0;

    bool record(size_t index, double lhs, double rhs) {
        const double error = std::isfinite(lhs) && std::isfinite(rhs) ? std::abs(lhs - rhs)
                                                                     : std::numeric_limits<double>::infinity();
        if (error > max_error) {
            max_error = error;
            worst_sample = index;
        }
        if (error <= tolerance_mm) return false;
        ++failures;
        return true;
    }
};

uint32_t cutoff_expected_bits(const Sample& sample) {
    return std::bit_cast<uint32_t>(sample.operation == static_cast<uint32_t>(Operation::Intersect) ? sample.band
                                                                                                : sample.a);
}
} // namespace

int check_operation_dispatch(BenchGpuBudget& budget) {
    const auto samples = test_samples();
    const auto count = static_cast<uint32_t>(samples.size());
    std::vector<float> gpu(count);
    compute_readback(budget, operation_dispatch_bytecode, std::as_bytes(std::span(samples)),
                     gpu, std::span(&count, 1), count, 4);

    std::vector<float> cpu(count);
    std::vector<double> ref(count);
    Comparison gpu_cpu{"GPU-CPU"}, gpu_ref{"GPU-ref"}, cpu_ref{"CPU-ref"};
    size_t failures = 0;
    size_t invalid_samples = 0;
    size_t cutoff_samples = 0, cutoff_gpu_failures = 0, cutoff_cpu_failures = 0;
    size_t first_bad_cutoff = samples.size();
    for (size_t i = 0; i < samples.size(); ++i) {
        const auto& sample = samples[i];
        cpu[i] = sdf::apply_operation(static_cast<Operation>(sample.operation), static_cast<BlendMode>(sample.blend),
                                      sample.a, sample.b, sample.k);
        ref[i] = reference_distance(sample);
        bool cutoff_failed = false;
        if (sample.band > 0) {
            ++cutoff_samples;
            cpu[i] = std::clamp(cpu[i], -sample.band, sample.band);
            ref[i] = std::clamp(ref[i], -double(sample.band), double(sample.band));
            // На отсечении арифметика с нулевой поправкой может потерять знак нуля.
            const uint32_t expected = cutoff_expected_bits(sample);
            const bool gpu_failed = std::bit_cast<uint32_t>(gpu[i]) != expected;
            const bool cpu_failed = std::bit_cast<uint32_t>(cpu[i]) != expected;
            cutoff_gpu_failures += gpu_failed;
            cutoff_cpu_failures += cpu_failed;
            cutoff_failed = gpu_failed || cpu_failed;
            if (cutoff_failed && first_bad_cutoff == samples.size()) first_bad_cutoff = i;
        }
        const bool different_gpu_cpu = gpu_cpu.record(i, gpu[i], cpu[i]);
        const bool different_gpu_ref = gpu_ref.record(i, gpu[i], ref[i]);
        const bool different_cpu_ref = cpu_ref.record(i, cpu[i], ref[i]);
        if (different_gpu_cpu || different_gpu_ref || different_cpu_ref || cutoff_failed) ++failures;
        if (sample.operation >= operation_count || sample.blend >= blend_count) ++invalid_samples;
    }
    std::printf("G6 operation dispatch: %zu GPU samples, %u combinations, %zu invalid-ID cases, "
                "%zu failed samples, tolerance %.6f mm\n",
                samples.size(), combination_count, invalid_samples, failures, tolerance_mm);
    for (const Comparison& pair : {gpu_cpu, gpu_ref, cpu_ref}) {
        std::printf("  %s max error %.8g mm, %zu failures\n", pair.name, pair.max_error, pair.failures);
        if (pair.failures) {
            const size_t i = pair.worst_sample;
            const auto& sample = samples[i];
            std::printf("    worst sample %zu, op %u, blend %u, a %.8g, b %.8g, k %.8g mm\n",
                        i, sample.operation, sample.blend, sample.a, sample.b, sample.k);
            std::printf("    GPU %.8g, CPU %.8g, ref %.12g mm\n", gpu[i], cpu[i], ref[i]);
        }
    }
    std::printf("  bit-exact cutoff at and beyond B+k: %zu cases, GPU %zu failures, CPU %zu failures\n",
                cutoff_samples, cutoff_gpu_failures, cutoff_cpu_failures);
    if (first_bad_cutoff < samples.size()) {
        const size_t i = first_bad_cutoff;
        const auto& sample = samples[i];
        std::printf("    cutoff sample %zu, op %u, blend %u, a %.8g, b %.8g, k %.8g, B %.8g mm\n",
                    i, sample.operation, sample.blend, sample.a, sample.b, sample.k, sample.band);
        std::printf("    bits GPU 0x%08x, CPU 0x%08x, expected 0x%08x\n", std::bit_cast<uint32_t>(gpu[i]),
                    std::bit_cast<uint32_t>(cpu[i]), cutoff_expected_bits(sample));
    }
    return failures == 0 ? 0 : 1;
}
