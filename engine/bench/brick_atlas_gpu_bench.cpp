#include "atlas_texture_readback.h"
#include "brick_atlas_layout.h"
#include "brick_program.h"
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
#include <vector>

namespace {
using sdf::AtlasBrickPlacement;
using sdf::AtlasSample;
using sdf_engine::Edit;
using Index = std::array<uint32_t, 3>;
using Point = std::array<float, 3>;

constexpr uint32_t side = 8;
constexpr uint32_t pitch = side - 1;
constexpr size_t brick_volume = side * side * side;
constexpr Index extent{32, 16, 16};
constexpr size_t volume = extent[0] * extent[1] * extent[2];
constexpr float spacing = 0.5f;
constexpr float band = 0.75f;
constexpr double lsb = static_cast<double>(band) / 32767.0;
constexpr double tolerance = 0.5 * lsb + 2.0e-6;
constexpr double seam_tolerance = 2.0e-6;
constexpr int16_t sentinel = std::numeric_limits<int16_t>::min();

constexpr uint32_t right = 0, left = 1, marker = 2;
constexpr std::array placements{
    AtlasBrickPlacement{{0, 2, -1}, {3, 1, 1}},
    AtlasBrickPlacement{{-1, 2, -1}, {1, 1, 1}},
    AtlasBrickPlacement{{5, -1, 3}, {2, 1, 1}},
};
constexpr std::array names{"right", "left", "marker"};
using BrickField = std::array<float, brick_volume>;

Edit box(Point center, Point full_dimensions) {
    Edit edit{};
    edit.type = sdf_engine::PrimitiveType::Box;
    edit.op = sdf_engine::Operation::Union;
    edit.blend = sdf_engine::BlendMode::None;
    std::copy(center.begin(), center.end(), edit.transform.position);
    std::copy(full_dimensions.begin(), full_dimensions.end(), edit.params);
    return edit;
}

std::vector<Edit> make_edits() {
    std::vector<Edit> edits{
        box({0.25f, 8.25f, -1.75f}, {3.5f, 2.5f, 2.0f}),
        box({-0.5f, 10, -2.25f}, {1.5f, 1.25f, 1.25f}),
        box({19.25f, -1.75f, 12.25f}, {1, 1.5f, 2}),
    };
    for (int i = 0; i < 12; ++i)
        edits.push_back(box({64.0f + 3.0f * static_cast<float>(i), 32, -16}, {2, 2, 2}));
    return edits;
}

sdf::Vec3 world_position(const AtlasBrickPlacement& placement, Index local) {
    return {
        static_cast<float>(placement.brick[0] * static_cast<int32_t>(pitch) + static_cast<int32_t>(local[0])) * spacing,
        static_cast<float>(placement.brick[1] * static_cast<int32_t>(pitch) + static_cast<int32_t>(local[1])) * spacing,
        static_cast<float>(placement.brick[2] * static_cast<int32_t>(pitch) + static_cast<int32_t>(local[2])) * spacing,
    };
}

sdf::Bounds3 world_bounds(const AtlasBrickPlacement& placement) {
    const auto lower = world_position(placement, {0, 0, 0});
    const auto upper = world_position(placement, {pitch, pitch, pitch});
    return {{lower.x, lower.y, lower.z}, {upper.x, upper.y, upper.z}};
}

size_t offset(Index p, Index shape) {
    return (static_cast<size_t>(p[2]) * shape[1] + p[1]) * shape[0] + p[0];
}

size_t brick_offset(Index p) {
    return offset(p, {side, side, side});
}

size_t atlas_offset(uint32_t job, Index p) {
    for (size_t axis = 0; axis < p.size(); ++axis)
        p[axis] += placements[job].slot[axis] * side;
    return offset(p, extent);
}

struct Probes {
    std::vector<AtlasSample> list;
    size_t face_pairs = 0;
    std::array<size_t, 3> axis_pairs{};

