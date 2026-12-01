#include "atlas_texture_readback.h"
#include "oracle_frame_bytecode.h"
#include "oracle_frame_layout.h"
#include "oracle_native_scene.h"
#include "oracle_validator.h"
#include "s4_atlas_bake_bytecode.h"
#include "s4_atlas_sample_bytecode.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <numeric>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using Index = std::array<uint32_t, 3>;
using Point = std::array<double, 3>;
using Clock = std::chrono::steady_clock;

enum class Mode : uint32_t { Cache, Hybrid, Exact, All };
constexpr std::array modes{Mode::Cache, Mode::Hybrid, Mode::Exact};
constexpr std::array names{"cache", "hybrid", "exact", "all"};
constexpr auto name(Mode mode) { return names[static_cast<size_t>(mode)]; }

constexpr uint32_t edit_count = 1000, side = 8, pitch = 7, volume = side * side * side;
constexpr uint32_t jobs = 1456, texels = jobs * volume;
constexpr uint32_t double_checks = 1024, frame_checks = 2048;
constexpr uint32_t max_steps = 512;
constexpr size_t repeats = 4;
constexpr Index grid{26, 14, 4}, slots{13, 14, 8}, extent{104, 112, 64};
constexpr std::array<int32_t, 3> first_brick{-13, -7, -2};
constexpr Point lower{-91, -49, -14}, upper{91, 49, 14};
constexpr float spacing = 1, band = 0.8660254037844386f, frame_width = 200;
constexpr float exact_error = 32 * std::numeric_limits<float>::epsilon() * 256;
constexpr float advance_error = 8 * std::numeric_limits<float>::epsilon() * 32;
constexpr double double_guard = 1e-9;
constexpr double texel_tolerance = 0.5 * band / 32767.0 + 1e-4;
constexpr double preflight_probe_tolerance = 0.5 * band / 32767.0 + 2e-6;
constexpr double manual_arithmetic_guard = 32.0 * std::numeric_limits<float>::epsilon() * (double(spacing) + band);
constexpr double infinity = std::numeric_limits<double>::infinity();

struct Options {
    uint32_t width = 320;
    Mode mode = Mode::All;
    uint32_t batch_groups = 128;
    std::filesystem::path dump;
};

constexpr Index xyz(uint32_t index, Index dimensions) {
    return {index % dimensions[0], index / dimensions[0] % dimensions[1], index / (dimensions[0] * dimensions[1])};
}

constexpr auto make_placements() {
    std::array<sdf::AtlasBrickPlacement, jobs> result{};
    for (uint32_t job = 0; job < jobs; ++job) {
        const Index cell = xyz(job, grid);
        for (size_t axis = 0; axis < cell.size(); ++axis) {
            result[job].brick[axis] = first_brick[axis] + static_cast<int32_t>(cell[axis]);
        }
        result[job].slot = xyz((37 * job + 17) % jobs, slots);
    }
    return result;
}

constexpr auto placements = make_placements();

constexpr auto make_probes() {
    std::array<sdf::AtlasSample, 32> result{};
    constexpr uint32_t slice = grid[0] * grid[1];
    for (uint32_t i = 0; i < result.size(); ++i) {
        result[i] = {{3.25f, 3.5f, i < result.size() / 2 ? 3.75f : 2.75f}, slice + (53 * i + 41) % slice};
    }
    return result;
}

constexpr auto probes = make_probes();

Point world_point(uint32_t job, Index local) {
    Point result{};
    for (size_t a = 0; a < result.size(); ++a) {
        result[a] = placements[job].brick[a] * static_cast<int32_t>(pitch) + static_cast<int32_t>(local[a]);
    }
    return result;
}

size_t physical_offset(uint32_t job, Index local) {
    for (size_t a = 0; a < local.size(); ++a) local[a] += placements[job].slot[a] * side;
    return (static_cast<size_t>(local[2]) * extent[1] + local[1]) * extent[0] + local[0];
}

double decode(int16_t code) {
    return std::max(-1.0, static_cast<double>(code) / 32767.0) * band;
}

template<size_t N>
double envelope(std::array<double, N> delta) {
    double square = 0;
    for (double x : delta) {
        const double outside = std::max(0.0, x);
        square += outside * outside;
    }
    return std::sqrt(square) + std::min(0.0, *std::max_element(delta.begin(), delta.end()));
}

double primitive(const OracleEdit& edit, const Point& p) {
    const double x = p[0] - edit.center[0], y = p[1] - edit.center[1], z = p[2] - edit.center[2];
    switch (edit.shape) {
    case OracleShape::Box:
        return envelope(std::array{std::abs(x) - edit.size[0], std::abs(y) - edit.size[1], std::abs(z) - edit.size[2]});
    case OracleShape::Sphere:
        return std::sqrt(x * x + y * y + z * z) - edit.size[0];
    case OracleShape::CylinderZ:
        return envelope(std::array{std::sqrt(x * x + y * y) - edit.size[0], std::abs(z) - edit.size[1]});
    }
    throw std::runtime_error("Unsupported shape in the S2 certificate");
}

double apply(double field, const OracleEdit& edit, const Point& point) {
    const double operand = primitive(edit, point);
    return edit.op == OracleOp::Union ? std::min(field, operand) : std::max(field, -operand);
}

double full_field(std::span<const OracleEdit> oracle, const Point& p) {
    double field = infinity;
    for (const auto& edit : oracle) field = apply(field, edit, p);
    return field;
}

double clip(double field) { return std::clamp(field, -static_cast<double>(band), static_cast<double>(band)); }

double verify_domain(std::span<const OracleEdit> oracle) {
    double min_margin = infinity;
    for (const auto& edit : oracle) {
        const double r = edit.size[0];
        Point half{};
        switch (edit.shape) {
        case OracleShape::Box: half = {r, edit.size[1], edit.size[2]}; break;
        case OracleShape::Sphere: half = {r, r, r}; break;
        case OracleShape::CylinderZ: half = {r, r, edit.size[1]}; break;
        default: throw std::runtime_error("Unsupported shape in the S2 domain");
        }
        double radius_squared = 0;
        for (size_t a = 0; a < half.size(); ++a) {
            const double c = edit.center[a];
            const double far = std::max(std::abs(lower[a] - c), std::abs(upper[a] - c));
            radius_squared += far * far;
            if (!(half[a] > 0 && half[a] <= 128)) throw std::runtime_error("S2 extent exceeds the certificate domain");
            if (edit.op == OracleOp::Union) {
                min_margin = std::min({min_margin, c - half[a] - lower[a], upper[a] - c - half[a]});
            }
        }
        if (!(radius_squared < 256.0 * 256.0)) throw std::runtime_error("S2 offsets exceed the certificate domain");
    }
    if (!(min_margin >= 1)) throw std::runtime_error("S2 union reaches the atlas boundary");
    return min_margin;
}

