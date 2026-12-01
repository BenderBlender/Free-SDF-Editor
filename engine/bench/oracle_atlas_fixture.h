#pragma once

#include "atlas_texture_readback.h"
#include "oracle_scene.h"
#include "render.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <vector>

struct OracleAtlasValidation {
    bool passed = false;
    uint64_t source_checks_count = 0;
    uint64_t selected_checks = 0;
    uint64_t double_checks = 0;
    uint64_t probe_checks = 0;
    double max_selected_error = 0;
    double max_double_error = 0;
    double max_probe_error = 0;
};

class OracleAtlasFixture {
public:
    OracleAtlasFixture(OracleAtlasFixture&&) noexcept;
    OracleAtlasFixture& operator=(OracleAtlasFixture&&) noexcept;
    ~OracleAtlasFixture();
    OracleAtlasFixture(const OracleAtlasFixture&) = delete;
    OracleAtlasFixture& operator=(const OracleAtlasFixture&) = delete;

    std::span<const OracleEdit> oracle_edits() const;
    const sdf::BrickProgram& program() const;
    const sdf::ResidentRenderScene& prepared() const;
    const sdf::PackedAtlasBake& packed_bake() const;
    std::span<const sdf::AtlasBrickPlacement> placements() const;
    std::span<const sdf::AtlasSample> probes() const;
    uint32_t job_count() const;
    uint32_t texel_count() const;
    size_t legacy_physical_offset(uint32_t job, std::array<uint32_t, 3> local) const;
    const sdf::AtlasBakeConstants& constants() const;
    const std::vector<std::vector<sdf::BrickInstruction>>& selected_programs() const;
    double preparation_cpu_ms() const;

    double verify_selected(std::span<const int16_t> texels);
    double verify_double(std::span<const int16_t> texels);
    double verify_probes(const AtlasTextureResult& atlas);
    const OracleAtlasValidation& validation() const;
    void print_layout(double pack_cpu_ms) const;
    void dump(const std::filesystem::path& directory, std::span<const int16_t> texels) const;

private:
    struct Impl;
    explicit OracleAtlasFixture(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
    friend OracleAtlasFixture make_oracle_atlas_fixture();
};

OracleAtlasFixture make_oracle_atlas_fixture();
