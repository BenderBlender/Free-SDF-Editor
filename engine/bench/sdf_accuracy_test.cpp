#include "compute_readback.h"
#include "primitive_dispatch_check.h"
#include "operation_dispatch_check.h"
#include "world_transform_check.h"
#include "sdf_accuracy_bytecode.h"
#include "../src/sdf_reference.h"
#include "sdf_core_cpu.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <exception>
#include <limits>
#include <string_view>
#include <vector>

namespace {
constexpr float tolerance_mm = 1.0e-4f;
constexpr const char* cases[] = {
#define G6_CASE(name, expr) #name,
#include "sdf_accuracy_cases.inc"
#undef G6_CASE
};
using Distances = std::array<float, std::size(cases)>;

Distances reference(sdf::float3 p) {
    using float3 = sdf::float3;
    float a = sdf::sphere(p, 50.0f);
    float b = sdf::sphere(sdf::translate(p, float3(30, 0, 0)), 40.0f);
    return {
#define P(name) sdf::name
#define OP(name) sdf::op_##name
#define G6_CASE(name, expr) expr,
#include "sdf_accuracy_cases.inc"
#undef P
#undef OP
#undef G6_CASE
    };
}

Distances shared_cpu(sdf::float3 point) {
    float3 p(point.x, point.y, point.z);
    float a = sdf_sphere(p, 50.0f);
    float b = sdf_sphere(sdf_translate(p, float3(30, 0, 0)), 40.0f);
    return {
#define P(name) sdf_##name
#define OP(name) sdf_##name
#define G6_CASE(name, expr) expr,
#include "sdf_accuracy_cases.inc"
#undef P
#undef OP
#undef G6_CASE
    };
}

std::vector<sdf::float3> test_points() {
    // Чётная сетка пропускает начало координат, оси и характерные точки поверхностей.
    std::vector<sdf::float3> points{
        {0,0,0}, {50,0,0}, {40,30,20}, {0,35,0}, {20,35,0}, {48,0,0},
        {0,48,0}, {0,24,0}, {12,24,0}, {24,0,0}, {-13,5,11}, {27,-33,9}, {2,1,-4},
        {3,0,0}, {3,4,1}, {0,7,0}, {0,8,0}, {0,5,0}, {0,0,4}, {0.01f,0,3.99f},
        {0,12,0}, {0,12,9}, {0,0,-9}, {8*std::sqrt(3.0f),0,9}, {7,12,10},
        {6,0,0}, {4.5f,0,1.5f}, {5.56066f,0,1.06066f}, {0,0,-5},
        {4,3,2.5f}, {7,0,2.5f}, {0,3,-2.5f}, {8,0,3.5f},
        {0,0,-4.5f}, {0,0,4.5f}, {6,0,-4.5f}, {2.5f,0,4.5f}, {4.25f,0,0},
        {0,0,-4}, {0,0,8}, {0,0,6}, {3.77f,0,1.34f}, {1.89f,0,6.67f},
        {0,18,0}, {0,0,8}, {49.5f,0,0}, {0,0.25f,0}, {30,0,0}, {0,12,0}, {3,14,10}, {-4,12,8}
    };
    constexpr int side = 32;
    const auto coord = [](int i) { return (2.0f * i / (side - 1) - 1.0f) * 100.0f; };
    for (int z = 0; z < side; ++z)
        for (int y = 0; y < side; ++y)
            for (int x = 0; x < side; ++x)
                points.push_back({coord(x), coord(y), coord(z)});
    return points;
}

struct Errors {
    float gpu_cpu = 0, gpu_ref = 0, cpu_ref = 0;
    size_t worst_point = 0;
    unsigned failures = 0;
};

float error_mm(float a, float b) {
    if (!std::isfinite(a) || !std::isfinite(b)) return std::numeric_limits<float>::infinity();
    return std::abs(a - b);
}

int run(BenchGpuBudget& budget) {
    auto points = test_points();
    static_assert(sizeof(sdf::float3) == 12);
    const uint32_t count = static_cast<uint32_t>(points.size());
    std::vector<float> gpu(points.size() * std::size(cases));
    compute_readback(budget, sdf_accuracy_bytecode, std::as_bytes(std::span(points)), gpu, std::span(&count, 1),
                     count, 65535);
    std::array<Errors, std::size(cases)> errors{};
    for (size_t i = 0; i < points.size(); ++i) {
        const auto ref = reference(points[i]);
        const auto cpu = shared_cpu(points[i]);
        for (size_t j = 0; j < errors.size(); ++j) {
            const float value = gpu[j * points.size() + i];
            const float gc = error_mm(value, cpu[j]), gr = error_mm(value, ref[j]), cr = error_mm(cpu[j], ref[j]);
            auto& e = errors[j];
            const float worst = std::max({gc, gr, cr});
            if (worst > std::max({e.gpu_cpu, e.gpu_ref, e.cpu_ref})) e.worst_point = i;
            if (worst > tolerance_mm) ++e.failures;
            e.gpu_cpu = std::max(e.gpu_cpu, gc);
            e.gpu_ref = std::max(e.gpu_ref, gr);
            e.cpu_ref = std::max(e.cpu_ref, cr);
        }
    }
    std::printf("Points: %zu, tolerance: %.6f mm\n", points.size(), tolerance_mm);
    std::printf("%-22s %12s %12s %12s %8s\n", "Case", "GPU-CPU", "GPU-ref", "CPU-ref", "Failures");
    size_t passed = 0;
    for (size_t i = 0; i < errors.size(); ++i) {
        const auto& e = errors[i];
        std::printf("%-22s %12.8f %12.8f %12.8f %8u\n", cases[i], e.gpu_cpu, e.gpu_ref, e.cpu_ref, e.failures);
        if (e.failures) {
            const auto& p = points[e.worst_point];
            std::printf("  worst point (%.8g, %.8g, %.8g) mm\n", p.x, p.y, p.z);
        } else {
            ++passed;
        }
    }
    std::printf("G6: %zu/%zu cases passed (%zu GPU distances)\n", passed, errors.size(), gpu.size());
    if (passed != errors.size()) return 1;
    if (check_primitive_dispatch(budget) != 0) return 1;
    if (check_operation_dispatch(budget) != 0) return 1;
    return check_world_transform(budget);
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 1) return run_guarded_bench(run);
    if (argc == 2 && std::string_view(argv[1]) == "--s1-speed")
        return run_guarded_bench(check_primitive_speed);
    std::fprintf(stderr, "Usage: sdf_accuracy_test [--s1-speed]\n");
    return 1;
}