    void add(uint32_t job, float x, float y, float z) {
        list.push_back({{x, y, z}, job});
    }
};

Probes make_probes() {
    Probes probes;
    constexpr std::array coordinates{0.0f, 0.125f, 1.25f, 2.75f, 3.5f, 5.125f, 6.25f, 6.875f, 7.0f};
    // Обе стороны общей грани читаются из разных физических ячеек.
    for (float z : coordinates) {
        for (float y : coordinates) {
            probes.add(left, 7, y, z);
            probes.add(right, 0, y, z);
            ++probes.face_pairs;
        }
    }
    for (float z : {1.25f, 2.75f, 4.875f}) {
        for (float y : {0.125f, 2.75f, 6.25f}) {
            probes.add(left, 6.875f, y, z);
            probes.add(right, 0.125f, y, z);
            probes.add(left, 6.75f, y, z);
            probes.add(right, 0.25f, y, z);
        }
    }

    // Внутренние пары различают перестановку каждой оси в координате сэмплера.
    probes.axis_pairs[0] = probes.list.size();
    probes.add(left, 3.75f, 2.75f, 3.625f);
    probes.add(left, 4.0f, 2.75f, 3.625f);
    probes.axis_pairs[1] = probes.list.size();
    probes.add(left, 5.5f, 0.125f, 3.5f);
    probes.add(left, 5.5f, 0.5f, 3.5f);
    probes.axis_pairs[2] = probes.list.size();
    probes.add(left, 5.5f, 2.5f, 1.25f);
    probes.add(left, 5.5f, 2.5f, 1.375f);

    for (uint32_t job : {left, right, marker}) {
        probes.add(job, 0, 0, 0);
        probes.add(job, 2, 5, 4);
        probes.add(job, 7, 7, 7);
        probes.add(job, 1.125f, 2.375f, 5.25f);
        probes.add(job, 6.875f, 6.75f, 0.125f);
    }
    return probes;
}

struct References {
    std::array<BrickField, placements.size()> fields;
    std::array<size_t, placements.size()> selected_counts;
};

template<class T>
T load_packed(std::span<const std::byte> bytes, size_t where) {
    if (where > bytes.size() || sizeof(T) > bytes.size() - where)
        throw std::runtime_error("Atlas packer returned an out-of-range record");
    T item;
    std::memcpy(&item, bytes.data() + where, sizeof(T));
    return item;
}

References verify_selection(std::span<const Edit> edits, std::span<const sdf::BrickInstruction> full,
                            const sdf::PackedAtlasBake& packed) {
    const sdf::BrickProgram program(edits, full, band);
    if (packed.constants.job_count != placements.size())
        throw std::runtime_error("Atlas packer returned an unexpected job count");
    References ref{};
    for (uint32_t job = 0; job < placements.size(); ++job) {
        const auto& placement = placements[job];
        const auto selected = program.select(world_bounds(placement));
        ref.selected_counts[job] = selected.size();
        const auto baked = load_packed<sdf::AtlasBakeJob>(
            packed.bytes, packed.constants.job_offset + job * sizeof(sdf::AtlasBakeJob));
        const auto bytes = std::as_bytes(std::span(selected));
        if (selected.empty() || selected.size() >= full.size() || baked.program_count != selected.size() ||
            baked.program_offset > packed.bytes.size() || bytes.size() > packed.bytes.size() - baked.program_offset ||
            !std::equal(bytes.begin(), bytes.end(), packed.bytes.data() + baked.program_offset)) {
            std::fprintf(stderr, "S4_ATLAS_PROGRAM_ERROR brick=%s full=%zu selected=%zu packed=%u offset=%u\n",
                         names[job], full.size(), selected.size(), baked.program_count, baked.program_offset);
            throw std::runtime_error("Atlas job did not use the verified selected program");
        }
        for (size_t axis = 0; axis < 3; ++axis) {
            const auto world_base = placement.brick[axis] * static_cast<int32_t>(pitch);
            const auto atlas_base = placement.slot[axis] * side;
            if (baked.lattice_base[axis] != world_base || baked.atlas_base[axis] != atlas_base) {
                std::fprintf(stderr, "S4_ATLAS_PLACEMENT_ERROR brick=%s axis=%zu world=%d expected_world=%d "
                                     "atlas=%u expected_atlas=%u\n",
                             names[job], axis, baked.lattice_base[axis], world_base, baked.atlas_base[axis], atlas_base);
                throw std::runtime_error("Packed atlas placement differs from fixture");
            }
        }

        for (uint32_t z = 0; z < side; ++z)
            for (uint32_t y = 0; y < side; ++y)
                for (uint32_t x = 0; x < side; ++x) {
                    const Index local{x, y, z};
                    const auto point = world_position(placement, local);
                    const float distance = program.eval_full(point);
                    const float reduced = program.eval_selected(selected, point);
                    if (!std::isfinite(distance) ||
                        std::bit_cast<uint32_t>(distance) != std::bit_cast<uint32_t>(reduced)) {
                        std::fprintf(stderr, "S4_ATLAS_CPU_PROGRAM_MISMATCH brick=%s xyz=%u,%u,%u "
                                             "full_mm=%.9g selected_mm=%.9g\n", names[job], x, y, z, distance, reduced);
                        throw std::runtime_error("Selected CPU field differs from full program");
                    }
                    ref.fields[job][brick_offset(local)] = distance;
                }
    }
    return ref;
}

double decode(int16_t encoded) {
    return std::max(-static_cast<double>(band), lsb * encoded);
}

double trilinear(std::span<const int16_t> texels, uint32_t job, const float local[3]) {
    Index lower{}, upper{};
    std::array<double, 3> f{};
    for (size_t axis = 0; axis < 3; ++axis) {
        lower[axis] = static_cast<uint32_t>(std::floor(local[axis]));
        upper[axis] = std::min(pitch, lower[axis] + 1);
        f[axis] = static_cast<double>(local[axis]) - lower[axis];
    }
    double sum = 0;
    for (uint32_t z = 0; z < 2; ++z)
        for (uint32_t y = 0; y < 2; ++y)
            for (uint32_t x = 0; x < 2; ++x) {
                const Index p{x ? upper[0] : lower[0], y ? upper[1] : lower[1], z ? upper[2] : lower[2]};
                const double w = (x ? f[0] : 1 - f[0]) * (y ? f[1] : 1 - f[1]) * (z ? f[2] : 1 - f[2]);
                sum += w * decode(texels[atlas_offset(job, p)]);
            }
    return sum;
}

struct Stats {
    size_t positive_band = 0, negative_band = 0, zero = 0;
    size_t positive_inner = 0, negative_inner = 0;
    size_t sentinel_texels = 0, seam_texels = 0;
    size_t marker_gap_pairs = 0;
    double max_texel_error = 0, max_sample_error = 0, max_seam_error = 0;
    std::array<double, 3> axes{};
};

void verify_texels(std::span<const int16_t> texels, const References& ref, Stats& stats) {
    std::array<bool, volume> filled{};
    for (uint32_t job = 0; job < placements.size(); ++job)
        for (uint32_t z = 0; z < side; ++z)
            for (uint32_t y = 0; y < side; ++y)
                for (uint32_t x = 0; x < side; ++x) {
                    const Index local{x, y, z};
                    const size_t atlas_index = atlas_offset(job, local);
                    const int16_t code = texels[atlas_index];
                    const double physical = decode(code);
                    const float expected = ref.fields[job][brick_offset(local)];
                    const double error = std::abs(physical - expected);
                    const bool endpoints_match = (expected != 0 || code == 0) &&
                        (expected != band || code == 32767) && (expected != -band || code <= -32767);
                    if (error > tolerance || !endpoints_match) {
                        std::fprintf(stderr, "S4_ATLAS_TEXEL_MISMATCH brick=%s xyz=%u,%u,%u atlas_index=%zu "
                                             "encoded=%d decoded_mm=%.9g expected_mm=%.9g error_mm=%.9g tolerance_mm=%.9g\n",
                                     names[job], x, y, z, atlas_index, code, physical, expected, error, tolerance);
                        throw std::runtime_error("Packed atlas texel differs from CPU field");
                    }
                    stats.max_texel_error = std::max(stats.max_texel_error, error);
                    stats.positive_band += expected == band;
                    stats.negative_band += expected == -band;
                    stats.zero += expected == 0;
                    stats.positive_inner += expected > 0 && expected < band;
                    stats.negative_inner += expected < 0 && expected > -band;
                    filled[atlas_index] = true;
                }
    for (size_t i = 0; i < texels.size(); ++i) {
        if (filled[i]) continue;
        if (texels[i] != sentinel) {
            std::fprintf(stderr, "S4_ATLAS_SENTINEL_MISMATCH atlas_index=%zu code=%d expected=%d\n", i, texels[i], sentinel);
            throw std::runtime_error("Atlas bake changed an unused slot");
        }
        ++stats.sentinel_texels;
    }
    if (!stats.positive_band || !stats.negative_band || !stats.zero || !stats.positive_inner || !stats.negative_inner)
        throw std::runtime_error("Atlas fixture did not exercise every signed distance range");

    for (uint32_t z = 0; z < side; ++z)
        for (uint32_t y = 0; y < side; ++y) {
            const auto a = texels[atlas_offset(left, {pitch, y, z})];
            const auto b = texels[atlas_offset(right, {0, y, z})];
            if (a != b) {
                std::fprintf(stderr, "S4_ATLAS_SEAM_MISMATCH y=%u z=%u left_code=%d right_code=%d\n", y, z, a, b);
                throw std::runtime_error("Common atlas face has different integer codes");
            }
            ++stats.seam_texels;
        }
}

void verify_samples(std::span<const int16_t> texels, std::span<const float> samples,
                    const Probes& probes, Stats& stats) {
    for (size_t i = 0; i < samples.size(); ++i) {
        const auto& probe = probes.list[i];
        const auto expected = trilinear(texels, probe.job_index, probe.local);
        const auto actual = samples[i];
        const double error = std::abs(actual - expected);
        if (!std::isfinite(actual) || error > tolerance) {
            std::fprintf(stderr, "S4_ATLAS_SAMPLE_MISMATCH probe=%zu brick=%s xyz=%.3f,%.3f,%.3f "
                                 "actual_mm=%.9g expected_mm=%.9g error_mm=%.9g tolerance_mm=%.9g\n",
                         i, names[probe.job_index], probe.local[0], probe.local[1], probe.local[2],
                         actual, expected, error, tolerance);
            throw std::runtime_error("Hardware filtered sample differs from trilinear interpolation");
        }
        stats.max_sample_error = std::max(stats.max_sample_error, error);
    }
    for (size_t i = 0; i < probes.face_pairs * 2; i += 2) {
        const double error = std::abs(static_cast<double>(samples[i]) - samples[i + 1]);
        if (error > seam_tolerance) {
            const auto& p = probes.list[i];
            std::fprintf(stderr, "S4_ATLAS_SAMPLE_SEAM_MISMATCH y=%.3f z=%.3f left_mm=%.9g right_mm=%.9g\n",
                         p.local[1], p.local[2], samples[i], samples[i + 1]);
            throw std::runtime_error("Filtered shared-face samples differ across slots");
        }
        stats.max_seam_error = std::max(stats.max_seam_error, error);
        const auto& p = probes.list[i];
        const float near_left_marker[]{0, p.local[1], p.local[2]};
        const float near_right_marker[]{7, p.local[1], p.local[2]};
        const double face = trilinear(texels, p.job_index, p.local);
        const auto separation = std::min(std::abs(face - trilinear(texels, marker, near_left_marker)),
                                         std::abs(face - trilinear(texels, marker, near_right_marker)));
        stats.marker_gap_pairs += separation > 0.125;
    }
    if (!stats.marker_gap_pairs)
        throw std::runtime_error("Atlas marker did not distinguish a leaking filter at the seam");
    for (size_t axis = 0; axis < stats.axes.size(); ++axis) {
        const size_t index = probes.axis_pairs[axis];
        stats.axes[axis] = std::abs(static_cast<double>(samples[index]) - samples[index + 1]);
        if (stats.axes[axis] <= 16 * tolerance) {
            std::fprintf(stderr, "S4_ATLAS_AXIS_ERROR axis=%zu difference_mm=%.9g\n", axis, stats.axes[axis]);
            throw std::runtime_error("Atlas probe pair could not distinguish its varying axis");
        }
    }
}

void print_slice(uint32_t job, std::span<const int16_t> texels, const BrickField& field) {
    constexpr uint32_t z = 4;
    std::printf("S4_ATLAS_SLICE brick=%s z=%u gpu=", names[job], z);
    for (uint32_t y = 0; y < side; ++y)
        for (uint32_t x = 0; x < side; ++x)
            std::printf("%s%.9g", x || y ? "," : "", decode(texels[atlas_offset(job, {x, y, z})]));
    std::printf(" ref=");
    for (uint32_t y = 0; y < side; ++y)
        for (uint32_t x = 0; x < side; ++x)
            std::printf("%s%.9g", x || y ? "," : "", field[brick_offset({x, y, z})]);
    std::putchar('\n');
}

int run(BenchGpuBudget& budget) {
    const auto edits = make_edits();
    std::vector<sdf::BrickInstruction> full;
    for (uint32_t id = 0; id < edits.size(); ++id)
        full.push_back({sdf::BrickInstructionKind::Edit, id});
    const auto probes = make_probes();
    const auto packed = sdf::pack_atlas_bake(edits, full, spacing, band, placements, extent, probes.list);
    if (packed.constants.sample_count != probes.list.size())
        throw std::runtime_error("Atlas packer returned an unexpected probe count");
    const auto ref = verify_selection(edits, full, packed);
    const auto constants = std::bit_cast<std::array<uint32_t, 8>>(packed.constants);
    const auto result = atlas_texture_readback(budget, s4_atlas_bake_bytecode, s4_atlas_sample_bytecode,
                                                packed.bytes, constants, extent, packed.constants.job_count,
                                                packed.constants.sample_count);
    if (result.texels.size() != volume || result.samples.size() != probes.list.size()) {
        std::fprintf(stderr, "S4_ATLAS_READBACK_ERROR texels=%zu expected_texels=%zu samples=%zu expected_samples=%zu\n",
                     result.texels.size(), volume, result.samples.size(), probes.list.size());
        return 1;
    }

    Stats stats;
    verify_texels(result.texels, ref, stats);
    verify_samples(result.texels, result.samples, probes, stats);
    size_t total_selected = 0;
    for (size_t job = 0; job < placements.size(); ++job) {
        const auto& p = placements[job];
        total_selected += ref.selected_counts[job];
        std::printf("S4_ATLAS_BRICK brick=%s world=%d,%d,%d slot=%u,%u,%u full_instructions=%zu selected_instructions=%zu\n",
                     names[job], p.brick[0], p.brick[1], p.brick[2], p.slot[0], p.slot[1], p.slot[2],
                     full.size(), ref.selected_counts[job]);
    }
    print_slice(left, result.texels, ref.fields[left]);
    print_slice(right, result.texels, ref.fields[right]);
    std::printf("S4_ATLAS_PASS format=R16_SNORM extent=%u,%u,%u bricks=%zu spacing_mm=%.9g band_mm=%.9g "
                 "baked_texels=%zu sentinel_texels=%zu probes=%zu raw_face_pairs=%zu sampled_face_pairs=%zu "
                 "marker_gap_pairs=%zu full_instructions=%zu selected_instructions=%zu "
                 "positive_band=%zu negative_band=%zu zero=%zu positive_inner=%zu negative_inner=%zu "
                 "lsb_mm=%.9g tolerance_mm=%.9g max_texel_error_mm=%.9g max_sample_error_mm=%.9g "
                 "max_seam_error_mm=%.9g seam_tolerance_mm=%.9g axis_delta_mm=%.9g,%.9g,%.9g\n",
                 extent[0], extent[1], extent[2], placements.size(), spacing, band,
                 placements.size() * brick_volume, stats.sentinel_texels, result.samples.size(), stats.seam_texels,
                 probes.face_pairs, stats.marker_gap_pairs, placements.size() * full.size(), total_selected,
                 stats.positive_band, stats.negative_band, stats.zero, stats.positive_inner, stats.negative_inner,
                 lsb, tolerance, stats.max_texel_error, stats.max_sample_error, stats.max_seam_error, seam_tolerance,
                 stats.axes[0], stats.axes[1], stats.axes[2]);
    return 0;
}
} // namespace

int main(int argc, char**) {
    if (argc == 1) return run_guarded_bench(run);
    std::fprintf(stderr, "Usage: brick_atlas_gpu_bench\n");
    return 1;
}
