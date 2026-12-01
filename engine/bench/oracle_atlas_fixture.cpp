#include "oracle_atlas_fixture.h"
#include "brick_atlas_layout.h"
#include "oracle_native_scene.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <limits>
#include <memory>
#include <locale>
#include <numeric>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {
using Index = std::array<uint32_t, 3>;
using Point = std::array<double, 3>;
using Clock = std::chrono::steady_clock;

constexpr uint32_t edit_count = 1000;
constexpr uint32_t side = 8, pitch = side - 1, brick_volume = side * side * side;
constexpr Index world_grid{26, 14, 4}, slot_grid{13, 14, 8}, extent{104, 112, 64};
constexpr Index brick_extent{side, side, side};
constexpr std::array<int32_t, 3> first_brick{-13, -7, -2};
constexpr uint32_t jobs = world_grid[0] * world_grid[1] * world_grid[2];
constexpr uint32_t permutation_multiplier = 37, permutation_offset = 17;
constexpr uint32_t texel_count = jobs * brick_volume;
constexpr uint32_t double_checks = 1024;
constexpr float spacing = 1, band = 0.8660254037844386f;
constexpr double tolerance = 0.5 * band / 32767.0 + 1.0e-4;
constexpr double probe_tolerance = 0.5 * band / 32767.0 + 2.0e-6;

static_assert(std::gcd(permutation_multiplier, jobs) == 1);
static_assert(texel_count == extent[0] * extent[1] * extent[2]);

constexpr Index xyz(uint32_t linear, Index shape) {
    return {linear % shape[0], linear / shape[0] % shape[1], linear / (shape[0] * shape[1])};
}

constexpr auto make_placements() {
    std::array<sdf::AtlasBrickPlacement, jobs> out{};
    for (uint32_t job = 0; job < jobs; ++job) {
        const Index cell = xyz(job, world_grid);
        for (size_t axis = 0; axis < cell.size(); ++axis) {
            out[job].brick[axis] = first_brick[axis] + static_cast<int32_t>(cell[axis]);
        }
        out[job].slot = xyz((permutation_multiplier * job + permutation_offset) % jobs, slot_grid);
    }
    return out;
}

constexpr auto placements = make_placements();

Point world_point(uint32_t job, Index local) {
    Point world{};
    for (size_t axis = 0; axis < world.size(); ++axis) {
        world[axis] = (placements[job].brick[axis] * static_cast<int32_t>(pitch) +
                       static_cast<int32_t>(local[axis])) * static_cast<double>(spacing);
    }
    return world;
}

sdf::Vec3 as_float(const Point& point) {
    return {static_cast<float>(point[0]), static_cast<float>(point[1]), static_cast<float>(point[2])};
}

size_t atlas_offset(uint32_t job, Index local) {
    for (size_t axis = 0; axis < local.size(); ++axis) local[axis] += placements[job].slot[axis] * side;
    return (static_cast<size_t>(local[2]) * extent[1] + local[1]) * extent[0] + local[0];
}

double decode(int16_t code) {
    return std::max(-1.0, static_cast<double>(code) / 32767.0) * band;
}

double distance_to_envelope(Point deltas) {
    const double inner = std::min(0.0, std::max({deltas[0], deltas[1], deltas[2]}));
    double squared = 0;
    for (const double delta : deltas) {
        const double outside = std::max(0.0, delta);
        squared += outside * outside;
    }
    return inner + std::sqrt(squared);
}

double oracle_distance(const OracleEdit& edit, const Point& point) {
    // Эталон читает исходный стек S2 и его габариты, обходя нативные Edit и SDF API.
    const double x = point[0] - edit.center[0], y = point[1] - edit.center[1], z = point[2] - edit.center[2];
    switch (edit.shape) {
    case OracleShape::Box:
        return distance_to_envelope({std::abs(x) - edit.size[0], std::abs(y) - edit.size[1],
                                     std::abs(z) - edit.size[2]});
    case OracleShape::Sphere:
        return std::sqrt(x * x + y * y + z * z) - edit.size[0];
    case OracleShape::CylinderZ: {
        const double radial = std::sqrt(x * x + y * y) - edit.size[0];
        const double axial = std::abs(z) - edit.size[1];
        return distance_to_envelope({radial, axial, std::numeric_limits<double>::lowest()});
    }
    }
    throw std::runtime_error("Unknown shape in S2 reference");
}

