#include "brick_atlas_layout.h"

#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>

namespace sdf {
namespace {
uint32_t append_bytes(std::vector<std::byte>& data, std::span<const std::byte> bytes) {
    if (bytes.size() > UINT32_MAX - data.size())
        throw std::length_error("Atlas batch exceeds 32-bit shader address space");
    const auto offset = static_cast<uint32_t>(data.size());
    data.insert(data.end(), bytes.begin(), bytes.end());
    return offset;
}

int32_t lattice_axis(int32_t brick, float spacing, float& lower, float& upper) {
    const int64_t base = int64_t{7} * brick;
    if (base < INT32_MIN || base + 7 > INT32_MAX)
        throw std::overflow_error("Brick lattice index exceeds shader integer range");
    lower = static_cast<float>(base) * spacing;
    upper = lower;
    for (int i = 1; i <= 7; ++i) {
        const float coordinate = static_cast<float>(base + i) * spacing;
        if (!std::isfinite(coordinate) || !(coordinate > upper) || !std::isfinite(lower))
            throw std::overflow_error("World-space brick samples are not distinct finite floats");
        upper = coordinate;
    }
    return static_cast<int32_t>(base);
}
}

PackedAtlasBake pack_atlas_bake(const BrickProgram& program, float spacing,
                                std::span<const AtlasBrickPlacement> placements, std::array<uint32_t, 3> extent,
                                std::span<const AtlasSample> samples) {
    const auto edits = program.edits();
    const float band = program.band();
    if (!std::isnormal(spacing) || spacing <= 0 || !std::isnormal(band) || band <= 0)
        throw std::invalid_argument("Atlas spacing and band must be positive normal floats");
    for (uint32_t size : extent)
        if (size == 0 || size > 2048 || size % 8 != 0)
            throw std::invalid_argument("Invalid 3D brick atlas dimensions");
    if (edits.size_bytes() > UINT32_MAX || placements.size() > UINT32_MAX / sizeof(AtlasBakeJob) ||
        samples.size_bytes() > UINT32_MAX)
        throw std::length_error("Atlas inputs exceed shader address range");
    PackedAtlasBake out{};
    auto& c = out.constants;
    c.spacing = spacing;
    c.band = band;
    c.evaluation_band = program.evaluation_band();
    c.edit_count = static_cast<uint32_t>(edits.size());
    append_bytes(out.bytes, std::as_bytes(edits));
    std::vector<AtlasBakeJob> jobs;
    jobs.reserve(placements.size());
    std::set<std::array<uint32_t, 3>> occupied;
    for (const auto& placement : placements) {
        AtlasBakeJob job{};
        Bounds3 bounds{};
        for (int i = 0; i < 3; ++i) {
            if (placement.slot[i] >= extent[i] / 8)
                throw std::invalid_argument("Brick slot outside the atlas");
            job.atlas_base[i] = 8 * placement.slot[i];
            job.lattice_base[i] = lattice_axis(placement.brick[i], spacing, bounds.lower[i], bounds.upper[i]);
        }
        if (!occupied.insert(placement.slot).second) throw std::invalid_argument("Duplicate atlas slot");
        const auto selected = program.select(bounds);
        job.program_offset = append_bytes(out.bytes, std::as_bytes(std::span(selected)));
        job.program_count = static_cast<uint32_t>(selected.size());
        jobs.push_back(job);
    }
    c.job_count = static_cast<uint32_t>(jobs.size());
    c.job_offset = append_bytes(out.bytes, std::as_bytes(std::span(jobs)));
    for (const auto& sample : samples) {
        if (sample.job_index >= jobs.size()) throw std::invalid_argument("Unknown atlas sample job");
        for (float x : sample.local)
            if (!(x >= 0 && x <= 7)) throw std::invalid_argument("Sample outside brick");
    }
    c.sample_count = static_cast<uint32_t>(samples.size());
    c.sample_offset = append_bytes(out.bytes, std::as_bytes(samples));
    return out;
}

PackedAtlasBake pack_atlas_bake(std::span<const sdf_engine::Edit> edits,
                                std::span<const BrickInstruction> instructions, float spacing, float band,
                                std::span<const AtlasBrickPlacement> placements, std::array<uint32_t, 3> extent,
                                std::span<const AtlasSample> samples) {
    return pack_atlas_bake(BrickProgram(edits, instructions, band), spacing, placements, extent, samples);
}
}