void verify_native_source(std::span<const OracleEdit> oracle, std::span<const sdf_engine::Edit> native) {
    if (oracle.size() != native.size()) throw std::runtime_error("Native scene changed the S2 edit count");
    using sdf_engine::PrimitiveType;
    constexpr float identity[3][4]{{1, 0, 0, 1}, {0, 1, 0, 0}, {0, 0, 1, 0}};
    constexpr float cylinder[3][4]{{1, 0, 0, 1}, {0, 0, 1, 0}, {0, -1, 0, 0}};
    for (size_t i = 0; i < oracle.size(); ++i) {
        const auto& source = oracle[i];
        const auto& edit = native[i];
        const auto interval_input = [](float value) {
            return std::isfinite(value) && (value == 0 ||
                (std::abs(value) >= 0x1p-16f && std::abs(value) <= 256));
        };
        for (float value : source.center)
            if (!interval_input(value)) throw std::runtime_error("S2 interval center outside exact double-sum domain");
        for (float value : edit.params)
            if (!interval_input(value)) throw std::runtime_error("S2 interval parameter outside exact double-sum domain");
        if (source.op != OracleOp::Union && source.op != OracleOp::Difference) {
            throw std::runtime_error("Unsupported operation in the S2 certificate");
        }
        const auto op = source.op == OracleOp::Union ? sdf_engine::Operation::Union : sdf_engine::Operation::Difference;
        bool shape_matches = false;
        switch (source.shape) {
        case OracleShape::Box:
            shape_matches = edit.type == PrimitiveType::Box && edit.params[0] == 2 * source.size[0] &&
                            edit.params[1] == 2 * source.size[1] && edit.params[2] == 2 * source.size[2];
            break;
        case OracleShape::Sphere:
            shape_matches = edit.type == PrimitiveType::Bicapsule && edit.params[0] == source.size[0] &&
                            edit.params[1] == source.size[0] && edit.params[2] == 0;
            break;
        case OracleShape::CylinderZ:
            shape_matches = edit.type == PrimitiveType::Cylinder && edit.params[0] == source.size[0] &&
                            edit.params[1] == 2 * source.size[1];
            break;
        }
        const auto& matrix = source.shape == OracleShape::CylinderZ ? cylinder : identity;
        bool transform_matches = edit.transform.uniform_scale == 1;
        for (size_t axis = 0; axis < 3; ++axis) {
            transform_matches &= edit.transform.position[axis] == source.center[axis] &&
                                 std::equal(matrix[axis], matrix[axis] + 4, edit.transform.to_local[axis]);
        }
        // Оценки ошибок и геометрического отсева действуют только для этих точных форм и жёстких операций.
        if (!shape_matches || !transform_matches || edit.op != op ||
            edit.blend != sdf_engine::BlendMode::None || edit.blend_radius_k != 0) {
            std::fprintf(stderr, "Native S2 certificate mismatch edit=%zu\n", i);
            throw std::runtime_error("Native edit falls outside the exact S2 certificate mapping");
        }
    }
}

using Selection = std::vector<std::vector<uint32_t>>;

Selection read_selection(const sdf::PackedAtlasBake& packed) {
    const auto& c = packed.constants;
    if (c.edit_count != edit_count || c.job_count != jobs || c.sample_count != probes.size() ||
        c.spacing != spacing || c.band != band || c.evaluation_band != band ||
        c.job_offset + jobs * sizeof(sdf::AtlasBakeJob) > packed.bytes.size()) {
        throw std::runtime_error("Invalid packed S2 certificate layout");
    }
    Selection selected(jobs);
    size_t offset = edit_count * sizeof(sdf_engine::Edit);
    for (uint32_t i = 0; i < jobs; ++i) {
        sdf::AtlasBakeJob entry{};
        std::memcpy(&entry, packed.bytes.data() + c.job_offset + i * sizeof(entry), sizeof(entry));
        for (size_t a = 0; a < extent.size(); ++a) {
            if (entry.lattice_base[a] != world_point(i, {})[a] || entry.atlas_base[a] != placements[i].slot[a] * side) {
                throw std::runtime_error("Invalid packed world or atlas coordinates");
            }
        }
        const size_t bytes = entry.program_count * sizeof(sdf::BrickInstruction);
        if (entry.program_count > 16 || entry.program_offset != offset || offset + bytes > c.job_offset) {
            throw std::runtime_error("Invalid packed S2 program bounds");
        }
        selected[i].reserve(entry.program_count);
        for (uint32_t k = 0; k < entry.program_count; ++k) {
            sdf::BrickInstruction instruction{};
            std::memcpy(&instruction, packed.bytes.data() + offset, sizeof(instruction));
            offset += sizeof(instruction);
            if (instruction.kind != sdf::BrickInstructionKind::Edit || instruction.edit_index >= edit_count ||
                (!selected[i].empty() && selected[i].back() >= instruction.edit_index)) {
                throw std::runtime_error("S2 selection must preserve order of distinct native edits");
            }
            selected[i].push_back(instruction.edit_index);
        }
    }
    if (offset != c.job_offset) throw std::runtime_error("Unexpected bytes between packed S2 programs and jobs");
    return selected;
}

double trilinear(std::span<const int16_t> atlas, uint32_t job, const Point& local) {
    Index cell{};
    Point fraction{};
    for (size_t a = 0; a < local.size(); ++a) {
        cell[a] = std::min(pitch - 1, static_cast<uint32_t>(local[a]));
        fraction[a] = local[a] - cell[a];
    }
    double sample = 0;
    for (uint32_t corner = 0; corner < 8; ++corner) {
        Index node = cell;
        double weight = 1;
        for (size_t a = 0; a < local.size(); ++a) {
            const uint32_t up = (corner >> a) & 1u;
            node[a] += up;
            weight *= up ? fraction[a] : 1 - fraction[a];
        }
        sample += weight * decode(atlas[physical_offset(job, node)]);
    }
    return sample;
}

uint32_t stratified(uint32_t i, uint32_t size, uint32_t samples, uint32_t& rng) {
    const uint32_t lo = static_cast<uint32_t>(static_cast<uint64_t>(i) * size / samples);
    const uint32_t hi = static_cast<uint32_t>(static_cast<uint64_t>(i + 1) * size / samples);
    rng = 1664525u * rng + 1013904223u;
    return lo + (rng >> 8) % (hi - lo);
}

struct Certificate {
    double node_error = 0, full_error = 0, sample_error = 0;
    float node_error_up = 0;
};