double oracle_field(std::span<const OracleEdit> edits, const Point& point) {
    double accumulated = std::numeric_limits<double>::infinity();
    for (const auto& edit : edits) {
        const double distance = oracle_distance(edit, point);
        accumulated = edit.op == OracleOp::Union ? std::min(accumulated, distance)
                                                 : std::max(accumulated, -distance);
    }
    return std::clamp(accumulated, -static_cast<double>(band), static_cast<double>(band));
}

constexpr auto make_probes() {
    std::array<sdf::AtlasSample, 32> probes{};
    constexpr uint32_t slice = world_grid[0] * world_grid[1];
    for (uint32_t i = 0; i < probes.size(); ++i) {
        // Мировой слой [-7,0] содержит лицевую поверхность плиты и край коротких цилиндров.
        probes[i] = {{3.25f, 3.5f, i < probes.size() / 2 ? 3.75f : 2.75f}, slice + (53 * i + 41) % slice};
    }
    return probes;
}

std::vector<std::vector<sdf::BrickInstruction>> unpack_jobs(const sdf::PackedAtlasBake& packed) {
    const auto& constants = packed.constants;
    if (constants.edit_count != edit_count || constants.job_count != jobs ||
        constants.sample_count != make_probes().size() ||
        constants.job_offset + jobs * sizeof(sdf::AtlasBakeJob) > packed.bytes.size()) {
        throw std::runtime_error("Unexpected packed Oracle atlas layout");
    }
    size_t program_offset = edit_count * sizeof(sdf_engine::Edit);
    std::vector<std::vector<sdf::BrickInstruction>> instructions(jobs);
    for (uint32_t job = 0; job < jobs; ++job) {
        sdf::AtlasBakeJob entry{};
        std::memcpy(&entry, packed.bytes.data() + constants.job_offset + job * sizeof(entry), sizeof(entry));
        for (size_t axis = 0; axis < 3; ++axis) {
            if (entry.lattice_base[axis] != placements[job].brick[axis] * static_cast<int32_t>(pitch) ||
                entry.atlas_base[axis] != placements[job].slot[axis] * side) {
                throw std::runtime_error("Packed brick position differs from the fixture");
            }
        }
        const size_t bytes = entry.program_count * sizeof(sdf::BrickInstruction);
        if (entry.program_count > edit_count || entry.program_offset != program_offset ||
            program_offset + bytes > constants.job_offset) {
            throw std::runtime_error("Packed program is outside the job instruction region");
        }
        instructions[job].resize(entry.program_count);
        if (bytes != 0) std::memcpy(instructions[job].data(), packed.bytes.data() + program_offset, bytes);
        program_offset += bytes;
    }
    if (program_offset != constants.job_offset) throw std::runtime_error("Unclaimed packed program bytes");
    return instructions;
}

void print_layout(const std::vector<std::vector<sdf::BrickInstruction>>& selected, size_t packed_bytes,
                  double pack_cpu_ms) {
    std::vector<size_t> lengths;
    lengths.reserve(selected.size());
    for (const auto& instructions : selected) lengths.push_back(instructions.size());
    std::sort(lengths.begin(), lengths.end());
    const size_t sum = std::accumulate(lengths.begin(), lengths.end(), size_t{0});
    const double median = 0.5 * static_cast<double>(lengths[(lengths.size() - 1) / 2] + lengths[lengths.size() / 2]);
    std::printf("S4_ORACLE_BAKE_LAYOUT source_instructions=%u jobs=%u selected_min=%zu selected_median=%.9g "
                "selected_max=%zu selected_total=%zu packed_bytes=%zu texels=%u texel_bytes=%zu pack_cpu_ms=%.9g\n",
                edit_count, jobs, lengths.front(), median, lengths.back(), sum, packed_bytes, texel_count,
                texel_count * sizeof(int16_t), pack_cpu_ms);
}

