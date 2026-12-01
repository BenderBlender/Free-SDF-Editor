#include "atlas_dispatch_bytecode.h"
#include "atlas_texture_readback.h"
#include "brick_atlas_layout.h"
#include "s4_atlas_bake_bytecode.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <stdexcept>
#include <vector>

namespace {
using Samples = std::vector<float>;

constexpr std::array<uint32_t, 3> extent{8, 8, 8};
constexpr std::array<sdf::AtlasBrickPlacement, 1> placements{{{{0, 0, 0}, {0, 0, 0}}}};

sdf::PackedAtlasBake make_input() {
    sdf_engine::Edit edit{};
    edit.type = sdf_engine::PrimitiveType::Box;
    edit.op = sdf_engine::Operation::Union;
    edit.blend = sdf_engine::BlendMode::None;
    edit.params[0] = edit.params[1] = edit.params[2] = 1.0f;
    const std::array edits{edit};
    const std::array instructions{sdf::BrickInstruction{sdf::BrickInstructionKind::Edit, 0}};
    return sdf::pack_atlas_bake(edits, instructions, 1.0f, 0.8660254037844386f,
                                placements, extent);
}

Samples dispatch_case(BenchGpuBudget& budget, const sdf::PackedAtlasBake& packed,
                      uint32_t lanes, uint32_t groups_per_batch) {
    constexpr uint32_t jobs = 1;
    const uint32_t output_words = 4 * lanes;
    std::array<uint32_t, 10> constants{};
    std::memcpy(constants.data(), &packed.constants, sizeof(packed.constants));
    constants[4] = output_words;
    constants[8] = lanes;
    constants[9] = 0;
    const AtlasSampleDispatch dispatch{lanes, groups_per_batch, 9};

    const auto result = atlas_texture_readback(
        budget, s4_atlas_bake_bytecode, atlas_dispatch_bytecode, packed.bytes,
        constants, extent, jobs, output_words, &dispatch);
    if (result.samples.size() != output_words || result.texels.size() != 8 * 8 * 8) {
        throw std::runtime_error("Atlas dispatch fixture returned the wrong readback dimensions");
    }
    for (uint32_t plane = 0; plane < 4; ++plane) {
        for (uint32_t ray = 0; ray < lanes; ++ray) {
            const uint32_t index = plane * lanes + ray;
            const float expected = static_cast<float>(index);
            if (result.samples[index] != expected) {
                std::fprintf(stderr, "ATLAS_DISPATCH_SAMPLE_MISMATCH lanes=%u groups=%u plane=%u ray=%u got=%.9g expected=%.9g\n",
                             lanes, groups_per_batch, plane, ray, result.samples[index], expected);
                throw std::runtime_error("Batched atlas dispatch lost, duplicated or misindexed an output lane");
            }
        }
    }
    return result.samples;
}

int run(BenchGpuBudget& budget) {
    const auto packed = make_input();
    size_t cases = 0;
    for (const uint32_t lanes : {1u, 63u, 64u, 65u, 129u}) {
        const auto one_group = dispatch_case(budget, packed, lanes, 1);
        ++cases;
        std::printf("ATLAS_DISPATCH_CASE lanes=%u groups_per_batch=1 launches=%u output_words=%u status=PASS\n",
                    lanes, (lanes + 63) / 64, 4 * lanes);
        if (lanes == 65 || lanes == 129) {
            const auto two_groups = dispatch_case(budget, packed, lanes, 2);
            ++cases;
            if (one_group != two_groups) {
                throw std::runtime_error("One-group and two-group batches differ for a partial dispatch");
            }
            std::printf("ATLAS_DISPATCH_CASE lanes=%u groups_per_batch=2 launches=%u output_words=%u bit_identical=yes status=PASS\n",
                        lanes, (lanes + 127) / 128, 4 * lanes);
        }
    }
    std::printf("ATLAS_DISPATCH_FIXTURE_PASS cases=%zu lanes=1,63,64,65,129 status=PASS\n", cases);
    return 0;
}
} // namespace

int main() {
    const int code = run_guarded_bench(run);
    std::puts(code == 0 ? "ATLAS_DISPATCH_BENCH_PASS" : "ATLAS_DISPATCH_BENCH_FAIL");
    return code;
}
