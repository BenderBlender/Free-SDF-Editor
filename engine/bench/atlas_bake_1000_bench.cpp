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
#include <cstring>
#include <limits>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
using Index = std::array<uint32_t, 3>;
using Point = std::array<double, 3>;

constexpr uint32_t grid = 10, side = 8, pitch = side - 1;
constexpr uint32_t job_count = grid * grid * grid;
constexpr Index extent{grid * side, grid * side, grid * side};
constexpr size_t texel_count = extent[0] * extent[1] * extent[2];
constexpr size_t measured_repeats = 7;
constexpr float spacing = 1;
constexpr double reference_band = 0.86602540378443864676;
constexpr float band = static_cast<float>(reference_band);
constexpr double tolerance = 0.5 * band / 32767.0 + 2.0e-6;
constexpr double limit_ms = 50.0;
constexpr Point nominal_half{1.5, 2.0, 2.25};

constexpr Index grid_position(uint32_t index) {
    return {index % grid, index / grid % grid, index / (grid * grid)};
}

constexpr auto make_placements() {
    std::array<sdf::AtlasBrickPlacement, job_count> placements{};
    for (uint32_t job = 0; job < job_count; ++job) {
        const Index cell = grid_position(job);
        for (size_t axis = 0; axis < cell.size(); ++axis) {
            placements[job].brick[axis] = static_cast<int32_t>(cell[axis]);
        }
        placements[job].slot = grid_position((37 * job + 17) % job_count);
    }
    return placements;
}

constexpr auto placements = make_placements();

Point world_origin(uint32_t job) {
    const auto& cell = placements[job].brick;
    constexpr double cell_width = pitch * spacing;
    return {cell[0] * cell_width, cell[1] * cell_width, cell[2] * cell_width};
}

Point half_dimensions(uint32_t job) {
    Point half = nominal_half;
    for (size_t axis = 0; axis < half.size(); ++axis) {
        half[axis] += (job & (1u << axis)) ? 0.125 : -0.125;
    }
    return half;
}

sdf_engine::Edit make_box(uint32_t job) {
    sdf_engine::Edit edit{};
    edit.type = sdf_engine::PrimitiveType::Box;
    edit.op = sdf_engine::Operation::Union;
    edit.blend = sdf_engine::BlendMode::None;
    const Point origin = world_origin(job);
    const Point half = half_dimensions(job);
    for (size_t axis = 0; axis < origin.size(); ++axis) {
        edit.transform.position[axis] = static_cast<float>(origin[axis] + pitch * spacing * 0.5);
        edit.params[axis] = static_cast<float>(2 * half[axis]);
    }
    return edit;
}

double verify_fixture(std::span<const sdf_engine::Edit> edits) {
    std::array<bool, job_count> occupied{};
    double min_clearance = pitch * spacing;
    for (uint32_t job = 0; job < job_count; ++job) {
        const auto& slot = placements[job].slot;
        const size_t slot_index = (slot[2] * grid + slot[1]) * grid + slot[0];
        if (occupied[slot_index]) throw std::runtime_error("Atlas slots must be bijective");
        occupied[slot_index] = true;

        const Point origin = world_origin(job);
        for (size_t axis = 0; axis < origin.size(); ++axis) {
            const double center = edits[job].transform.position[axis];
            const double half = 0.5 * edits[job].params[axis];
            const double clearance = std::min(center - half - origin[axis],
                                              origin[axis] + pitch * spacing - (center + half));
            // Расширенный на band bbox лежит строго внутри своей ячейки. Поэтому все
            // остальные блоки, включая общие грани, видят от этого бокса только +band.
            if (!(half > 0 && center == origin[axis] + pitch * spacing * 0.5 && clearance > reference_band)) {
                throw std::runtime_error("Box influence escapes its world-space brick");
            }
            min_clearance = std::min(min_clearance, clearance);
        }
    }
    return min_clearance;
}

size_t atlas_offset(uint32_t job, Index local) {
    for (size_t axis = 0; axis < local.size(); ++axis) {
        local[axis] += placements[job].slot[axis] * side;
    }
    return (static_cast<size_t>(local[2]) * extent[1] + local[1]) * extent[0] + local[0];
}