double verify_sample(double actual, double expected, double allowed, const char* kind, uint32_t job, Index local) {
    const double error = std::abs(actual - expected);
    if (!(error <= allowed)) {
        std::fprintf(stderr, "Oracle atlas %s mismatch job=%u local=%u,%u,%u actual=%.9g expected=%.9g\n",
                     kind, job, local[0], local[1], local[2], actual, expected);
        throw std::runtime_error("Oracle atlas sample differs from reference");
    }
    return error;
}

double verify_selected(std::span<const int16_t> texels, const sdf::BrickProgram& program,
                       const std::vector<std::vector<sdf::BrickInstruction>>& selected) {
    double maximum = 0;
    for (uint32_t job = 0; job < jobs; ++job) {
        for (uint32_t offset = 0; offset < brick_volume; ++offset) {
            const Index local = xyz(offset, brick_extent);
            const double expected = program.eval_selected(selected[job], as_float(world_point(job, local)));
            const double actual = decode(texels[atlas_offset(job, local)]);
            maximum = std::max(maximum, verify_sample(actual, expected, tolerance, "selected", job, local));
        }
    }
    return maximum;
}

double verify_double(std::span<const int16_t> texels, std::span<const OracleEdit> oracle) {
    double maximum = 0;
    uint32_t rng = 0x932f51u;
    for (uint32_t i = 0; i < double_checks; ++i) {
        // Стратификация идёт по мировым блокам до перестановки слотов.
        const uint32_t lo = i * texel_count / double_checks;
        const uint32_t hi = (i + 1) * texel_count / double_checks;
        rng = 1664525u * rng + 1013904223u;
        const uint32_t index = lo + (rng >> 8) % (hi - lo);
        const uint32_t job = index / brick_volume;
        const Index local = xyz(index % brick_volume, brick_extent);
        const double actual = decode(texels[atlas_offset(job, local)]);
        const double expected = oracle_field(oracle, world_point(job, local));
        maximum = std::max(maximum, verify_sample(actual, expected, tolerance, "full double", job, local));
    }
    return maximum;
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
        Index local = lower;
        double weight = 1;
        for (size_t axis = 0; axis < lower.size(); ++axis) {
            const uint32_t upper = (corner >> axis) & 1u;
            local[axis] += upper;
            weight *= upper ? fraction[axis] : 1 - fraction[axis];
        }
        value += weight * decode(texels[atlas_offset(probe.job_index, local)]);
    }
    return value;
}

double verify_probes(const AtlasTextureResult& atlas, std::span<const sdf::AtlasSample> probes) {
    double maximum = 0;
    for (size_t i = 0; i < probes.size(); ++i) {
        const double error = std::abs(atlas.samples[i] - trilinear(atlas.texels, probes[i]));
        if (!(error <= probe_tolerance)) {
            std::fprintf(stderr, "Oracle hardware probe mismatch probe=%zu job=%u error_mm=%.9g\n",
                         i, probes[i].job_index, error);
            throw std::runtime_error("Oracle hardware sample differs from decoded trilinear field");
        }
        maximum = std::max(maximum, error);
    }
    return maximum;
}