Certificate certify(const AtlasTextureResult& atlas, const Selection& selected, std::span<const OracleEdit> oracle) {
    if (atlas.texels.size() != texels || atlas.samples.size() != probes.size()) {
        throw std::runtime_error("Invalid preflight atlas readback size");
    }
    const auto node = [&](uint32_t job, Index local) {
        const int16_t code = atlas.texels[physical_offset(job, local)];
        if (code == std::numeric_limits<int16_t>::min()) throw std::runtime_error("Unwritten R16_SNORM texel");
        return decode(code);
    };
    Certificate result{};
    for (uint32_t job = 0; job < jobs; ++job) {
        for (uint32_t i = 0; i < volume; ++i) {
            const Index local = xyz(i, {side, side, side});
            const Point world = world_point(job, local);
            double field = infinity;
            // Для hard Union/Difference отсев за полосой сохраняет зажатое поле.
            for (const uint32_t edit : selected[job]) field = apply(field, oracle[edit], world);
            const double error = std::abs(node(job, local) - clip(field));
            if (!(error <= texel_tolerance)) {
                std::fprintf(stderr, "Preflight selected double mismatch job=%u local=%u,%u,%u error_mm=%.9g\n",
                             job, local[0], local[1], local[2], error);
                throw std::runtime_error("Preflight atlas failed selected double certification");
            }
            result.node_error = std::max(result.node_error, error);
        }
    }
    uint32_t rng = 0x932f51u;
    for (uint32_t i = 0; i < double_checks; ++i) {
        const uint32_t index = stratified(i, texels, double_checks, rng);
        const uint32_t job = index / volume;
        const Index local = xyz(index % volume, {side, side, side});
        const double error = std::abs(node(job, local) - clip(full_field(oracle, world_point(job, local))));
        if (!(error <= texel_tolerance)) throw std::runtime_error("Preflight atlas differs from full double S2 field");
        result.full_error = std::max(result.full_error, error);
    }
    for (size_t i = 0; i < probes.size(); ++i) {
        const auto& p = probes[i];
        const double expected = trilinear(atlas.texels, p.job_index, {p.local[0], p.local[1], p.local[2]});
        const double error = std::abs(atlas.samples[i] - expected);
        if (!(error <= preflight_probe_tolerance)) throw std::runtime_error("Preflight atlas hardware filter mismatch");
        result.sample_error = std::max(result.sample_error, error);
    }
    result.node_error_up = std::nextafter(static_cast<float>(result.node_error + double_guard),
                                         std::numeric_limits<float>::infinity());
    return result;
}

struct Frame {
    uint32_t width, height;
    uint32_t pixels() const { return width * height; }
    float pixel_mm() const { return frame_width / static_cast<float>(width); }
    float epsilon() const { return std::min(1e-4f, 0.002f * pixel_mm()); }
    float normal_step() const { return std::max(0.01f, 0.25f * pixel_mm()); }
};

Point pixel_ray(const Frame& frame, uint32_t ray) {
    const float x = (static_cast<float>(ray % frame.width) + 0.5f - 0.5f * static_cast<float>(frame.width)) *
                    frame.pixel_mm();
    const float y = (static_cast<float>(ray / frame.width) + 0.5f - 0.5f * static_cast<float>(frame.height)) *
                    -frame.pixel_mm();
    return {x, y, 0};
}

struct ReferenceRay {
    uint32_t index;
    Point xy;
    double z;
};

std::array<uint32_t, 9> cutout_pixels(const Frame& frame, const OracleEdit& edit) {
    const auto column = [&](double x) { return x / frame.pixel_mm() + 0.5 * (frame.width - 1); };
    const auto row = [&](double y) { return 0.5 * (frame.height - 1) - y / frame.pixel_mm(); };
    const auto bounded = [](double i, uint32_t size) {
        return static_cast<uint32_t>(std::clamp(i, 0.0, static_cast<double>(size - 1)));
    };
    const double cx = edit.center[0], cy = edit.center[1];
    const uint32_t ix = bounded(std::floor(column(cx) + 0.5), frame.width);
    const uint32_t iy = bounded(std::floor(row(cy) + 0.5), frame.height);
    const uint32_t center = iy * frame.width + ix;
    const Point pixel = pixel_ray(frame, center);
    double hx = edit.size[0], hy = edit.size[1];
    if (edit.shape == OracleShape::CylinderZ) {
        const double radius = edit.size[0];
        const auto tangent = [radius](double offset) {
            // Если даже ближайшая строка проходит мимо отверстия, берём предел его XY-проекции.
            return std::abs(offset) <= radius ? std::sqrt(radius * radius - offset * offset) : radius;
        };
        hx = tangent(pixel[1] - cy);
        hy = tangent(pixel[0] - cx);
    }
    std::array<uint32_t, 9> indices{};
    indices[0] = center;
    size_t next = 1;
    // Берём соседние центры пикселей по обе стороны от силуэта на реальной строке или колонке.
    for (double x : {cx - hx, cx + hx}) {
        indices[next++] = iy * frame.width + bounded(std::floor(column(x)), frame.width);
        indices[next++] = iy * frame.width + bounded(std::ceil(column(x)), frame.width);
    }
    for (double y : {cy - hy, cy + hy}) {
        indices[next++] = bounded(std::floor(row(y)), frame.height) * frame.width + ix;
        indices[next++] = bounded(std::ceil(row(y)), frame.height) * frame.width + ix;
    }
    return indices;
}

struct IntervalRays {
    std::vector<ReferenceRay> rays;
    uint32_t stratified_count = 0, targeted_count = 0, full_frame_count = 0;
};

IntervalRays interval_rays(const Frame& frame, std::span<const OracleEdit> oracle) {
    IntervalRays result;
    const auto append = [&](uint32_t index) {
        const Point xy = pixel_ray(frame, index);
        const double z = oracle_reference_depth(oracle, xy[0], xy[1]);
        if (z != infinity && !(z >= lower[2] && z <= upper[2])) {
            throw std::runtime_error("Independent interval oracle hit lies outside the certified S2 domain");
        }
        result.rays.push_back({index, xy, z});
    };
    if (frame.width == 64) {
        result.full_frame_count = frame.pixels();
        result.rays.reserve(result.full_frame_count);
        for (uint32_t i = 0; i < frame.pixels(); ++i) append(i);
        return result;
    }

    std::vector<uint8_t> added(frame.pixels());
    result.rays.reserve(frame_checks);
    uint32_t rng = 0x41e55127u;
    for (uint32_t i = 0; i < frame_checks; ++i) {
        const uint32_t index = stratified(i, frame.pixels(), frame_checks, rng);
        append(index);
        added[index] = 1;
    }
    result.stratified_count = frame_checks;
    for (const auto& edit : oracle) {
        if (edit.op != OracleOp::Difference || (edit.shape != OracleShape::Box && edit.shape != OracleShape::CylinderZ)) {
            continue;
        }
        for (uint32_t index : cutout_pixels(frame, edit)) {
            if (added[index]) continue;
            append(index);
            added[index] = 1;
            ++result.targeted_count;
        }
    }
    return result;
}

constexpr size_t z_planes = grid[2] * pitch + 1;

std::array<double, z_planes> cached_nodes(std::span<const int16_t> atlas, Point point) {
    std::array<double, z_planes> values{};
    if (point[0] < lower[0] || point[0] > upper[0] || point[1] < lower[1] || point[1] > upper[1]) {
        values.fill(band);
        return values;
    }
    for (size_t k = 0; k < values.size(); ++k) {
        point[2] = lower[2] + static_cast<double>(k);
        Index brick{};
        Point local{};
        for (size_t a = 0; a < brick.size(); ++a) {
            const double coordinate = point[a] - lower[a];
            brick[a] = std::min(grid[a] - 1, static_cast<uint32_t>(coordinate / pitch));
            local[a] = coordinate - brick[a] * pitch;
        }
        const uint32_t job = (brick[2] * grid[1] + brick[1]) * grid[0] + brick[0];
        values[k] = trilinear(atlas, job, local);
    }
    return values;
}

