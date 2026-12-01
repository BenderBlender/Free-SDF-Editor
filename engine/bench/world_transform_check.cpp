#include "world_transform_check.h"

#include "compute_readback.h"
#include "sdf_cpu_api.h"
#include "sdf_types.h"
#include "world_transform_bytecode.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <limits>
#include <numbers>
#include <random>
#include <span>
#include <type_traits>
#include <vector>

namespace {
using sdf_engine::PrimitiveType;
using sdf_engine::Transform;

struct Sample {
    Transform transform;
    float world[3];
    uint32_t type;
    float params[8];
};

static_assert(std::is_standard_layout_v<Sample> && std::is_trivially_copyable_v<Sample>);
static_assert(sizeof(Transform) == 64 && alignof(Transform) == 16);
static_assert(offsetof(Transform, to_local) == 0 && sizeof(Transform::to_local) == 48);
static_assert(sizeof(Transform::to_local[0]) == 16);
static_assert(offsetof(Transform, position) == 48 && offsetof(Transform, uniform_scale) == 60);
static_assert(sizeof(Sample) == 112 && offsetof(Sample, transform) == 0);
static_assert(offsetof(Sample, world) == 64 && offsetof(Sample, type) == 76 && offsetof(Sample, params) == 80);

using Vec3d = std::array<double, 3>;

struct Pose {
    Vec3d origin;
    Vec3d axis;
    double angle;
    float scale;
};

struct Shape {
    PrimitiveType type;
    float params[8];
};

struct TestCase {
    Sample sample;
    std::array<double, 4> expected;
    size_t pose;
};

constexpr float invalid_distance = std::numeric_limits<float>::max();
constexpr double tolerance_mm = 1.0e-4;

Vec3d world_position(const Vec3d& local, const Pose& pose, const Vec3d& axis) {
    const auto [x, y, z] = axis;
    const Vec3d cross{y * local[2] - z * local[1], z * local[0] - x * local[2], x * local[1] - y * local[0]};
    const double dot = x * local[0] + y * local[1] + z * local[2];
    const double sine = std::sin(pose.angle);
    const double cosine = std::cos(pose.angle);
    // Прямое вращение по Родригесу строит вход без чтения обратной матрицы из Transform.
    Vec3d world{};
    for (size_t i = 0; i < world.size(); ++i) {
        const double rotated = cosine * local[i] + sine * cross[i] + (1 - cosine) * dot * axis[i];
        world[i] = pose.origin[i] + pose.scale * rotated;
    }
    return world;
}

double local_distance(const Shape& shape, const Vec3d& local) {
    const float* p = shape.params;
    switch (shape.type) {
        case PrimitiveType::Box:
        case PrimitiveType::RoundedBox: {
            const double rounding = shape.type == PrimitiveType::RoundedBox ? p[3] : 0.0;
            const double dx = std::abs(local[0]) - p[0] / 2.0 + rounding;
            const double dy = std::abs(local[1]) - p[1] / 2.0 + rounding;
            const double dz = std::abs(local[2]) - p[2] / 2.0 + rounding;
            const double outside = std::hypot(std::max(dx, 0.0), std::max(dy, 0.0), std::max(dz, 0.0));
            const double inside = std::min(0.0, std::max({dx, dy, dz}));
            return outside + inside - rounding;
        }
        case PrimitiveType::Capsule: {
            const Vec3d a{p[0], p[1], p[2]}, b{p[3], p[4], p[5]};
            const Vec3d axis{b[0] - a[0], b[1] - a[1], b[2] - a[2]};
            const Vec3d relative{local[0] - a[0], local[1] - a[1], local[2] - a[2]};
            const double projection = relative[0] * axis[0] + relative[1] * axis[1] + relative[2] * axis[2];
            const double axis_squared = axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2];
            const double t = std::clamp(projection / axis_squared, 0.0, 1.0);
            return std::hypot(relative[0] - t * axis[0], relative[1] - t * axis[1], relative[2] - t * axis[2])
                 - p[6];
        }
        default: return invalid_distance;
    }
}

