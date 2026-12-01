#include "edit_demo_scene.h"

#include "atlas_texture_readback.h"
#include "render.h"
#include "s4_atlas_bake_bytecode.h"
#include "s4_atlas_sample_bytecode.h"

#include <bit>
#include <cmath>
#include <stdexcept>

sdf::ResidentRenderScene EditDemoScene::prepare_resident() const {
    std::vector<sdf::BrickInstruction> operations;
    for (uint32_t i = 0; i < edits_.size(); ++i)
        operations.push_back({sdf::BrickInstructionKind::Edit, i});
    constexpr float band = 6, spacing = 1;
    const sdf::BrickProgram program(edits_, operations, band);

    constexpr std::array<uint32_t, 3> grid{8, 6, 2};
    constexpr std::array<int, 3> first{-4, -3, -1};
    constexpr std::array<uint32_t, 3> extent{8 * grid[0], 8 * grid[1], 8 * grid[2]};
    std::vector<sdf::AtlasBrickPlacement> placements;
    placements.reserve(size_t(grid[0]) * grid[1] * grid[2]);
    for (uint32_t z = 0; z < grid[2]; ++z)
        for (uint32_t y = 0; y < grid[1]; ++y)
            for (uint32_t x = 0; x < grid[0]; ++x)
                placements.push_back({{int(x) + first[0], int(y) + first[1], int(z) + first[2]}, {x, y, z}});

    return sdf::ResidentRenderScene::prepare(program, spacing, placements, extent);
}

sdf::PackedCameraScene EditDemoScene::bake(BenchGpuBudget& budget, AtlasTextureContext& context) const {
    std::vector<sdf::BrickInstruction> operations;
    for (uint32_t i = 0; i < edits_.size(); ++i)
        operations.push_back({sdf::BrickInstructionKind::Edit, i});
    constexpr float band = 6, spacing = 1;
    const sdf::BrickProgram program(edits_, operations, band);

    constexpr std::array<uint32_t, 3> grid{8, 6, 2};
    constexpr std::array<int, 3> first{-4, -3, -1};
    constexpr std::array<uint32_t, 3> extent{8 * grid[0], 8 * grid[1], 8 * grid[2]};
    std::vector<sdf::AtlasBrickPlacement> placements;
    for (uint32_t z = 0; z < grid[2]; ++z)
        for (uint32_t y = 0; y < grid[1]; ++y)
            for (uint32_t x = 0; x < grid[0]; ++x)
                placements.push_back({{int(x) + first[0], int(y) + first[1], int(z) + first[2]}, {x, y, z}});

    // Check integer lattice nodes in the edited bore and the solid web against the actual CSG stack.
    const auto center = cut_position();
    const std::array<std::array<int, 3>, 2> check_points{{
        {int(std::round(center[0])), int(std::round(center[1])), 0}, {0, 12, 0}}};
    std::array<sdf::AtlasSample, 2> probes{};
    std::array<float, 2> expected{};
    for (size_t i = 0; i < probes.size(); ++i) {
        std::array<uint32_t, 3> job{};
        for (size_t axis = 0; axis < 3; ++axis) {
            const int offset = check_points[i][axis] - first[axis] * 7;
            job[axis] = uint32_t(offset / 7);
            probes[i].local[axis] = float(offset % 7);
        }
        probes[i].job_index = job[0] + grid[0] * (job[1] + grid[1] * job[2]);
        const auto& p = check_points[i];
        expected[i] = program.eval_full(sdf::Vec3(float(p[0]), float(p[1]), float(p[2])));
    }
    if (!(expected[0] > 0 && expected[1] < 0)) throw std::runtime_error("Edit CSG bore/plate probe signs");
    const auto scene = sdf::ResidentRenderScene::prepare(program, spacing, placements, extent, probes);
    const auto& input = scene.bake();
    const auto constants = std::bit_cast<std::array<uint32_t, 8>>(input.constants);
    const auto atlas = atlas_texture_readback(budget, s4_atlas_bake_bytecode, s4_atlas_sample_bytecode,
        input.bytes, constants, extent, input.constants.job_count, input.constants.sample_count, nullptr, &context);
    for (size_t i = 0; i < probes.size(); ++i) {
        if (!(std::abs(atlas.samples.at(i) - expected[i]) <= 2 * band / 32767.0f))
            throw std::runtime_error("Edit GPU atlas disagrees with CSG bore/plate probes");
    }
    return sdf::pack_camera_scene(scene.certify(atlas.texels));
}