double first_root(const std::array<double, z_planes>& values, double shift) {
    double previous = values[0] + shift;
    if (previous <= 0) return lower[2];
    for (size_t k = 1; k < values.size(); ++k) {
        const double current = values[k] + shift;
        if (current <= 0) return lower[2] + static_cast<double>(k - 1) + previous / (previous - current);
        previous = current;
    }
    return infinity;
}

struct Errors {
    size_t count = 0;
    double p99 = 0, maximum = 0;
};

Errors summarized(std::vector<double>& errors) {
    if (errors.empty()) return {};
    const size_t rank = (99 * errors.size() + 99) / 100;
    const auto percentile = errors.begin() + static_cast<ptrdiff_t>(rank - 1);
    std::nth_element(errors.begin(), percentile, errors.end());
    return {errors.size(), *percentile, *std::max_element(errors.begin(), errors.end())};
}

struct Classification {
    uint32_t reference_hits = 0, observed_hits = 0;
    uint32_t matched_hits = 0, matched_misses = 0, missed = 0, false_hits = 0;

    bool agrees() const { return missed == 0 && false_hits == 0; }

    void add(bool expected, bool actual) {
        reference_hits += expected;
        observed_hits += actual;
        matched_hits += expected && actual;
        matched_misses += !expected && !actual;
        missed += expected && !actual;
        false_hits += !expected && actual;
    }
};

struct GeometryStats {
    Classification classifications;
    Errors depth, residual;
    uint32_t epsilon_only_hits = 0;
};

GeometryStats compare_oracle(Mode mode, std::span<const float> depth, std::span<const ReferenceRay> rays,
                             std::span<const OracleEdit> oracle, double residual_limit) {
    GeometryStats stats{};
    std::vector<double> depth_errors, residuals;
    depth_errors.reserve(rays.size());
    residuals.reserve(rays.size());
    for (const auto& ray : rays) {
        const double z = depth[ray.index];
        const bool hit = std::isfinite(z), reference_hit = std::isfinite(ray.z);
        stats.classifications.add(reference_hit, hit);
        if (!hit) {
            if (mode != Mode::Cache && reference_hit && stats.classifications.missed == 1) {
                std::fprintf(stderr, "Strict interval miss mode=%s ray=%u world=%.9g,%.9g,%.9g\n",
                             name(mode), ray.index, ray.xy[0], ray.xy[1], ray.z);
            }
            continue;
        }
        if (reference_hit) depth_errors.push_back(std::abs(z - ray.z));
        const double residual = std::abs(full_field(oracle, {ray.xy[0], ray.xy[1], z}));
        if (!std::isfinite(residual) || (mode != Mode::Cache && residual > residual_limit)) {
            std::fprintf(stderr, "Frame residual mismatch mode=%s ray=%u world=%.9g,%.9g,%.9g residual_mm=%.9g\n",
                         name(mode), ray.index, ray.xy[0], ray.xy[1], z, residual);
            throw std::runtime_error("Frame hit violates the independent mathematical field check");
        }
        // Строгий interval miss остаётся ложным попаданием даже в пределах epsilon-поверхности.
        stats.epsilon_only_hits += mode != Mode::Cache && !reference_hit;
        residuals.push_back(residual);
    }
    stats.depth = summarized(depth_errors);
    stats.residual = summarized(residuals);
    return stats;
}

struct CacheStats {
    Classification classifications;
    Errors depth;
    uint32_t checks = 0, ambiguous = 0, manual_ambiguous = 0;
};

bool root_within(double root, double earliest, double latest) {
    constexpr double z_rounding = 8.0 * std::numeric_limits<float>::epsilon() * 32;
    if (!std::isfinite(root)) return !std::isfinite(latest);
    return root + z_rounding >= earliest && root - z_rounding <= latest;
}

CacheStats compare_cache(const Frame& frame, std::span<const float> diagnostic,
                         std::span<const int16_t> atlas, std::span<const ReferenceRay> rays) {
    CacheStats stats{};
    std::vector<double> depth_errors;
    const size_t pixels = frame.pixels();
    const bool whole_frame = frame.width == 64;
    stats.checks = whole_frame ? frame.pixels() : static_cast<uint32_t>(rays.size());
    depth_errors.reserve(stats.checks);
    for (uint32_t i = 0; i < stats.checks; ++i) {
        const uint32_t index = whole_frame ? i : rays[i].index;
        const auto samples = cached_nodes(atlas, pixel_ray(frame, index));
        const double root = first_root(samples, 0);
        const double manual = diagnostic[pixels + index];
        const double manual_earliest = first_root(samples, -manual_arithmetic_guard);
        const double manual_latest = first_root(samples, manual_arithmetic_guard);
        stats.manual_ambiguous += std::isfinite(manual_earliest) && !std::isfinite(manual_latest);
        if (!root_within(manual, manual_earliest, manual_latest)) {
            std::fprintf(stderr, "Manual cache root mismatch ray=%u observed=%.9g cpu=%.9g bounds=%.9g,%.9g\n",
                         index, manual, root, manual_earliest, manual_latest);
            throw std::runtime_error("Manual GPU cache ray falls outside the independent decoded-node reference");
        }

        // Для каждого луча диапазон hardware−manual измерен на всех 29 узлах Z. Его границы
        // вместе с оценкой ручной арифметики ограничивают линейное поле между узлами.
        const double min_bias = diagnostic[2 * pixels + index], max_bias = diagnostic[3 * pixels + index];
        const double earliest = first_root(samples, min_bias - manual_arithmetic_guard);
        const double latest = first_root(samples, max_bias + manual_arithmetic_guard);
        const double observed = diagnostic[index];
        const bool hit = std::isfinite(observed), nominal = std::isfinite(root);
        const bool possible = std::isfinite(earliest), required = std::isfinite(latest);
        stats.ambiguous += possible && !required;
        stats.classifications.add(nominal, hit);
        if (!root_within(observed, earliest, latest)) {
            std::fprintf(stderr, "Cache root mismatch ray=%u observed=%.9g cpu=%.9g bounds=%.9g,%.9g bias=%.9g,%.9g\n",
                         index, observed, root, earliest, latest, min_bias, max_bias);
            throw std::runtime_error("Cache ray falls outside the independent GPU-code reference");
        }
        if (hit && nominal) depth_errors.push_back(std::abs(observed - root));
    }
    stats.depth = summarized(depth_errors);
    return stats;
}