double reference_distance(Index local, const Point& half) {
    double outside_squared = 0;
    double largest = -std::numeric_limits<double>::infinity();
    for (size_t axis = 0; axis < local.size(); ++axis) {
        const double delta = std::abs((static_cast<double>(local[axis]) - pitch * 0.5) * spacing) - half[axis];
        largest = std::max(largest, delta);
        const double outside = std::max(0.0, delta);
        outside_squared += outside * outside;
    }
    return std::clamp(std::sqrt(outside_squared) + std::min(0.0, largest), -reference_band, reference_band);
}

double decoded(int16_t code) {
    return std::max(-1.0, static_cast<double>(code) / 32767.0) * band;
}

double verify_texels(std::span<const int16_t> texels) {
    double max_error = 0;
    for (uint32_t job = 0; job < job_count; ++job) {
        const Point half = half_dimensions(job);
        for (uint32_t z = 0; z < side; ++z) {
            for (uint32_t y = 0; y < side; ++y) {
                for (uint32_t x = 0; x < side; ++x) {
                    const Index local{x, y, z};
                    const double actual = decoded(texels[atlas_offset(job, local)]);
                    const double expected = reference_distance(local, half);
                    const double error = std::abs(actual - expected);
                    if (!(error <= tolerance)) {
                        std::fprintf(stderr, "Texel mismatch job=%u local=%u,%u,%u actual=%.9g expected=%.9g\n",
                                     job, x, y, z, actual, expected);
                        throw std::runtime_error("Atlas differs from the analytical box field");
                    }
                    max_error = std::max(max_error, error);
                }
            }
        }
    }
    return max_error;
}

constexpr auto make_probes() {
    std::array<sdf::AtlasSample, 32> probes{};
    for (uint32_t i = 0; i < probes.size(); ++i) {
        // В центре поле насыщено. Пробы около угла проверяют фильтрацию по трём осям.
        const float base = i < probes.size() / 2 ? 3.0f : 1.0f;
        probes[i] = {{base + 0.25f, base + 0.5f, base + 0.75f}, (31 * i + 7) % job_count};
    }
    return probes;
}

double trilinear(std::span<const int16_t> texels, const sdf::AtlasSample& probe) {
    Index lower{};
    Point fraction{};
    for (size_t axis = 0; axis < lower.size(); ++axis) {
        lower[axis] = static_cast<uint32_t>(probe.local[axis]);
        fraction[axis] = static_cast<double>(probe.local[axis]) - lower[axis];
    }
    double value = 0;
    for (uint32_t corner = 0; corner < 8; ++corner) {
        Index index = lower;
        double weight = 1;
        for (size_t axis = 0; axis < lower.size(); ++axis) {
            const uint32_t upper = (corner >> axis) & 1u;
            index[axis] += upper;
            weight *= upper ? fraction[axis] : 1 - fraction[axis];
        }
        value += weight * decoded(texels[atlas_offset(probe.job_index, index)]);
    }
    return value;
}

double verify_probes(const AtlasTextureResult& atlas, std::span<const sdf::AtlasSample> probes) {
    double max_error = 0;
    for (size_t i = 0; i < probes.size(); ++i) {
        const double expected = trilinear(atlas.texels, probes[i]);
        const double actual = atlas.samples[i];
        const double error = std::abs(actual - expected);
        if (!(error <= tolerance)) {
            std::fprintf(stderr, "Probe mismatch probe=%zu job=%u actual=%.9g expected=%.9g\n",
                         i, probes[i].job_index, actual, expected);
            throw std::runtime_error("Hardware sample differs from decoded trilinear field");
        }
        max_error = std::max(max_error, error);
    }
    return max_error;
}