void dump_atlas(const std::filesystem::path& directory, std::span<const int16_t> texels,
                const std::vector<std::vector<sdf::BrickInstruction>>& selected,
                const sdf::AtlasBakeConstants& constants) {
    std::filesystem::create_directories(directory);
    std::ofstream raw;
    raw.exceptions(std::ios::failbit | std::ios::badbit);
    raw.open(directory / "atlas.i16", std::ios::binary);
    // Readback уже идёт по физическим координатам с быстрым X. На D3D12 коды хранятся little-endian.
    static_assert(std::endian::native == std::endian::little);
    raw.write(reinterpret_cast<const char*>(texels.data()), static_cast<std::streamsize>(texels.size_bytes()));
    raw.close();

    std::ofstream programs;
    programs.exceptions(std::ios::failbit | std::ios::badbit);
    programs.imbue(std::locale::classic());
    programs.open(directory / "programs.csv");
    programs << "job,bx,by,bz,sx,sy,sz,instructions\n";
    for (uint32_t job = 0; job < jobs; ++job) {
        const auto& [brick, slot] = placements[job];
        programs << job << ',' << brick[0] << ',' << brick[1] << ',' << brick[2] << ','
                 << slot[0] << ',' << slot[1] << ',' << slot[2] << ',' << selected[job].size() << '\n';
    }
    programs.close();

    std::ofstream json;
    json.exceptions(std::ios::failbit | std::ios::badbit);
    json.imbue(std::locale::classic());
    json.open(directory / "atlas.json");
    const auto write_axes = [&json](std::string_view name, const auto& axes) {
        json << "  \"" << name << "\": [" << axes[0] << ", " << axes[1] << ", " << axes[2] << "],\n";
    };
    json << std::setprecision(std::numeric_limits<float>::max_digits10)
         << "{\n  \"format\": \"R16_SNORM\",\n  \"byte_order\": \"little\",\n"
         << "  \"layout\": \"physical_xyz_x_fast\",\n"
         << "  \"spacing\": " << constants.spacing << ",\n  \"band\": " << constants.band << ",\n"
         << "  \"brick_side\": " << side << ",\n  \"brick_pitch\": " << pitch << ",\n";
    write_axes("extent", extent);
    write_axes("world_grid", world_grid);
    write_axes("slot_grid", slot_grid);
    write_axes("first_brick", first_brick);
    json << "  \"permutation_multiplier\": " << permutation_multiplier
         << ",\n  \"permutation_offset\": " << permutation_offset
         << ",\n  \"source_count\": " << constants.edit_count << "\n}\n";
    json.close();
}

} // namespace

struct OracleAtlasFixture::Impl {
    std::vector<OracleEdit> oracle = make_oracle_scene(edit_count);
    std::vector<sdf_engine::Edit> edits = native_oracle_edits(oracle);
    std::vector<sdf::BrickInstruction> source = [] (size_t count) {
        std::vector<sdf::BrickInstruction> out; out.reserve(count);
        for (uint32_t i = 0; i < count; ++i) out.push_back({sdf::BrickInstructionKind::Edit, i});
        return out;
    }(edits.size());
    std::array<sdf::AtlasSample, 32> probes = make_probes();
    std::unique_ptr<sdf::BrickProgram> program;
    std::unique_ptr<sdf::ResidentRenderScene> prepared;
    std::vector<std::vector<sdf::BrickInstruction>> selected;
    OracleAtlasValidation validation;
    double prepare_ms = 0;
    Impl() {
        if (edits.size() != edit_count) throw std::runtime_error("Unexpected Oracle scene size");
        const auto start = std::chrono::steady_clock::now();
        program = std::make_unique<sdf::BrickProgram>(edits, source, band);
        prepared = std::make_unique<sdf::ResidentRenderScene>(sdf::ResidentRenderScene::prepare(*program, spacing, ::placements, extent, probes));
        prepare_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        selected = unpack_jobs(prepared->bake());
    }
};