uint32_t check_frame(std::span<const float> values, const Frame& frame, Mode mode) {
    const size_t pixels = frame.pixels();
    if (values.size() != 4 * pixels) throw std::runtime_error("Frame readback does not contain four complete planes");
    uint32_t hits = 0;
    for (size_t i = 0; i < pixels; ++i) {
        const float z = values[i];
        if (z != std::numeric_limits<float>::infinity() && !(z >= lower[2] && z <= upper[2])) {
            std::fprintf(stderr, "Invalid or unfinished depth mode=%s ray=%zu depth=%.9g bits=%08x\n",
                         name(mode), i, z, std::bit_cast<uint32_t>(z));
            throw std::runtime_error("Frame contains unfinished or invalid depths");
        }
        hits += std::isfinite(z);
    }
    for (size_t i = pixels; i < values.size(); ++i) {
        if (!(values[i] >= 0 && values[i] <= 1)) {
            std::fprintf(stderr, "Invalid RGB mode=%s ray=%zu plane=%zu value=%.9g\n",
                         name(mode), i % pixels, i / pixels, values[i]);
            throw std::runtime_error("Frame contains unwritten or invalid RGB values");
        }
    }
    return hits;
}

struct Timing { double sample_ms = 0, bake_ms = 0; };

struct CacheFilterDiagnostic {
    Timing timing;
    double max_abs_bias = 0;
};

CacheFilterDiagnostic check_cache_filter(const AtlasTextureResult& readback, std::span<const float> depth) {
    const size_t pixels = depth.size();
    if (readback.samples.size() != 4 * pixels ||
        std::memcmp(readback.samples.data(), depth.data(), depth.size_bytes()) != 0) {
        throw std::runtime_error("Cache filter diagnostic changed the frame depth codes");
    }
    CacheFilterDiagnostic result{{readback.sample_gpu_ms, readback.bake_gpu_ms}, 0};
    for (size_t i = 0; i < pixels; ++i) {
        const double root = readback.samples[pixels + i];
        const double min_bias = readback.samples[2 * pixels + i], max_bias = readback.samples[3 * pixels + i];
        if ((root != infinity && !(root >= lower[2] && root <= upper[2])) ||
            !(min_bias >= -2.0 * band && min_bias <= max_bias && max_bias <= 2.0 * band)) {
            std::fprintf(stderr, "Invalid cache filter diagnostic ray=%zu manual=%.9g bias=%.9g,%.9g\n",
                         i, root, min_bias, max_bias);
            throw std::runtime_error("Invalid manual root or hardware bias in cache diagnostic");
        }
        result.max_abs_bias = std::max({result.max_abs_bias, std::abs(min_bias), std::abs(max_bias)});
    }
    return result;
}

struct CounterStats {
    uint64_t sum = 0;
    uint32_t maximum = 0;

    void add(uint32_t value) {
        sum += value;
        maximum = std::max(maximum, value);
    }
};

struct Traversal {
    Timing timing;
    CounterStats iterations, interval_queries, interval_jumps;
};

Traversal check_traversal(const AtlasTextureResult& readback, std::span<const float> depth, Mode mode) {
    const size_t pixels = depth.size();
    if (readback.samples.size() != 4 * pixels ||
        std::memcmp(readback.samples.data(), depth.data(), depth.size_bytes()) != 0) {
        throw std::runtime_error("Traversal diagnostic changed the frame depth codes");
    }
    Traversal result{{readback.sample_gpu_ms, readback.bake_gpu_ms}, {}, {}, {}};
    for (size_t i = 0; i < pixels; ++i) {
        const auto count = [&](size_t plane) {
            const float value = readback.samples[plane * pixels + i];
            if (!(value >= 0 && value <= max_steps * 7 && value == std::floor(value))) {
                std::fprintf(stderr, "Invalid traversal counter mode=%s ray=%zu plane=%zu value=%.9g\n",
                             name(mode), i, plane, value);
                throw std::runtime_error("Invalid diagnostic traversal counter");
            }
            return static_cast<uint32_t>(value);
        };
        const uint32_t iterations = count(1), queries = count(2), jumps = count(3);
        if (jumps > queries) throw std::runtime_error("Traversal diagnostic made more jumps than interval queries");
        result.iterations.add(iterations);
        result.interval_queries.add(queries);
        result.interval_jumps.add(jumps);
    }
    return result;
}

struct ModeResult {
    Mode mode;
    std::array<Timing, repeats> timings{};
    std::vector<float> values;
    uint32_t hits = 0;
    GeometryStats oracle;
    CacheStats cache;
    CacheFilterDiagnostic cache_filter;
    Traversal traversal;
};

struct ModeComparison {
    uint32_t hybrid_only = 0, exact_only = 0, both_miss = 0;
    Errors paired_depth;
};

ModeComparison compare_modes(std::span<const float> hybrid, std::span<const float> exact) {
    ModeComparison result{};
    std::vector<double> errors;
    errors.reserve(hybrid.size());
    for (size_t i = 0; i < hybrid.size(); ++i) {
        const bool b = std::isfinite(hybrid[i]), c = std::isfinite(exact[i]);
        result.hybrid_only += b && !c;
        result.exact_only += !b && c;
        result.both_miss += !b && !c;
        if (b && c) errors.push_back(std::abs(static_cast<double>(hybrid[i]) - exact[i]));
    }
    result.paired_depth = summarized(errors);
    return result;
}

void print_classification(const char* tag, Mode mode, const Classification& data) {
    std::printf("P011_FRAME_CLASS mode=%s reference=%s reference_hits=%u observed_hits=%u matched_hits=%u "
                "matched_misses=%u missed=%u false_hits=%u strict_agreement=%s\n", name(mode), tag, data.reference_hits,
                data.observed_hits, data.matched_hits, data.matched_misses, data.missed, data.false_hits,
                data.agrees() ? "yes" : "no");
}

void print_errors(const char* mode, const char* reference, const Errors& errors) {
    std::printf("P011_FRAME_ERROR mode=%s reference=%s count=%zu", mode, reference, errors.count);
    if (errors.count != 0) std::printf(" p99_mm=%.9g max_mm=%.9g", errors.p99, errors.maximum);
    std::putchar('\n');
}

std::array<double, 3> measured_times(const ModeResult& result, double Timing::*field) {
    std::array<double, repeats - 1> values{};
    for (size_t i = 0; i < values.size(); ++i) values[i] = result.timings[i + 1].*field;
    std::sort(values.begin(), values.end());
    return {values.front(), values[values.size() / 2], values.back()};
}

