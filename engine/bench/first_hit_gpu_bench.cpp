#include "bench_d3d12.h"
#include "compute_readback.h"
#include "first_hit_gpu_bytecode.h"
#include "oracle_native_scene.h"
#include "oracle_validator.h"
#include "../include/brick_program.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <span>
#include <string_view>
#include <vector>

namespace {
enum class Status : uint32_t { Miss = 0, Hit = 1, TangentCandidate = 2, Unresolved = 3, Invalid = 4 };

struct FixtureCase {
    std::string_view name;
    std::vector<OracleEdit> scene;
    double x = 0;
    double y = 0;
    float entry = -14;
    float exit = 14;
    Status expected_status = Status::Hit;
    double expected_depth = std::numeric_limits<double>::quiet_NaN();
    bool expect_reason = false;
    bool invalid_small_operand = false;
    bool invalid_shape = false;
    bool invalid_edit_op = false;
    bool invalid_transform = false;
    bool over_capacity = false;
    double oracle_depth = std::numeric_limits<double>::quiet_NaN();
};

OracleEdit edit(OracleShape shape, OracleOp op, std::array<float, 3> center, std::array<float, 3> size) {
    OracleEdit value{};
    for (size_t axis = 0; axis < 3; ++axis) value.center[axis] = center[axis];
    value.shape = shape;
    for (size_t axis = 0; axis < 3; ++axis) value.size[axis] = size[axis];
    value.op = op;
    return value;
}

std::vector<FixtureCase> cases() {
    std::vector<FixtureCase> result;
    auto add = [&](FixtureCase c) {
        if (c.expected_status == Status::Hit) {
            // Шейдер получает binary32 XY; независимый oracle должен проверять тот же самый луч.
            const float gpu_x = static_cast<float>(c.x), gpu_y = static_cast<float>(c.y);
            c.x = gpu_x;
            c.y = gpu_y;
            c.oracle_depth = oracle_reference_depth(c.scene, gpu_x, gpu_y);
            if (!std::isfinite(c.expected_depth)) c.expected_depth = c.oracle_depth;
        }
        result.push_back(std::move(c));
    };
    add({"box-cylinder-wall-2.6mm", {
             edit(OracleShape::Box, OracleOp::Union, {0, 0, -4.1f}, {10, 10, 1.4f}),
             edit(OracleShape::CylinderZ, OracleOp::Difference, {0, 0, -4.5f}, {8, 1.6f, 0})},
         7.9995, 0, -14, 14, Status::Hit, -2.9});
    add({"through-hole-miss", {
             edit(OracleShape::Box, OracleOp::Union, {0, 0, 0}, {5, 5, 5}),
             edit(OracleShape::CylinderZ, OracleOp::Difference, {0, 0, 0}, {2, 6, 0})},
         0, 0, -14, 14, Status::Miss});
    add({"sphere-near-tangent-inside", {edit(OracleShape::Sphere, OracleOp::Union, {0, 0, 0}, {5, 0, 0})},
         4.999, 0, -14, 14, Status::Hit});
    add({"sphere-near-tangent-outside", {edit(OracleShape::Sphere, OracleOp::Union, {0, 0, 0}, {5, 0, 0})},
         5.001, 0, -14, 14, Status::Miss});
    add({"sphere-one-float-step-inside", {edit(OracleShape::Sphere, OracleOp::Union, {0, 0, 0}, {5, 0, 0})},
         static_cast<double>(std::nextafter(5.0f, 0.0f)), 0, -14, 14, Status::Hit});
    add({"sphere-exact-tangent-candidate", {edit(OracleShape::Sphere, OracleOp::Union, {0, 0, 0}, {5, 0, 0})},
         5, 0, -14, 14, Status::TangentCandidate, 0});
    add({"identical-spheres-nonaxial-endpoints-unresolved", {
             edit(OracleShape::Sphere, OracleOp::Union, {0, 0, 0}, {5, 0, 0}),
             edit(OracleShape::Sphere, OracleOp::Union, {0, 0, 0}, {5, 0, 0})},
         3.5, 0, -14, 14, Status::Unresolved});
    add({"sphere-nonaxial-exact-tangent-unresolved", {
             edit(OracleShape::Sphere, OracleOp::Union, {0, 0, 0}, {5, 0, 0})},
         3, 4, -14, 14, Status::Unresolved, {}, true});
    add({"cylinder-exact-side-tangent-candidate", {
             edit(OracleShape::CylinderZ, OracleOp::Union, {0, 0, 0}, {5, 2, 0})},
         5, 0, -14, 14, Status::TangentCandidate, 0});
    add({"thin-front-wall-0.005mm", {
             edit(OracleShape::Box, OracleOp::Union, {0, 0, 0}, {5, 5, 5}),
             edit(OracleShape::Box, OracleOp::Difference, {0, 0, -4.985f}, {5, 5, 0.01f})},
         0, 0, -14, 14, Status::Hit, -5});
    add({"union-difference-union", {
             edit(OracleShape::Box, OracleOp::Union, {0, 0, 0}, {5, 5, 5}),
             edit(OracleShape::Box, OracleOp::Difference, {0, 0, -3}, {5, 5, 2}),
             edit(OracleShape::Box, OracleOp::Union, {0, 0, -3}, {5, 5, 1})},
         0, 0, -14, 14, Status::Hit, -4});
    add({"union-union-difference", {
             edit(OracleShape::Box, OracleOp::Union, {0, 0, 0}, {5, 5, 5}),
             edit(OracleShape::Box, OracleOp::Union, {0, 0, -3}, {5, 5, 1}),
             edit(OracleShape::Box, OracleOp::Difference, {0, 0, -3}, {5, 5, 2})},
         0, 0, -14, 14, Status::Hit, -1});
    add({"component-crosses-entry-invalid", {edit(OracleShape::Box, OracleOp::Union, {0, 0, -14.5f}, {2, 2, 1})},
         0, 0, -14, 14, Status::Invalid, {}, true});
    add({"entry-is-hit", {edit(OracleShape::Box, OracleOp::Union, {0, 0, -13}, {2, 2, 1})},
         0, 0, -14, 14, Status::Hit, -14});
    add({"exit-is-next-block-miss", {edit(OracleShape::Box, OracleOp::Union, {0, 0, 15}, {2, 2, 1})},
         0, 0, -14, 14, Status::Miss});
    add({"shared-boundary-exit-owner", {edit(OracleShape::Box, OracleOp::Union, {0, 0, -6}, {2, 2, 1})},
         0, 0, -14, -7, Status::Miss});
    add({"shared-boundary-entry-owner", {edit(OracleShape::Box, OracleOp::Union, {0, 0, -6}, {2, 2, 1})},
         0, 0, -7, 14, Status::Hit, -7});
    add({"too-small-domain-invalid", {edit(OracleShape::Sphere, OracleOp::Union, {0, 0, 0}, {5, 0, 0})},
         0, 0, -14, 14, Status::Invalid, {}, true, true});
    add({"unsupported-shape-invalid", {edit(OracleShape::Box, OracleOp::Union, {0, 0, 0}, {5, 5, 5})},
         0, 0, -14, 14, Status::Invalid, {}, true, false, true});
    add({"unsupported-operation-invalid", {edit(OracleShape::Box, OracleOp::Union, {0, 0, 0}, {5, 5, 5})},
         0, 0, -14, 14, Status::Invalid, {}, true, false, false, true});
    add({"unsupported-transform-invalid", {edit(OracleShape::Box, OracleOp::Union, {0, 0, 0}, {5, 5, 5})},
         0, 0, -14, 14, Status::Invalid, {}, true, false, false, false, true});
    FixtureCase sixteen{"sixteen-box-commands-hit", {}, 0, 0, -14, 14, Status::Hit, -1};
    for (int i = 0; i < 16; ++i)
        sixteen.scene.push_back(edit(OracleShape::Box, OracleOp::Union, {0, 0, 0}, {2, 2, 1}));
    add(std::move(sixteen));

    FixtureCase many{"seventeen-commands-invalid", {}, 0, 0, -14, 14, Status::Invalid};
    for (int i = 0; i < 17; ++i)
        many.scene.push_back(edit(OracleShape::Box, OracleOp::Union, {0, 0, float(i)}, {2, 2, 1}));
    many.expect_reason = true;
    many.over_capacity = true;
    add(std::move(many));
    return result;
}

std::vector<std::byte> pack_input(const FixtureCase& test, uint32_t& edit_count,
                                  uint32_t& program_offset, uint32_t& program_count) {
    auto edits = native_oracle_edits(test.scene);
    if (test.invalid_small_operand) {
        edits[0].params[0] = std::ldexp(1.0f, -17);
        edits[0].params[1] = std::ldexp(1.0f, -17);
    }
    if (test.invalid_shape) edits[0].type = static_cast<sdf_engine::PrimitiveType>(sdf_engine::PrimitiveType::COUNT);
    if (test.invalid_transform) edits[0].transform.to_local[0][0] = 0.5f;
    if (test.invalid_edit_op) edits[0].op = sdf_engine::Operation::Intersect;

    std::vector<sdf::BrickInstruction> commands;
    const uint32_t command_total = test.over_capacity ? 17u : static_cast<uint32_t>(edits.size());
    commands.reserve(command_total);
    for (uint32_t i = 0; i < command_total; ++i) {
        const auto op = i < edits.size() ? edits[i].op : sdf_engine::Operation::Union;
        commands.push_back({sdf::BrickInstructionKind::Edit, i < edits.size() ? i : 0u, op,
                            sdf_engine::BlendMode::None, 0});
    }

    std::vector<std::byte> bytes;
    const auto edit_bytes = std::as_bytes(std::span(edits));
    const auto command_bytes = std::as_bytes(std::span(commands));
    bytes.insert(bytes.end(), edit_bytes.begin(), edit_bytes.end());
    program_offset = static_cast<uint32_t>(bytes.size());
    bytes.insert(bytes.end(), command_bytes.begin(), command_bytes.end());
    edit_count = static_cast<uint32_t>(edits.size());
    program_count = command_total;
    return bytes;
}

bool run_case(BenchGpuBudget& budget, const FixtureCase& test) {
    uint32_t edit_count = 0, program_offset = 0, program_count = 0;
    const auto input = pack_input(test, edit_count, program_offset, program_count);
    std::array<float, 4> words{};
    const std::array constants{
        std::bit_cast<uint32_t>(static_cast<float>(test.x)), std::bit_cast<uint32_t>(static_cast<float>(test.y)),
        std::bit_cast<uint32_t>(test.entry), std::bit_cast<uint32_t>(test.exit), edit_count, program_offset, program_count};
    const double gpu_seconds = compute_readback(budget, first_hit_gpu_bytecode, input, words, constants, 1, 1);
    const auto status = static_cast<Status>(std::bit_cast<uint32_t>(words[0]));
    const float depth = std::bit_cast<float>(std::bit_cast<uint32_t>(words[1]));
    const uint32_t reason = std::bit_cast<uint32_t>(words[2]);
    const float error = std::bit_cast<float>(std::bit_cast<uint32_t>(words[3]));

    bool ok = status == test.expected_status;
    if (test.expect_reason && (status == Status::Invalid || status == Status::Unresolved)) ok = ok && reason != 0;
    if (status == Status::Hit) {
        const double expected_z_error = std::abs(static_cast<double>(depth) - test.expected_depth);
        const double oracle_z_error = std::abs(static_cast<double>(depth) - test.oracle_depth);
        ok = ok && std::isfinite(depth) && std::isfinite(error) && error >= 0 && error <= 1.1e-5f &&
             expected_z_error <= 1.1e-5 && oracle_z_error <= static_cast<double>(error) + 1.0e-12;
    }
    std::printf("FIRST_HIT_GPU_CASE case=%.*s expected_status=%u actual_status=%u expected_z=%.12g actual_z=%.9g "
                "oracle_z=%.12g reported_error_envelope=%.9g reason=%u gpu_ms=%.6f result=%s\n",
                static_cast<int>(test.name.size()), test.name.data(), static_cast<uint32_t>(test.expected_status),
                static_cast<uint32_t>(status), test.expected_depth, depth, test.oracle_depth, error, reason, gpu_seconds * 1000.0,
                ok ? "PASS" : "FAIL");
    return ok;
}

int run(BenchGpuBudget& budget) {
    auto device = bench_d3d12::hardware_device();
    bench_d3d12::require_double_precision(device.Get());
    const auto fixture = cases();
    size_t passed = 0;
    for (const auto& test : fixture) passed += run_case(budget, test);
    std::printf("FIRST_HIT_GPU_SUMMARY cases=%zu passed=%zu failed=%zu\n",
                fixture.size(), passed, fixture.size() - passed);
    return passed == fixture.size() ? 0 : 1;
}
} // namespace

int main(int argc, char**) {
    if (argc == 1) return run_guarded_bench(run);
    std::fprintf(stderr, "Usage: first_hit_gpu_bench\n");
    return 1;
}