OracleAtlasFixture::OracleAtlasFixture(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
OracleAtlasFixture::OracleAtlasFixture(OracleAtlasFixture&&) noexcept = default;
OracleAtlasFixture& OracleAtlasFixture::operator=(OracleAtlasFixture&&) noexcept = default;
OracleAtlasFixture::~OracleAtlasFixture() = default;
OracleAtlasFixture make_oracle_atlas_fixture() { return OracleAtlasFixture(std::make_unique<OracleAtlasFixture::Impl>()); }
std::span<const OracleEdit> OracleAtlasFixture::oracle_edits() const { return impl_->oracle; }
const sdf::BrickProgram& OracleAtlasFixture::program() const { return *impl_->program; }
const sdf::ResidentRenderScene& OracleAtlasFixture::prepared() const { return *impl_->prepared; }
const sdf::PackedAtlasBake& OracleAtlasFixture::packed_bake() const { return impl_->prepared->bake(); }
std::span<const sdf::AtlasBrickPlacement> OracleAtlasFixture::placements() const { return ::placements; }
std::span<const sdf::AtlasSample> OracleAtlasFixture::probes() const { return impl_->probes; }
uint32_t OracleAtlasFixture::job_count() const { return jobs; }
uint32_t OracleAtlasFixture::texel_count() const { return ::texel_count; }
size_t OracleAtlasFixture::legacy_physical_offset(uint32_t job, std::array<uint32_t, 3> local) const { return atlas_offset(job, local); }
const sdf::AtlasBakeConstants& OracleAtlasFixture::constants() const { return impl_->prepared->bake().constants; }
const std::vector<std::vector<sdf::BrickInstruction>>& OracleAtlasFixture::selected_programs() const { return impl_->selected; }
double OracleAtlasFixture::verify_selected(std::span<const int16_t> texels) {
    try {
        if (texels.size() != ::texel_count) throw std::runtime_error("Oracle selected readback size mismatch");
        const double e = ::verify_selected(texels, *impl_->program, impl_->selected);
        impl_->validation.selected_checks += ::texel_count;
        impl_->validation.source_checks_count += ::texel_count;
        impl_->validation.max_selected_error = std::max(impl_->validation.max_selected_error, e);
        impl_->validation.passed = impl_->validation.selected_checks > 0 && impl_->validation.double_checks > 0 && impl_->validation.probe_checks > 0;
        return e;
    } catch (...) { impl_->validation.passed = false; throw; }
}
double OracleAtlasFixture::verify_double(std::span<const int16_t> texels) {
    try {
        if (texels.size() != ::texel_count) throw std::runtime_error("Oracle double readback size mismatch");
        const double e = ::verify_double(texels, impl_->oracle);
        impl_->validation.double_checks += double_checks;
        impl_->validation.source_checks_count += double_checks;
        impl_->validation.max_double_error = std::max(impl_->validation.max_double_error, e);
        impl_->validation.passed = impl_->validation.selected_checks > 0 && impl_->validation.double_checks > 0 && impl_->validation.probe_checks > 0;
        return e;
    } catch (...) { impl_->validation.passed = false; throw; }
}
double OracleAtlasFixture::verify_probes(const AtlasTextureResult& atlas) {
    try {
        if (atlas.texels.size() != ::texel_count || atlas.samples.size() != impl_->probes.size())
            throw std::runtime_error("Oracle probe readback size mismatch");
        const double e = ::verify_probes(atlas, impl_->probes);
        impl_->validation.probe_checks += impl_->probes.size();
        impl_->validation.max_probe_error = std::max(impl_->validation.max_probe_error, e);
        impl_->validation.passed = impl_->validation.selected_checks > 0 && impl_->validation.double_checks > 0 && impl_->validation.probe_checks > 0;
        return e;
    } catch (...) { impl_->validation.passed = false; throw; }
}
const OracleAtlasValidation& OracleAtlasFixture::validation() const { return impl_->validation; }
double OracleAtlasFixture::preparation_cpu_ms() const { return impl_->prepare_ms; }
void OracleAtlasFixture::print_layout(double pack_cpu_ms) const { ::print_layout(impl_->selected, impl_->prepared->bake().bytes.size(), pack_cpu_ms); }
void OracleAtlasFixture::dump(const std::filesystem::path& dir, std::span<const int16_t> texels) const { dump_atlas(dir, texels, impl_->selected, impl_->prepared->bake().constants); }