void print_mode(const ModeResult& result, const Frame& frame, double residual_limit) {
    const auto sample = measured_times(result, &Timing::sample_ms);
    const auto bake = measured_times(result, &Timing::bake_ms);
    std::printf("P011_FRAME_SUMMARY mode=%s measured=%zu hits=%u misses=%u repeats_identical=yes "
                "sample_min_ms=%.9g sample_median_ms=%.9g sample_max_ms=%.9g "
                "bake_min_ms=%.9g bake_median_ms=%.9g bake_max_ms=%.9g\n", name(result.mode), repeats - 1,
                result.hits, frame.pixels() - result.hits, sample[0], sample[1], sample[2], bake[0], bake[1], bake[2]);
    print_classification("interval", result.mode, result.oracle.classifications);
    print_errors(name(result.mode), "interval_depth", result.oracle.depth);
    print_errors(name(result.mode), "full_double_residual", result.oracle.residual);
    if (result.mode == Mode::Cache) {
        print_classification("cpu_cache", result.mode, result.cache.classifications);
        print_errors(name(result.mode), "cpu_cache_depth", result.cache.depth);
        const auto& d = result.cache_filter;
        std::printf("P011_FRAME_CACHE_DIAGNOSTIC rays=%u checks=%u filter_ambiguous=%u manual_ambiguous=%u "
                    "sample_gpu_ms=%.9g bake_gpu_ms=%.9g max_abs_bias_mm=%.9g manual_arithmetic_guard_mm=%.9g\n",
                    frame.pixels(), result.cache.checks, result.cache.ambiguous, result.cache.manual_ambiguous,
                    d.timing.sample_ms, d.timing.bake_ms, d.max_abs_bias, manual_arithmetic_guard);
    } else {
        std::printf("P011_FRAME_EPSILON mode=%s strict_miss_epsilon_hits=%u residual_bound_mm=%.9g\n", name(result.mode),
                    result.oracle.epsilon_only_hits, residual_limit);
    }
}

ModeResult render_mode(BenchGpuBudget& budget, const Options& options, const Frame& frame, Mode mode,
                       const sdf::PackedAtlasBake& packed, std::span<const int16_t> certified,
                       const Certificate& certificate, std::span<const ReferenceRay> rays,
                       std::span<const OracleEdit> oracle) {
    const uint32_t pixels = frame.pixels();
    OracleFrameConstants constants{packed.constants, frame.width, frame.height, static_cast<uint32_t>(mode), 0,
                                  frame.epsilon(), frame.normal_step(), max_steps, certificate.node_error_up,
                                  exact_error, advance_error, {0, 0}};
    constants.atlas.sample_count = 4 * pixels;
    constexpr uint32_t first_lane = offsetof(OracleFrameConstants, first_ray) / sizeof(uint32_t);
    const AtlasSampleDispatch dispatch{pixels, options.batch_groups, first_lane, true};
    const auto capture = [&](uint32_t shader_mode) {
        constants.mode = shader_mode;
        const auto root_words = std::bit_cast<std::array<uint32_t, 20>>(constants);
        auto readback = atlas_texture_readback(budget, s4_atlas_bake_bytecode, oracle_frame_bytecode,
                                               packed.bytes, root_words, extent, jobs,
                                               constants.atlas.sample_count, &dispatch);
        if (readback.texels.size() != certified.size() ||
            !std::equal(readback.texels.begin(), readback.texels.end(), certified.begin())) {
            throw std::runtime_error("Frame BAKE differs bitwise from the preflight certificate");
        }
        if (!std::isfinite(readback.sample_gpu_ms) || readback.sample_gpu_ms < 0 ||
            !std::isfinite(readback.bake_gpu_ms) || readback.bake_gpu_ms < 0) {
            throw std::runtime_error("Invalid frame or BAKE dispatch timestamp");
        }
        return readback;
    };

    std::printf("P011_FRAME_BEGIN mode=%s\n", name(mode));
    std::fflush(stdout);
    ModeResult result{};
    result.mode = mode;
    for (size_t repeat = 0; repeat < result.timings.size(); ++repeat) {
        auto readback = capture(static_cast<uint32_t>(mode));
        if (repeat == 0) {
            result.hits = check_frame(readback.samples, frame, mode);
            result.values = std::move(readback.samples);
        } else if (readback.samples.size() != result.values.size() ||
                   std::memcmp(readback.samples.data(), result.values.data(), result.values.size() * sizeof(float)) != 0) {
            throw std::runtime_error("Frame changed between repeats of the same mode");
        }
        result.timings[repeat] = {readback.sample_gpu_ms, readback.bake_gpu_ms};
        std::printf("P011_FRAME_REPEAT mode=%s repeat=%zu phase=%s sample_gpu_ms=%.9g bake_gpu_ms=%.9g\n",
                    name(mode), repeat, repeat == 0 ? "warmup" : "measured",
                    readback.sample_gpu_ms, readback.bake_gpu_ms);
        std::fflush(stdout);
    }
    const double residual_limit = 2.0 * exact_error + advance_error + frame.epsilon() + double_guard;
    const auto depth = std::span<const float>(result.values).first(pixels);
    result.oracle = compare_oracle(mode, depth, rays, oracle, residual_limit);
    if (mode == Mode::Cache) {
        // Режим 5 повторяет глубину A и измеряет отклонение аппаратной интерполяции от Load.
        const auto diagnostic = capture(5);
        result.cache_filter = check_cache_filter(diagnostic, depth);
        result.cache = compare_cache(frame, diagnostic.samples, certified, rays);
    }
    print_mode(result, frame, residual_limit);
    if (mode != Mode::Cache && (result.oracle.classifications.missed != 0 ||
        result.oracle.classifications.false_hits != 0 || result.oracle.depth.maximum > 1.1e-5)) {
        throw std::runtime_error("Frame violates strict S2 first-hit classification or depth bound");
    }
    if (mode != Mode::Cache) {
        // Режимы шейдера 3/4 сохраняют глубину и выводят целые счётчики вместо RGB.
        const uint32_t shader_mode = mode == Mode::Hybrid ? 3 : 4;
        result.traversal = check_traversal(capture(shader_mode), depth, mode);
        const auto& t = result.traversal;
        std::printf("P011_FRAME_TRAVERSAL mode=%s rays=%u diagnostic_sample_gpu_ms=%.9g diagnostic_bake_gpu_ms=%.9g "
                    "iterations_sum=%llu iterations_max=%u interval_queries_sum=%llu interval_queries_max=%u "
                    "interval_jumps_sum=%llu interval_jumps_max=%u\n",
                    name(mode), pixels, t.timing.sample_ms, t.timing.bake_ms,
                    static_cast<unsigned long long>(t.iterations.sum), t.iterations.maximum,
                    static_cast<unsigned long long>(t.interval_queries.sum), t.interval_queries.maximum,
                    static_cast<unsigned long long>(t.interval_jumps.sum), t.interval_jumps.maximum);
        std::fflush(stdout);
    }
    if (options.dump.empty()) {
        if (options.mode == Mode::All && mode != Mode::Cache) {
            std::vector<float> kept_depth(depth.begin(), depth.end());
            result.values = std::move(kept_depth);
        } else {
            result.values = std::vector<float>{};
        }
    }
    return result;
}

void write_errors(std::ostream& out, const Errors& errors) {
    out << "{\"count\":" << errors.count << ",\"p99_mm\":";
    if (errors.count) out << errors.p99 << ",\"max_mm\":" << errors.maximum;
    else out << "null,\"max_mm\":null";
    out << '}';
}