void verify_selection(const sdf::PackedAtlasBake& packed, size_t source_count, double min_clearance) {
    const auto& constants = packed.constants;
    if (constants.edit_count != source_count || constants.job_count != job_count ||
        constants.job_offset + job_count * sizeof(sdf::AtlasBakeJob) > packed.bytes.size()) {
        throw std::runtime_error("Unexpected packed atlas layout");
    }
    uint32_t minimum = std::numeric_limits<uint32_t>::max(), maximum = 0;
    size_t total = 0;
    for (uint32_t job = 0; job < job_count; ++job) {
        sdf::AtlasBakeJob entry{};
        const size_t offset = constants.job_offset + job * sizeof(entry);
        std::memcpy(&entry, packed.bytes.data() + offset, sizeof(entry));
        minimum = std::min(minimum, entry.program_count);
        maximum = std::max(maximum, entry.program_count);
        total += entry.program_count;
    }
    std::printf("S4_BAKE_1000_LAYOUT jobs=%u source_edits=%u source_instructions=%zu "
                "selected_min=%u selected_max=%u selected_total=%zu packed_bytes=%zu "
                "texels=%zu texel_bytes=%zu min_box_clearance_mm=%.9g\n",
                job_count, constants.edit_count, source_count, minimum, maximum, total, packed.bytes.size(),
                texel_count, texel_count * sizeof(int16_t), min_clearance);
    if (minimum != 1 || maximum != 1 || total != job_count) {
        throw std::runtime_error("Expected one selected box per atlas job");
    }
}

int run(BenchGpuBudget& budget) {
    std::vector<sdf_engine::Edit> edits;
    std::vector<sdf::BrickInstruction> source;
    edits.reserve(job_count);
    source.reserve(job_count);
    for (uint32_t job = 0; job < job_count; ++job) {
        edits.push_back(make_box(job));
        source.push_back({sdf::BrickInstructionKind::Edit, job});
    }
    const double min_clearance = verify_fixture(edits);
    constexpr auto probes = make_probes();
    const auto packed = sdf::pack_atlas_bake(edits, source, spacing, band, placements, extent, probes);
    verify_selection(packed, source.size(), min_clearance);
    const auto constants = std::bit_cast<std::array<uint32_t, 8>>(packed.constants);

    std::printf("S4_BAKE_1000_TIMING scope=bake_dispatch warmup=excluded full_device_setup=outside_gpu_timestamp "
                "workload=isolated_boxes\n");
    std::vector<int16_t> first_texels;
    std::array<double, measured_repeats> timings{};
    double max_texel_error = 0, max_probe_error = 0;
    for (size_t repeat = 0; repeat <= timings.size(); ++repeat) {
        auto atlas = atlas_texture_readback(budget, s4_atlas_bake_bytecode, s4_atlas_sample_bytecode,
                                            packed.bytes, constants, extent, packed.constants.job_count,
                                            packed.constants.sample_count);
        if (!std::isfinite(atlas.bake_gpu_ms) || atlas.bake_gpu_ms < 0 ||
            atlas.texels.size() != texel_count || atlas.samples.size() != probes.size()) {
            throw std::runtime_error("Unexpected atlas GPU timing or readback size");
        }
        std::printf("S4_BAKE_1000_REPEAT repeat=%zu phase=%s bake_gpu_ms=%.9g\n",
                    repeat, repeat == 0 ? "warmup" : "measured", atlas.bake_gpu_ms);
        std::fflush(stdout);
        max_probe_error = std::max(max_probe_error, verify_probes(atlas, probes));
        if (repeat == 0) {
            max_texel_error = verify_texels(atlas.texels);
            first_texels = std::move(atlas.texels);
        } else {
            if (atlas.texels != first_texels) throw std::runtime_error("Atlas texels changed between repeats");
            timings[repeat - 1] = atlas.bake_gpu_ms;
        }
    }
    std::sort(timings.begin(), timings.end());
    std::printf("S4_BAKE_1000_SUMMARY measured=%zu min_gpu_ms=%.9g median_gpu_ms=%.9g max_gpu_ms=%.9g "
                "limit_ms=%.9g probes=%zu max_texel_error_mm=%.9g max_probe_error_mm=%.9g\n",
                timings.size(), timings.front(), timings[timings.size() / 2], timings.back(), limit_ms,
                probes.size(), max_texel_error, max_probe_error);
    return timings.back() < limit_ms ? 0 : 1;
}
} // namespace

int main(int argc, char**) {
    if (argc != 1) {
        std::fprintf(stderr, "Usage: atlas_bake_1000_bench\n");
        return 1;
    }
    const int result = run_guarded_bench(run);
    std::printf("S4_BAKE_1000_%s\n", result == 0 ? "PASS" : "FAIL");
    return result;
}
