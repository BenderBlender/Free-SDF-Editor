#pragma once

#include "brick_program.h"
#include <array>

namespace sdf {
struct AtlasBrickPlacement {
    std::array<int32_t, 3> brick;
    std::array<uint32_t, 3> slot;
};
struct AtlasBakeJob {
    int32_t lattice_base[3];
    uint32_t program_offset;
    uint32_t atlas_base[3];
    uint32_t program_count;
};
struct AtlasSample {
    float local[3];
    uint32_t job_index;
};
struct AtlasBakeConstants {
    uint32_t edit_count, job_offset, job_count, sample_offset, sample_count;
    float spacing, band;
    float evaluation_band;
};
static_assert(sizeof(AtlasBakeJob) == 32 && offsetof(AtlasBakeJob, program_offset) == 12 &&
              offsetof(AtlasBakeJob, atlas_base) == 16 && offsetof(AtlasBakeJob, program_count) == 28);
static_assert(sizeof(AtlasSample) == 16 && offsetof(AtlasSample, job_index) == 12);
static_assert(sizeof(AtlasBakeConstants) == 32 && offsetof(AtlasBakeConstants, spacing) == 20 &&
              offsetof(AtlasBakeConstants, band) == 24 && offsetof(AtlasBakeConstants, evaluation_band) == 28);

struct PackedAtlasBake {
    std::vector<std::byte> bytes;
    AtlasBakeConstants constants;
};

// extent задаётся в текселях. Грани соседей совпадают в мировой сетке, даже если
// физические слоты расположены в разных частях текстуры.
PackedAtlasBake pack_atlas_bake(const BrickProgram& program, float spacing,
                                std::span<const AtlasBrickPlacement> placements, std::array<uint32_t, 3> extent,
                                std::span<const AtlasSample> samples = {});
PackedAtlasBake pack_atlas_bake(std::span<const sdf_engine::Edit> edits,
                                std::span<const BrickInstruction> instructions, float spacing, float band,
                                std::span<const AtlasBrickPlacement> placements, std::array<uint32_t, 3> extent,
                                std::span<const AtlasSample> samples = {});
}