void write_counts(std::ostream& out, const Classification& c) {
    out << "{\"reference_hits\":" << c.reference_hits << ",\"observed_hits\":" << c.observed_hits
        << ",\"matched_hits\":" << c.matched_hits << ",\"matched_misses\":" << c.matched_misses
        << ",\"missed\":" << c.missed << ",\"false_hits\":" << c.false_hits
        << ",\"strict_agreement\":" << (c.agrees() ? "true" : "false") << '}';
}

void write_counter(std::ostream& out, const CounterStats& data) {
    out << "{\"sum\":" << data.sum << ",\"max\":" << data.maximum << '}';
}

void write_mode(std::ostream& json, const ModeResult& result, const Frame& frame) {
    json << "{\"mode\":\"" << name(result.mode) << "\",\"file\":\"" << name(result.mode) << ".f32\",\"hits\":"
         << result.hits << ",\"misses\":" << frame.pixels() - result.hits << ",\"repeats\":[";
    for (size_t repeat = 0; repeat < result.timings.size(); ++repeat) {
        if (repeat != 0) json << ',';
        json << "{\"phase\":\"" << (repeat == 0 ? "warmup" : "measured") << "\",\"sample_gpu_ms\":"
             << result.timings[repeat].sample_ms << ",\"bake_gpu_ms\":" << result.timings[repeat].bake_ms << '}';
    }
    json << "],\"interval\":";
    write_counts(json, result.oracle.classifications);
    json << ",\"interval_depth_error\":";
    write_errors(json, result.oracle.depth);
    json << ",\"full_double_residual\":";
    write_errors(json, result.oracle.residual);
    if (result.mode == Mode::Cache) {
        const auto& d = result.cache_filter;
        json << ",\"cache_checks\":" << result.cache.checks << ",\"filter_ambiguous\":" << result.cache.ambiguous
             << ",\"manual_ambiguous\":" << result.cache.manual_ambiguous << ",\"cpu_cache\":";
        write_counts(json, result.cache.classifications);
        json << ",\"cpu_cache_depth_error\":";
        write_errors(json, result.cache.depth);
        json << ",\"cache_filter_diagnostic\":{\"sample_gpu_ms\":" << d.timing.sample_ms
             << ",\"bake_gpu_ms\":" << d.timing.bake_ms << ",\"max_abs_bias_mm\":" << d.max_abs_bias
             << ",\"manual_arithmetic_guard_mm\":" << manual_arithmetic_guard << '}';
    } else {
        const auto& t = result.traversal;
        json << ",\"strict_miss_epsilon_hits\":" << result.oracle.epsilon_only_hits
             << ",\"traversal\":{\"diagnostic_sample_gpu_ms\":" << t.timing.sample_ms
             << ",\"diagnostic_bake_gpu_ms\":" << t.timing.bake_ms << ",\"iterations\":";
        write_counter(json, t.iterations);
        json << ",\"interval_queries\":";
        write_counter(json, t.interval_queries);
        json << ",\"interval_jumps\":";
        write_counter(json, t.interval_jumps);
        json << '}';
    }
    json << '}';
}

void dump_frames(const Options& options, const Frame& frame, std::span<const ModeResult> results,
                 const ModeComparison& comparison, const Certificate& cert, double pack_ms, double certify_ms,
                 double reference_ms, double preflight_bake_ms, size_t selected_total, const IntervalRays& reference) {
    std::filesystem::create_directories(options.dump);
    for (const auto& result : results) {
        std::ofstream file;
        file.exceptions(std::ios::failbit | std::ios::badbit);
        file.open(options.dump / (std::string(name(result.mode)) + ".f32"), std::ios::binary);
        static_assert(std::endian::native == std::endian::little && sizeof(float) == 4);
        const auto values = std::span(result.values);
        file.write(reinterpret_cast<const char*>(values.data()), static_cast<std::streamsize>(values.size_bytes()));
        file.close();
    }

    std::ofstream json;
    json.exceptions(std::ios::failbit | std::ios::badbit);
    json.imbue(std::locale::classic());
    json.open(options.dump / "frame.json");
    json << std::setprecision(std::numeric_limits<double>::max_digits10)
         << "{\n  \"format\":\"float32_le\",\"plane_order\":[\"depth\",\"R\",\"G\",\"B\"],\"pixel_order\":\"row_major\",\n"
         << "  \"width\":" << frame.width << ",\"height\":" << frame.height << ",\"batch_groups\":" << options.batch_groups
         << ",\n  \"scene\":\"oracle_s2_1000\",\"frame_width_mm\":" << frame_width << ",\"pixel_mm\":" << frame.pixel_mm()
         << ",\"ray_axis\":\"+Z\",\"ray_z_mm\":[" << lower[2] << ',' << upper[2] << "],\n"
         << "  \"atlas_spacing_mm\":" << spacing << ",\"band_mm\":" << band << ",\"jobs\":" << jobs
         << ",\"source_edits\":" << edit_count << ",\"selected_total\":" << selected_total << ",\n"
         << "  \"epsilon_mm\":" << frame.epsilon() << ",\"normal_step_mm\":" << frame.normal_step()
         << ",\"max_steps\":" << max_steps << ",\"exact_error_mm\":" << exact_error
         << ",\"advance_error_mm\":" << advance_error
         << ",\"residual_bound_mm\":" << 2.0 * exact_error + advance_error + frame.epsilon() + double_guard << ",\n"
         << "  \"pack_cpu_ms\":" << pack_ms << ",\"certify_cpu_ms\":" << certify_ms << ",\"reference_cpu_ms\":" << reference_ms
         << ",\"preflight_bake_gpu_ms\":" << preflight_bake_ms << ",\n"
         << "  \"certification\":{\"nodes\":" << texels << ",\"full_double_checks\":" << double_checks
         << ",\"hardware_probes\":" << probes.size() << ",\"node_error_mm\":" << cert.node_error
         << ",\"node_error_up_mm\":" << cert.node_error_up << ",\"full_error_mm\":" << cert.full_error
         << ",\"probe_error_mm\":" << cert.sample_error << ",\"probe_tolerance_mm\":" << preflight_probe_tolerance << "},\n"
         << "  \"interval_rays\":" << reference.rays.size() << ",\"interval_stratified\":" << reference.stratified_count
         << ",\"interval_targeted\":" << reference.targeted_count << ",\"interval_full_frame\":" << reference.full_frame_count
         << ",\n"
         << "  \"modes\":[\n";
    for (size_t i = 0; i < results.size(); ++i) {
        if (i != 0) json << ",\n";
        json << "    ";
        write_mode(json, results[i], frame);
    }
    json << "\n  ]";
    if (options.mode == Mode::All) {
        json << ",\n  \"hybrid_vs_exact\":{\"hybrid_only\":" << comparison.hybrid_only
             << ",\"exact_only\":" << comparison.exact_only << ",\"both_miss\":" << comparison.both_miss
             << ",\"paired_depth_error\":";
        write_errors(json, comparison.paired_depth);
        json << '}';
    }
    json << "\n}\n";
    json.close();
}

double milliseconds_since(Clock::time_point t) {
    return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
}