std::vector<TestCase> test_cases() {
    constexpr Pose poses[] = {
        {{0, 0, 0}, {1, 0, 0}, 0, 1},
        {{9.375, -6.25, 3.875}, {1, 0, 0}, 0, 1},
        {{0, 0, 0}, {1, 2, -3}, 1.37, 1},
        {{0, 0, 0}, {1, 0, 0}, 0, 2.25f},
        {{-8.5, 3.375, 10.875}, {2, -3, 4}, -1.17, 2.75f},
        {{12.125, -2.75, 5.25}, {-3, 5, 1}, 2.33, 0.375f},
    };
    constexpr Shape shapes[] = {
        {PrimitiveType::Box, {7, 12, 18}},
        {PrimitiveType::RoundedBox, {15, 7.5f, 10, 1.25f}},
        {PrimitiveType::Capsule, {-3, 2, -4, 7, -5, 3, 1.75f}},
        {PrimitiveType::COUNT, {}},
        {static_cast<PrimitiveType>(std::numeric_limits<uint32_t>::max()), {}},
    };
    constexpr Vec3d locals[] = {
        {-8.5, 0.125, 5.25}, {2.75, -1.125, 0.625}, {0, 0, 0}, {6, -1.375, -11.5},
        {-4.625, 5.25, -2.75}, {1.5, 3.75, 8.125}, {3.5, -2, 4.5}, {0.25, -5.5, -7.25},
    };
    constexpr size_t case_count = std::size(poses) * std::size(shapes) * std::size(locals) + 1;
    static_assert(case_count <= 4 * 64);
    std::vector<TestCase> cases;
    cases.reserve(case_count);
    for (size_t i = 0; i < std::size(poses); ++i) {
        const Pose& pose = poses[i];
        const auto [x, y, z] = pose.axis;
        const double length = std::hypot(x, y, z);
        const Vec3d axis{x / length, y / length, z / length};
        const double sine = std::sin(pose.angle * 0.5);
        const auto transform = sdf::make_transform(
            sdf::Vec3(float(pose.origin[0]), float(pose.origin[1]), float(pose.origin[2])),
            hlslpp::float4(float(axis[0] * sine), float(axis[1] * sine), float(axis[2] * sine),
                           float(std::cos(pose.angle * 0.5))), pose.scale);
        for (const auto& local : locals) {
            const auto world = world_position(local, pose, axis);
            for (const auto& shape : shapes) {
                Sample sample{transform, {float(world[0]), float(world[1]), float(world[2])},
                              static_cast<uint32_t>(shape.type), {}};
                std::copy_n(shape.params, 8, sample.params);
                const double distance = local_distance(shape, local);
                const double expected_distance = distance == invalid_distance ? distance : distance * pose.scale;
                cases.push_back({sample, {local[0], local[1], local[2], expected_distance}, i});
            }
        }
    }
    // Если поделить коэффициенты поворота на масштаб заранее, GPU может обнулить их как субнормальные.
    constexpr float large_scale = 7.0e37f;
    constexpr double half_angle = std::numbers::pi_v<double> / 8;
    const auto large_transform = sdf::make_transform(
        sdf::Vec3(0, 0, 0), hlslpp::float4(0, 0, float(std::sin(half_angle)), float(std::cos(half_angle))),
        large_scale);
    const double diagonal = std::sqrt(0.5);
    const Sample large_sample{large_transform, {large_scale, 0, 0}, static_cast<uint32_t>(PrimitiveType::COUNT), {}};
    cases.push_back({large_sample, {diagonal, -diagonal, 0.0, invalid_distance}, std::size(poses)});
    // Соседние потоки читают разные позы и типы, включая неизвестные ID.
    std::mt19937 order(0x3e6d1427u);
    std::shuffle(cases.begin(), cases.end(), order);
    return cases;
}