int run(BenchGpuBudget& budget, const Options& options) {
    const Frame frame{options.width, options.width / 16 * 9};
    // Чётный кадр задаёт ненулевой XY минимум в половину пикселя; проверяем
    // домен double-классификатора до GPU, а шейдер проверит фактический float.
    if (!(frame.pixel_mm() * 0.5f >= 0x1p-16f && frame_width <= 256))
        throw std::runtime_error("S2 pixel coordinates outside interval domain");
    const auto oracle = make_oracle_scene(edit_count);
    if (oracle.size() != edit_count) throw std::runtime_error("Invalid S2 source size");
    const double margin = verify_domain(oracle);
    const auto edits = native_oracle_edits(oracle);
    verify_native_source(oracle, edits);
    std::vector<sdf::BrickInstruction> source;
    source.reserve(edits.size());
    for (uint32_t i = 0; i < edit_count; ++i) source.push_back({sdf::BrickInstructionKind::Edit, i});

    const auto pack_start = Clock::now();
    const auto packed = sdf::pack_atlas_bake(edits, source, spacing, band, placements, extent, probes);
    const double pack_cpu_ms = milliseconds_since(pack_start);
    const auto selected = read_selection(packed);
    const size_t selected_total = std::accumulate(selected.begin(), selected.end(), size_t{0},
                                                  [](size_t sum, const auto& list) { return sum + list.size(); });
    std::printf("P011_FRAME_LAYOUT width=%u height=%u pixels=%u spacing_mm=%.9g pixel_mm=%.9g "
                "jobs=%u selected_total=%zu source_instructions=%u batch_groups=%u pack_cpu_ms=%.9g margin_mm=%.9g\n",
                frame.width, frame.height, frame.pixels(), spacing, frame.pixel_mm(), jobs, selected_total,
                edit_count, options.batch_groups, pack_cpu_ms, margin);
    std::fflush(stdout);

    const auto preflight_constants = std::bit_cast<std::array<uint32_t, 8>>(packed.constants);
    const auto preflight = atlas_texture_readback(budget, s4_atlas_bake_bytecode, s4_atlas_sample_bytecode,
                                                  packed.bytes, preflight_constants, extent, jobs,
                                                  packed.constants.sample_count);
    if (!std::isfinite(preflight.bake_gpu_ms) || preflight.bake_gpu_ms < 0) {
        throw std::runtime_error("Invalid preflight BAKE timestamp");
    }
    const auto certify_start = Clock::now();
    const Certificate certificate = certify(preflight, selected, oracle);
    const double certify_ms = milliseconds_since(certify_start);
    const auto interval_start = Clock::now();
    const auto reference = interval_rays(frame, oracle);
    const double reference_ms = milliseconds_since(interval_start);
    std::printf("P011_FRAME_CERTIFICATE nodes=%u full_double=%u probes=%zu node_error_mm=%.9g node_error_up_mm=%.9g "
                "full_error_mm=%.9g probe_error_mm=%.9g bake_gpu_ms=%.9g certify_cpu_ms=%.9g "
                "interval_rays=%zu interval_stratified=%u interval_targeted=%u interval_full_frame=%u reference_cpu_ms=%.9g\n",
                texels, double_checks, probes.size(),
                certificate.node_error, certificate.node_error_up, certificate.full_error, certificate.sample_error,
                preflight.bake_gpu_ms, certify_ms, reference.rays.size(), reference.stratified_count,
                reference.targeted_count, reference.full_frame_count, reference_ms);
    std::printf("P011_FRAME_TIMING scope=sample_dispatch_sum bake=separate warmup=excluded "
                "setup_upload_readback_guard_rest=outside_gpu_timestamp "
                "epsilon_mm=%.9g normal_step_mm=%.9g exact_error_mm=%.9g advance_error_mm=%.9g max_steps=%u\n",
                frame.epsilon(), frame.normal_step(), exact_error, advance_error, max_steps);

    std::vector<ModeResult> results;
    results.reserve(modes.size());
    for (Mode mode : modes) {
        if (mode == options.mode || options.mode == Mode::All) {
            results.push_back(render_mode(budget, options, frame, mode, packed, preflight.texels, certificate,
                                          reference.rays, oracle));
        }
    }
    ModeComparison comparison{};
    if (options.mode == Mode::All) {
        const auto hybrid = std::span<const float>(results[1].values).first(frame.pixels());
        const auto exact = std::span<const float>(results[2].values).first(frame.pixels());
        comparison = compare_modes(hybrid, exact);
        std::printf("P011_FRAME_HYBRID_EXACT pixels=%u hybrid_only=%u exact_only=%u both_miss=%u paired_hits=%zu\n",
                    frame.pixels(), comparison.hybrid_only, comparison.exact_only, comparison.both_miss,
                    comparison.paired_depth.count);
        print_errors("hybrid_vs_exact", "paired_depth", comparison.paired_depth);
    }
    if (!options.dump.empty()) {
        dump_frames(options, frame, results, comparison, certificate, pack_cpu_ms, certify_ms, reference_ms,
                    preflight.bake_gpu_ms, selected_total, reference);
        std::printf("P011_FRAME_DUMP modes=%zu pixels=%u\n", results.size(), frame.pixels());
    }
    return 0;
}

bool parse_unsigned(std::string_view token, uint32_t& value) {
    const auto [last, error] = std::from_chars(token.data(), token.data() + token.size(), value);
    return error == std::errc{} && last == token.data() + token.size();
}

bool parse_options(int argc, char** argv, Options& options) {
    constexpr std::array<uint32_t, 5> widths{64, 320, 640, 1280, 2560};
    for (int i = 1; i < argc; i += 2) {
        if (i + 1 >= argc) return false;
        const std::string_view option = argv[i], value = argv[i + 1];
        if (value.empty() || value.starts_with("--")) return false;
        if (option == "--width") {
            if (!parse_unsigned(value, options.width) || std::find(widths.begin(), widths.end(), options.width) == widths.end())
                return false;
        } else if (option == "--mode") {
            const auto found = std::find(names.begin(), names.end(), value);
            if (found == names.end()) return false;
            options.mode = static_cast<Mode>(found - names.begin());
        } else if (option == "--batch-groups") {
            if (!parse_unsigned(value, options.batch_groups) || options.batch_groups == 0 || options.batch_groups > 128)
                return false;
        } else if (option == "--dump") {
            options.dump = argv[i + 1];
        } else {
            return false;
        }
    }
    return true;
}

} // namespace

int main(int argc, char** argv) {
    Options options;
    if (!parse_options(argc, argv, options)) {
        std::fprintf(stderr, "Usage: oracle_frame_bench [--width 64|320|640|1280|2560] "
                             "[--mode cache|hybrid|exact|all] [--batch-groups 1..128] [--dump DIR]\n");
        return 1;
    }
    const int code = run_guarded_bench([&](BenchGpuBudget& budget) { return run(budget, options); });
    std::printf("P011_FRAME_DATA_%s\n", code == 0 ? "PASS" : "FAIL");
    return code;
}