double error_mm(double a, double b) {
    if (!std::isfinite(a) || !std::isfinite(b)) return std::numeric_limits<double>::infinity();
    return std::abs(a - b);
}

struct Comparison {
    const char* name;
    double gpu_cpu = 0, gpu_ref = 0, cpu_ref = 0;

    double record(float gpu, float cpu, double ref) {
        const double gc = error_mm(gpu, cpu);
        const double gr = error_mm(gpu, ref);
        const double cr = error_mm(cpu, ref);
        gpu_cpu = std::max(gpu_cpu, gc);
        gpu_ref = std::max(gpu_ref, gr);
        cpu_ref = std::max(cpu_ref, cr);
        return std::max({gc, gr, cr});
    }
};
} // namespace

int check_world_transform(BenchGpuBudget& budget) {
    const auto cases = test_cases();
    const auto count = static_cast<uint32_t>(cases.size());
    std::vector<Sample> inputs;
    inputs.reserve(count);
    for (const auto& trial : cases) inputs.push_back(trial.sample);
    std::vector<float> gpu(cases.size() * 4);
    compute_readback(budget, world_transform_bytecode, std::as_bytes(std::span(inputs)),
                     gpu, std::span(&count, 1), count, 4);

    Comparison xyz{"local xyz"}, distance{"world distance"};
    constexpr const char* labels[] = {"local x", "local y", "local z", "world distance"};
    double worst_error = 0;
    float worst_cpu = 0;
    size_t failures = 0, unknown = 0, worst_sample = 0, worst_component = 0;
    for (size_t i = 0; i < cases.size(); ++i) {
        const auto& trial = cases[i];
        const auto& sample = trial.sample;
        const sdf::Vec3 world(sample.world[0], sample.world[1], sample.world[2]);
        const auto local = sdf::apply_transform(world, sample.transform);
        const auto type = static_cast<PrimitiveType>(sample.type);
        const float cpu[] = {float(local.x), float(local.y), float(local.z),
                             sdf::eval_primitive_world(type, world, sample.transform, sample.params)};
        double sample_error = 0;
        for (size_t component = 0; component < std::size(cpu); ++component) {
            auto& comparison = component < 3 ? xyz : distance;
            const double error = comparison.record(gpu[4 * i + component], cpu[component], trial.expected[component]);
            sample_error = std::max(sample_error, error);
            if (error > worst_error) {
                worst_error = error;
                worst_sample = i;
                worst_component = component;
                worst_cpu = cpu[component];
            }
        }
        if (sample_error > tolerance_mm) ++failures;
        if (sample.type >= static_cast<uint32_t>(PrimitiveType::COUNT)) ++unknown;
    }

    std::printf("G6 world transform: %zu GPU samples, %zu unknown-ID cases, %zu failures, tolerance %.6f mm\n",
                cases.size(), unknown, failures, tolerance_mm);
    for (const Comparison& comparison : {xyz, distance}) {
        std::printf("  %s max errors (mm): GPU-CPU %.8g, GPU-ref %.8g, CPU-ref %.8g\n",
                    comparison.name, comparison.gpu_cpu, comparison.gpu_ref, comparison.cpu_ref);
    }
    if (failures) {
        const auto& trial = cases[worst_sample];
        const auto& sample = trial.sample;
        std::printf("  worst sample %zu, pose %zu, type %u, world (%.8g, %.8g, %.8g) mm, %s\n",
                    worst_sample, trial.pose, sample.type, sample.world[0], sample.world[1], sample.world[2],
                    labels[worst_component]);
        std::printf("  GPU %.8g, CPU %.8g, ref %.12g mm\n", gpu[4 * worst_sample + worst_component], worst_cpu,
                    trial.expected[worst_component]);
    }
    return failures == 0 ? 0 : 1;
}
