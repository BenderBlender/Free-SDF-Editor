#include "atlas_texture_readback.h"
#include "bench_d3d12.h"
#include "brick_atlas_layout.h"
#include "atlas_fixture_bake_bytecode.h"
#include "atlas_traversal_bytecode.h"
#include "atlas_traversal_layout.hlsli"
#include "../shaders/atlas_dda.hlsli"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <locale>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
struct AtlasField { const char* name; int32_t nodes[3375]; };
struct AtlasDescriptor { uint32_t source_field, missing_mask; };
struct AtlasSegment { uint32_t cell_id; int32_t t0, t1; };
struct AtlasRayCase {
    const char* name;
    int32_t origin_ticks[3], direction[3];
    uint32_t tau_power, field_index, expected_status, expected_reason, expected_cells;
    double first_lo, first_hi, width_delta;
    bool must_resolve;
    uint32_t segment_offset, segment_count;
};
#include "atlas_cases.inc"

constexpr uint32_t absent = 0xffffffffu;
constexpr std::array<uint32_t, 8> job_order{7, 2, 5, 0, 6, 1, 4, 3};
struct Descriptor { uint32_t lookup_offset, first_job, count, reserved; };
struct RayResult { CellHit hit; uint32_t cells = 0, visited = 0; };
struct Fixture {
    std::vector<std::byte> input;
    std::vector<sdf::AtlasBakeJob> jobs;
    std::vector<int32_t> codes;
    std::vector<int16_t> expected;
    std::vector<DdaRay> rays;
    std::array<uint32_t, 3> extent{};
    AtlasTraversalConstants constants{};
    bool roundtrip = false;
};

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template<class T> uint32_t append(Fixture& f, std::span<const T> values) {
    static_assert(sizeof(T) % 4 == 0);
    uint32_t offset = uint32_t(f.input.size());
    auto bytes = std::as_bytes(values);
    f.input.insert(f.input.end(), bytes.begin(), bytes.end());
    return offset;
}

template<class T> T read_at(const Fixture& f, uint32_t offset) {
    require(offset <= f.input.size() && sizeof(T) <= f.input.size() - offset, "Fixture input address");
    T result;
    std::memcpy(&result, f.input.data() + offset, sizeof(result));
    return result;
}

size_t texel(const Fixture& f, const sdf::AtlasBakeJob& job, uint32_t local) {
    uint32_t x = job.atlas_base[0] + local % 8;
    uint32_t y = job.atlas_base[1] + (local / 8) % 8;
    uint32_t z = job.atlas_base[2] + local / 64;
    return x + size_t(f.extent[0]) * (y + size_t(f.extent[1]) * z);
}

DdaRay ray_from_case(const AtlasRayCase& test) {
    DdaRay ray{};
    std::copy_n(test.origin_ticks, 3, ray.origin);
    std::copy_n(test.direction, 3, ray.direction);
    ray.tau_power = test.tau_power; ray.field_index = test.field_index;
    return ray;
}

Fixture make_fixture(bool roundtrip, bool permuted) {
    Fixture f;
    f.roundtrip = roundtrip;
    f.extent = roundtrip ? std::array<uint32_t, 3>{64, 32, 32} : std::array<uint32_t, 3>{40, 32, 32};
    const uint32_t fields = uint32_t(std::size(atlas_fields));
    require(fields <= 8 && std::size(atlas_descriptors) <= 32, "Atlas fixture field cap");
    const uint32_t count = roundtrip ? 128 : fields * 8;
    f.jobs.resize(count);
    f.codes.resize(size_t(count) * 512);
    f.expected.assign(size_t(f.extent[0]) * f.extent[1] * f.extent[2], int16_t(-32768));
    uint32_t job_offset = append(f, std::span<const sdf::AtlasBakeJob>(f.jobs));
    uint32_t slots = (f.extent[0] / 8) * (f.extent[1] / 8) * (f.extent[2] / 8);
    for (uint32_t j = 0; j < count; ++j) {
        auto& job = f.jobs[j];
        uint32_t logical = job_order[j % 8];
        job.lattice_base[0] = 7 * int32_t(logical & 1);
        job.lattice_base[1] = 7 * int32_t((logical >> 1) & 1);
        job.lattice_base[2] = 7 * int32_t((logical >> 2) & 1);
        uint32_t slot = permuted ? (37 * j + 11) % slots : j;
        job.atlas_base[0] = 8 * (slot % (f.extent[0] / 8));
        job.atlas_base[1] = 8 * ((slot / (f.extent[0] / 8)) % (f.extent[1] / 8));
        job.atlas_base[2] = 8 * (slot / ((f.extent[0] / 8) * (f.extent[1] / 8)));
        for (uint32_t local = 0; local < 512; ++local) {
            uint32_t i = j * 512 + local;
            int32_t code;
            if (roundtrip) code = i == 65535 ? 0 : int32_t(i) - 32767;
            else {
                uint32_t x = uint32_t(job.lattice_base[0]) + local % 8;
                uint32_t y = uint32_t(job.lattice_base[1]) + (local / 8) % 8;
                uint32_t z = uint32_t(job.lattice_base[2]) + local / 64;
                code = atlas_fields[j / 8].nodes[x + 15 * (y + 15 * z)];
            }
            require(code >= -32767 && code <= 32767, "Fixture code outside SNORM");
            f.codes[i] = code;
            size_t physical = texel(f, job, local);
            require(f.expected[physical] == -32768, "Fixture duplicate physical slot");
            f.expected[physical] = int16_t(code);
        }
        job.program_offset = append(f, std::span<const int32_t>(f.codes.data() + j * 512, 512));
        job.program_count = 512;
    }
    std::memcpy(f.input.data() + job_offset, f.jobs.data(), f.jobs.size() * sizeof(f.jobs[0]));
    std::vector<Descriptor> descriptors(std::size(atlas_descriptors));
    uint32_t field_offset = append(f, std::span<const Descriptor>(descriptors));
    for (size_t d = 0; d < descriptors.size(); ++d) {
        const auto& source = atlas_descriptors[d];
        require(source.source_field < fields, "Fixture alias source");
        std::array<uint32_t, 8> lookup{};
        for (uint32_t j = 0; j < 8; ++j) {
            uint32_t logical = job_order[j];
            lookup[logical] = source.missing_mask & (1u << logical) ? absent : 8 * source.source_field + j;
        }
        descriptors[d] = {append(f, std::span<const uint32_t>(lookup)), source.source_field * 8, 8, 0};
    }
    std::memcpy(f.input.data() + field_offset, descriptors.data(), descriptors.size() * sizeof(Descriptor));
    for (const auto& test : atlas_cases) f.rays.push_back(ray_from_case(test));
    uint32_t ray_offset = append(f, std::span<const DdaRay>(f.rays));
    auto& c = f.constants;
    c.jobOffset = job_offset; c.jobCount = count; c.sampleOffset = ray_offset;
    c.spacing = c.band = c.evaluationBand = 1;
    c.fieldOffset = field_offset; c.fieldCount = uint32_t(descriptors.size());
    c.traversalJobOffset = job_offset; c.maxCells = 64;
    c.skipNode = c.badStatusJob = absent; c.rayCount = uint32_t(f.rays.size());
    return f;
}

AtlasTextureResult dispatch(BenchGpuBudget& budget, Fixture& f, uint32_t mode, AtlasTextureContext* context = nullptr) {
    auto& c = f.constants;
    c.mode = mode; c.firstLane = 0;
    c.laneCount = mode == 1 ? c.jobCount * 512 : (mode == 2 ? 64 * c.rayCount : c.rayCount);
    c.sampleCount = c.laneCount * (mode == 1 ? 1 : 8);
    // Root descriptors не содержат размер allocation. Helper выделяет ровно
    // input.size() байт и sampleCount+jobCount выходных слов; доверяем этим размерам.
    require(f.input.size() <= 2 * 1024 * 1024 && c.sampleCount <= (64 * 1024 * 1024 / 4) - c.jobCount,
            "Atlas buffer size contract");
    c.inputBytes = uint32_t(f.input.size());
    c.outputWords = c.sampleCount + c.jobCount;
    std::array<uint32_t, sizeof(c) / 4> words{};
    std::memcpy(words.data(), &c, sizeof(c));
    AtlasSampleDispatch config{c.laneCount, mode == 0 ? 4u : 128u, 8, true};
    auto result = atlas_texture_readback(budget, atlas_fixture_bake_bytecode, atlas_traversal_bytecode,
        f.input, words, f.extent, c.jobCount, c.sampleCount, &config, context);
    if (context) {
        std::printf("ATLAS_SETUP cache_hit=%u pipeline_ms=%.6f resource_ms=%.6f submit_rest_ms=%.6f readback_ms=%.6f\n",
            result.pipeline_cache_hit, result.pipeline_setup_ms, result.resource_setup_ms,
            result.submit_wall_ms, result.readback_ms);
        std::fflush(stdout);
    }
    return result;
}

bool certificate(const Fixture& f, const AtlasTextureResult& result) {
    return result.texels == f.expected;
}

uint32_t check_seams(const Fixture& f, const AtlasTextureResult& result) {
    uint32_t duplicates = 0;
    for (size_t field = 0; field < std::size(atlas_fields); ++field) {
        std::array<int16_t, 3375> first{};
        std::array<bool, 3375> seen{};
        for (uint32_t j = 0; j < 8; ++j) {
            const auto& job = f.jobs[field * 8 + j];
            for (uint32_t local = 0; local < 512; ++local) {
                uint32_t x = uint32_t(job.lattice_base[0]) + local % 8;
                uint32_t y = uint32_t(job.lattice_base[1]) + (local / 8) % 8;
                uint32_t z = uint32_t(job.lattice_base[2]) + local / 64;
                uint32_t index = x + 15 * (y + 15 * z);
                int16_t value = result.texels[texel(f, job, local)];
                if (seen[index]) { require(first[index] == value, "Atlas seam disagreement"); ++duplicates; }
                first[index] = value; seen[index] = true;
            }
        }
        require(std::all_of(seen.begin(), seen.end(), [](bool v) { return v; }), "Missing lattice node");
    }
    return duplicates;
}

uint32_t output_word(const AtlasTextureResult& result, size_t i) {
    return std::bit_cast<uint32_t>(result.samples.at(i));
}

RayResult read_result(const AtlasTextureResult& result, size_t index) {
    size_t base = 8 * index;
    RayResult r{};
    r.hit.status = output_word(result, base); r.hit.reason = output_word(result, base + 1);
    r.cells = output_word(result, base + 2); r.visited = output_word(result, base + 3);
    r.hit.lo = cell_from_words(output_word(result, base + 4), output_word(result, base + 5));
    r.hit.hi = cell_from_words(output_word(result, base + 6), output_word(result, base + 7));
    return r;
}

RayResult cpu_trace(const Fixture& f, DdaRay ray) {
    RayResult r{};
    DdaState state = dda_begin_limited(ray, f.constants.maxCells);
    while (state.status == DDA_ACTIVE) {
        auto reject = [&](uint32_t status, uint32_t reason) {
            r.hit = cell_result(status, reason, 0, 0, double(state.t0), double(state.t1));
            return r;
        };
        if (ray.field_index >= f.constants.fieldCount) return reject(4, 31);
        Descriptor descriptor = read_at<Descriptor>(f, f.constants.fieldOffset + 16 * ray.field_index);
        uint32_t logical = uint32_t(state.cell[0] / 7 + 2 * (state.cell[1] / 7 + 2 * (state.cell[2] / 7)));
        uint32_t index = read_at<uint32_t>(f, descriptor.lookup_offset + 4 * logical);
        if (index == absent) return reject(3, 21);
        if (index < descriptor.first_job || index - descriptor.first_job >= 8 || index >= f.jobs.size())
            return reject(4, 31);
        const auto& job = f.jobs[index];
        auto traversal = read_at<sdf::AtlasBakeJob>(f, f.constants.traversalJobOffset + 32 * index);
        if (std::memcmp(&job, &traversal, sizeof(job)) != 0) return reject(4, 31);
        if (index == f.constants.badStatusJob) return reject(3, 22);
        DdaEndpoints endpoints = dda_endpoints(ray, state);
        if (!endpoints.valid) return reject(4, 31);
        int nodes[8];
        for (uint32_t corner = 0; corner < 8; ++corner) {
            uint32_t x = uint32_t(state.cell[0] % 7) + (corner & 1);
            uint32_t y = uint32_t(state.cell[1] % 7) + ((corner >> 1) & 1);
            uint32_t z = uint32_t(state.cell[2] % 7) + ((corner >> 2) & 1);
            nodes[corner] = f.codes[index * 512 + x + 8 * (y + 8 * z)];
        }
        ++r.cells;
        CellHit local = cell_first_hit(nodes, endpoints.a_bits, endpoints.b_bits, ray.tau_power);
        r.visited += local.visited;
        if (local.status != 0) { r.hit = dda_global_hit(state, local); return r; }
        state = dda_next(ray, state);
    }
    r.hit = cell_result(state.status, state.reason, 0, 0,
        state.status == 0 ? 0 : double(state.t0), state.status == 0 ? 0 : double(state.t1));
    return r;
}

bool same_result(const RayResult& a, const RayResult& b) {
    return a.hit.status == b.hit.status && a.hit.reason == b.hit.reason &&
        a.hit.lo == b.hit.lo && a.hit.hi == b.hit.hi && a.cells == b.cells && a.visited == b.visited;
}

bool verify(const AtlasRayCase& test, const RayResult& r) {
    const auto& h = r.hit;
    uint32_t reason = h.reason & 65535;
    if (h.status > 4 || r.cells > 64 || r.visited > 64 * 1024 ||
        !std::isfinite(h.lo) || !std::isfinite(h.hi) || h.lo > h.hi) return false;
    // У заранее объявленного stress-case разрешён только ранний отказ solver;
    // metadata или поздняя неопределённость не маскируются как успешная проверка.
    if (h.status == 3 && test.expected_status == 1 && !test.must_resolve)
        return reason == 23 && r.cells <= test.expected_cells && h.lo <= test.first_lo;
    if (h.status != test.expected_status || r.cells != test.expected_cells) return false;
    if (test.expected_reason != 0 && reason != test.expected_reason) return false;
    if (h.status == 1 && reason != 1 && reason != 2) return false;
    if (h.status == 0) return h.lo == 0 && h.hi == 0;
    if (h.status == 4) return h.lo == 0 && h.hi == 0;
    if (h.status == 2) return h.lo == test.first_lo && h.hi == test.first_hi;
    if (h.status == 3 && reason != 23) return h.lo == test.first_lo && h.hi == test.first_hi;
    double width = std::ldexp(test.width_delta, -int(test.tau_power)) + std::ldexp(1.0, -38);
    return h.lo >= 0 && h.hi <= 8192 && h.lo <= test.first_lo && h.hi >= test.first_hi &&
        h.hi - h.lo <= width;
}

void verify_cpu_geometry(const Fixture& f) {
    for (size_t index = 0; index < std::size(atlas_cases); ++index) {
        const auto& test = atlas_cases[index];
        DdaState state = dda_begin(f.rays[index]);
        uint32_t count = 0;
        while (state.status == DDA_ACTIVE) {
            require(count < test.segment_count, "CPU DDA extra segment");
            const auto& expected = atlas_segments[test.segment_offset + count];
            uint32_t cell = uint32_t(state.cell[0] + 14 * (state.cell[1] + 14 * state.cell[2]));
            require(cell == expected.cell_id && state.t0 == expected.t0 && state.t1 == expected.t1,
                    "CPU DDA differs from Fraction enumeration");
            ++count; state = dda_next(f.rays[index], state);
        }
        require(count == test.segment_count, "CPU DDA missing segment");
    }
}

void verify_gpu_geometry(const AtlasTextureResult& result) {
    for (size_t index = 0; index < std::size(atlas_cases); ++index) {
        const auto& test = atlas_cases[index];
        for (uint32_t ordinal = 0; ordinal < 64; ++ordinal) {
            std::array<uint32_t, 8> expected{};
            if (ordinal < test.segment_count) {
                const auto& s = atlas_segments[test.segment_offset + ordinal];
                expected = {1, ordinal, s.cell_id, uint32_t(s.t0), uint32_t(s.t1), 0, 0, 0};
            } else if (ordinal == 0) {
                if (test.expected_status == 3 && test.expected_reason == 20) expected[0] = 2;
                if (test.expected_status == 4 && test.expected_reason == 30) expected[0] = 3;
            }
            for (uint32_t word = 0; word < 8; ++word)
                require(output_word(result, (index * 64 + ordinal) * 8 + word) == expected[word],
                        "GPU DDA trace differs from exact enumeration");
        }
    }
}

void save_raw(const std::filesystem::path& path, const void* bytes, size_t count) {
    std::ofstream stream(path, std::ios::binary);
    stream.exceptions(std::ios::badbit | std::ios::failbit);
    stream.write(static_cast<const char*>(bytes), std::streamsize(count));
}

std::ofstream json_file(const std::filesystem::path& folder, const char* name) {
    if (folder.empty()) return {};
    std::filesystem::create_directories(folder);
    std::ofstream stream(folder / name);
    stream.exceptions(std::ios::badbit | std::ios::failbit);
    stream.imbue(std::locale::classic()); stream << std::setprecision(17);
    return stream;
}

int run_roundtrip(BenchGpuBudget& budget, const std::filesystem::path& folder) {
    auto context = std::make_unique<AtlasTextureContext>();
    Fixture f = make_fixture(true, true);
    for (int code = -32767; code <= 32767; ++code) {
        float decoded = float(code) / 32767.0f;
        float recovered = decoded * 32767.0f;
        require(int(std::round(recovered)) == code, "CPU SNORM recovery");
    }
    auto result = dispatch(budget, f, 1, context.get());
    require(certificate(f, result), "SNORM roundtrip raw certificate");
    for (size_t i = 0; i < f.codes.size(); ++i) {
        int32_t recovered = std::bit_cast<int32_t>(output_word(result, i));
        if (recovered != f.codes[i]) {
            std::fprintf(stderr, "SNORM_DECODE_FAIL index=%zu expected=%d actual=%d\n", i, f.codes[i], recovered);
            throw std::runtime_error("GPU SNORM recovery");
        }
    }
    f.constants.skipNode = 0;
    auto skipped = dispatch(budget, f, 1, context.get());
    require(!certificate(f, skipped) && skipped.texels[texel(f, f.jobs[0], 0)] == -32768 &&
        std::bit_cast<int32_t>(output_word(skipped, 0)) == -32767, "Sentinel negative fixture");
    context.reset();
    auto json = json_file(folder, "roundtrip.json");
    if (json.is_open()) json << "{\"codes\":65535,\"raw_pass\":true,\"decode_pass\":true,"
        "\"sentinel_rejected\":true,\"bake_ms\":" << result.bake_gpu_ms
        << ",\"decode_ms\":" << result.sample_gpu_ms << "}\n";
    std::printf("ATLAS_ROUNDTRIP codes=65535 raw=PASS decode=PASS sentinel=REJECTED bake_ms=%.9g decode_ms=%.9g\n",
        result.bake_gpu_ms, result.sample_gpu_ms);
    return 0;
}

int run_traversal(BenchGpuBudget& budget, const std::filesystem::path& folder) {
    auto context = std::make_unique<AtlasTextureContext>();
    Fixture f = make_fixture(false, true);
    verify_cpu_geometry(f);
    std::vector<RayResult> cpu;
    for (size_t i = 0; i < f.rays.size(); ++i) {
        cpu.push_back(cpu_trace(f, f.rays[i]));
        if (!verify(atlas_cases[i], cpu.back())) {
            const auto& h = cpu.back();
            std::fprintf(stderr, "ATLAS_CPU_FAIL name=%s status=%u reason=%u cells=%u bracket=[%.17g,%.17g] expected=%u/%u/%u/[%.17g,%.17g]\n",
                atlas_cases[i].name, h.hit.status, h.hit.reason, h.cells, h.hit.lo, h.hit.hi,
                atlas_cases[i].expected_status, atlas_cases[i].expected_reason, atlas_cases[i].expected_cells,
                atlas_cases[i].first_lo, atlas_cases[i].first_hi);
            return 1;
        }
    }
    auto decoded = dispatch(budget, f, 1, context.get());
    require(certificate(f, decoded), "Atlas decode certificate");
    uint32_t seams = check_seams(f, decoded);
    for (size_t i = 0; i < f.codes.size(); ++i)
        require(std::bit_cast<int32_t>(output_word(decoded, i)) == f.codes[i], "Occupied code recovery");
    auto trace = dispatch(budget, f, 2, context.get());
    require(certificate(f, trace), "Atlas trace repeat certificate");
    verify_gpu_geometry(trace);
    auto rays = dispatch(budget, f, 0, context.get());
    require(certificate(f, rays), "Atlas traversal repeat certificate");
    std::array<uint32_t, 5> statuses{};
    uint32_t failed = 0, parity_failed = 0;
    uint64_t cells = 0, nodes = 0;
    auto json = json_file(folder, "traversal.json");
    if (json.is_open()) json << "{\"gpu_ms\":" << rays.sample_gpu_ms << ",\"trace_gpu_ms\":" << trace.sample_gpu_ms
        << ",\"decode_gpu_ms\":" << decoded.sample_gpu_ms << ",\"cases\":[\n";
    for (size_t i = 0; i < f.rays.size(); ++i) {
        RayResult r = read_result(rays, i);
        bool valid = verify(atlas_cases[i], r), parity = same_result(cpu[i], r);
        failed += !valid; parity_failed += !parity;
        if (r.hit.status < 5) ++statuses[r.hit.status];
        cells += r.cells; nodes += r.visited;
        if (!valid || !parity) std::printf("ATLAS_GPU_FAIL name=%s status=%u reason=%u cells=%u pass=%u parity=%u\n",
            atlas_cases[i].name, r.hit.status, r.hit.reason, r.cells, valid, parity);
        if (json.is_open()) {
            if (i) json << ",\n";
            json << "{\"name\":\"" << atlas_cases[i].name << "\",\"status\":" << r.hit.status
                << ",\"reason\":" << r.hit.reason << ",\"cells\":" << r.cells << ",\"visited\":" << r.visited
                << ",\"lo\":" << r.hit.lo << ",\"hi\":" << r.hit.hi << ",\"pass\":" << (valid ? "true" : "false")
                << ",\"parity\":" << (parity ? "true" : "false") << '}';
        }
    }
    require(failed == 0 && parity_failed == 0, "Atlas independent oracle or CPU/GPU mismatch");
    auto identity = make_fixture(false, false);
    auto identity_result = dispatch(budget, identity, 0, context.get());
    require(certificate(identity, identity_result), "Identity slots raw certificate");
    require(std::memcmp(rays.samples.data(), identity_result.samples.data(), rays.samples.size() * sizeof(float)) == 0,
            "Slot permutation changed results");
    for (float spacing : {0.5f, 2.0f}) {
        f.constants.spacing = spacing;
        auto scaled = dispatch(budget, f, 0, context.get());
        require(certificate(f, scaled) && std::memcmp(rays.samples.data(), scaled.samples.data(), rays.samples.size() * sizeof(float)) == 0,
                "Spacing changed lattice result");
    }
    context.reset();
    if (json.is_open()) {
        json << "\n],\"failed\":" << failed << ",\"parity_failed\":" << parity_failed
            << ",\"statuses\":[" << statuses[0] << ',' << statuses[1] << ',' << statuses[2] << ',' << statuses[3] << ',' << statuses[4]
            << "],\"occupied_nodes\":" << f.codes.size() << ",\"seam_duplicates\":" << seams
            << ",\"cells\":" << cells << ",\"texture_loads\":" << 8 * cells << ",\"subdivision_nodes\":" << nodes
            << ",\"permutation_pass\":true,\"spacing_pass\":true,\"trace_pass\":true}\n";
        save_raw(folder / "atlas.i16", rays.texels.data(), rays.texels.size() * sizeof(int16_t));
        save_raw(folder / "trace.u32", trace.samples.data(), trace.samples.size() * sizeof(float));
        auto layout = json_file(folder, "layout.json");
        layout << "{\"extent\":[" << f.extent[0] << ',' << f.extent[1] << ',' << f.extent[2] << "],\"jobs\":[";
        for (size_t j = 0; j < f.jobs.size(); ++j) {
            if (j) layout << ',';
            const auto& job = f.jobs[j];
            layout << "{\"field\":" << j / 8 << ",\"lattice\":[" << job.lattice_base[0] << ',' << job.lattice_base[1] << ',' << job.lattice_base[2]
                << "],\"atlas\":[" << job.atlas_base[0] << ',' << job.atlas_base[1] << ',' << job.atlas_base[2] << "]}";
        }
        layout << "]}\n";
    }
    std::printf("ATLAS_TRAVERSAL cases=%zu failed=%u parity_failed=%u unresolved=%u occupied=%zu seams=%u cells=%llu gpu_ms=%.9g\n",
        f.rays.size(), failed, parity_failed, statuses[3], f.codes.size(), seams,
        static_cast<unsigned long long>(cells), rays.sample_gpu_ms);
    return 0;
}

void one_ray(Fixture& f, DdaRay ray) {
    f.rays.assign(1, ray);
    f.constants.sampleOffset = append(f, std::span<const DdaRay>(f.rays));
    f.constants.rayCount = 1;
}

template<class T> void replace_at(Fixture& f, uint32_t offset, const T& value) {
    require(offset <= f.input.size() && sizeof(T) <= f.input.size() - offset, "Negative fixture address");
    std::memcpy(f.input.data() + offset, &value, sizeof(T));
}

int run_negative(BenchGpuBudget& budget, const std::filesystem::path& folder) {
    const auto scenario_start = std::chrono::steady_clock::now();
    // Context принадлежит этому guarded вызову: даже при исключении его
    // освобождение происходит до выхода во внешний run_guarded_bench handler.
    auto context = std::make_unique<AtlasTextureContext>();
    uint32_t metadata_rejected = 0;
    for (uint32_t variant = 0; variant < 7; ++variant) {
        std::printf("ATLAS_NEGATIVE_BEGIN metadata=%u\n", variant); std::fflush(stdout);
        Fixture f = make_fixture(false, true);
        DdaRay ray{};
        for (uint32_t axis = 0; axis < 3; ++axis) ray.origin[axis] = f.jobs[0].lattice_base[axis] * 256 + 128;
        ray.direction[0] = 1; ray.tau_power = 20; ray.field_index = 0;
        one_ray(f, ray);
        uint32_t copy_offset = append(f, std::span<const sdf::AtlasBakeJob>(f.jobs));
        f.constants.traversalJobOffset = copy_offset;
        Descriptor descriptor = read_at<Descriptor>(f, f.constants.fieldOffset);
        auto malformed = f.jobs[0];
        if (variant == 0) replace_at(f, descriptor.lookup_offset + 4 * job_order[0], uint32_t(f.jobs.size()));
        if (variant == 1) f.constants.traversalJobOffset += 1;
        if (variant == 2) f.constants.traversalJobOffset = uint32_t(f.input.size());
        if (variant == 3) { malformed.lattice_base[0] += 7; replace_at(f, copy_offset, malformed); }
        if (variant == 4) { ++malformed.atlas_base[0]; replace_at(f, copy_offset, malformed); }
        if (variant == 5) { malformed.atlas_base[0] = f.extent[0]; replace_at(f, copy_offset, malformed); }
        if (variant == 6) {
            std::copy_n(f.jobs[1].atlas_base, 3, malformed.atlas_base);
            replace_at(f, copy_offset, malformed);
        }
        auto result = dispatch(budget, f, 0, context.get());
        require(certificate(f, result), "Metadata test changed trusted BAKE");
        auto r = read_result(result, 0);
        require(r.hit.status == 4 && r.hit.reason == 31 && r.cells == 0 && r.visited == 0,
                "Malformed metadata was not rejected before Load");
        ++metadata_rejected;
    }
    Fixture limited = make_fixture(false, true);
    std::printf("ATLAS_NEGATIVE_BEGIN budget\n"); std::fflush(stdout);
    DdaRay positive{};
    positive.origin[0] = -256; positive.origin[1] = positive.origin[2] = 128;
    positive.direction[0] = 1; positive.tau_power = 20; positive.field_index = 4;
    require(std::string_view(atlas_fields[4].name).find("positive") != std::string_view::npos,
            "Budget test expects constant positive field at index4");
    one_ray(limited, positive); limited.constants.maxCells = 1;
    auto limited_result = dispatch(budget, limited, 0, context.get());
    require(certificate(limited, limited_result), "Limited traversal certificate");
    auto r = read_result(limited_result, 0);
    require(r.hit.status == 3 && r.hit.reason == 24 && r.cells == 1, "Traversal budget did not stop");

    Fixture seam = make_fixture(false, true);
    std::printf("ATLAS_NEGATIVE_BEGIN seam\n"); std::fflush(stdout);
    // Первая грань кирпича logical7 дублируется у соседей. Меняем только
    // один физический экземпляр, оставляя независимый certificate исходным.
    int32_t changed = seam.codes[0] + 1;
    replace_at(seam, seam.jobs[0].program_offset, changed);
    auto seam_result = dispatch(budget, seam, 1, context.get());
    require(!certificate(seam, seam_result), "Corrupted seam certificate accepted");
    bool seam_rejected = false;
    try { check_seams(seam, seam_result); }
    catch (const std::runtime_error& e) {
        if (std::string_view(e.what()) != "Atlas seam disagreement") throw;
        seam_rejected = true;
    }
    require(seam_rejected, "Duplicate face mismatch was not detected");
    Fixture bad_status = make_fixture(false, true);
    std::printf("ATLAS_NEGATIVE_BEGIN bake_status\n"); std::fflush(stdout);
    bad_status.constants.badStatusJob = 0;
    bool status_rejected = false;
    try { dispatch(budget, bad_status, 1, context.get()); }
    catch (const std::runtime_error& e) {
        if (std::string_view(e.what()) != "Atlas bake reported an error or failed to write a job status") throw;
        status_rejected = true;
    }
    require(status_rejected, "Invalid BAKE status accepted");
    std::printf("ATLAS_CONTEXT_PHASE teardown_begin\n"); std::fflush(stdout);
    const auto teardown_start = std::chrono::steady_clock::now();
    context.reset();
    const double teardown_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - teardown_start).count();
    std::printf("ATLAS_CONTEXT_PHASE teardown_done ms=%.6f\n", teardown_ms); std::fflush(stdout);
    const double scenario_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - scenario_start).count();
    auto json = json_file(folder, "negative.json");
    if (json.is_open()) json << "{\"metadata_rejected_before_load\":" << metadata_rejected
        << ",\"budget_unresolved\":true,\"seam_rejected\":true,\"bake_status_rejected\":true,\"calls\":10,\"scenario_ms\":"
        << scenario_ms << ",\"context_teardown_ms\":" << teardown_ms << "}\n";
    std::printf("ATLAS_NEGATIVE metadata=%u budget=UNRESOLVED seam=REJECTED bake_status=REJECTED calls=10 wall_ms=%.6f teardown_ms=%.6f\n",
        metadata_rejected, scenario_ms, teardown_ms);
    return 0;
}

int run_visual(BenchGpuBudget& budget, const std::filesystem::path& folder) {
    require(!folder.empty(), "Visual output folder required");
    constexpr uint32_t width = 64, height = 64, pixels = width * height;
    Fixture f = make_fixture(false, true);
    f.rays.clear();
    for (uint32_t view = 0; view < 4; ++view) {
        for (uint32_t y = 0; y < height; ++y) for (uint32_t x = 0; x < width; ++x) {
            DdaRay ray{};
            bool diagonal = (view & 1) != 0;
            ray.origin[0] = diagonal ? int(x) * 112 + 56 - 3584 - 256 : int(x) * 64 + 32 - 256;
            ray.origin[1] = int(y) * 64 + 32 - 256;
            ray.origin[2] = -256;
            ray.direction[0] = diagonal ? 1 : 0; ray.direction[2] = 1;
            ray.tau_power = 20; ray.field_index = view < 2 ? 2 : 3;
            f.rays.push_back(ray);
        }
    }
    f.constants.sampleOffset = append(f, std::span<const DdaRay>(f.rays));
    f.constants.rayCount = uint32_t(f.rays.size());
    // Кадры показывают проверяемый GPU путь. CPU parity дополнителен;
    // независимый Fraction oracle относится к фиксированному корпусу1178.
    std::vector<RayResult> cpu;
    cpu.reserve(f.rays.size());
    for (auto ray : f.rays) cpu.push_back(cpu_trace(f, ray));
    auto rendered = dispatch(budget, f, 0);
    require(certificate(f, rendered), "Visual raw certificate");
    auto json = json_file(folder, "visual.json");
    json << "{\"width\":" << width << ",\"height\":" << height << ",\"gpu_ms\":" << rendered.sample_gpu_ms
        << ",\"independent_oracle\":\"fixed1178 corpus; images use additional CPU parity\",\"views\":[";
    uint32_t unresolved = 0, invalid = 0, parity_failed = 0;
    uint64_t cells = 0;
    for (uint32_t view = 0; view < 4; ++view) {
        if (view) json << ',';
        const DdaRay& first = f.rays[view * pixels];
        json << "{\"name\":\"" << (view < 2 ? "sphere-like" : "cubic") << ((view & 1) ? " diagonal" : " axis")
            << "\",\"field\":" << first.field_index << ",\"direction\":[" << first.direction[0] << ",0,1],\"rays\":[";
        for (uint32_t pixel = 0; pixel < pixels; ++pixel) {
            size_t index = view * pixels + pixel;
            const auto& ray = f.rays[index];
            RayResult r = read_result(rendered, index);
            parity_failed += !same_result(cpu[index], r);
            unresolved += r.hit.status == 3; invalid += r.hit.status == 4;
            cells += r.cells;
            if (pixel) json << ',';
            json << "{\"origin\":[" << ray.origin[0] << ',' << ray.origin[1] << ',' << ray.origin[2]
                << "],\"status\":" << r.hit.status << ",\"reason\":" << r.hit.reason
                << ",\"lo\":" << r.hit.lo << ",\"hi\":" << r.hit.hi << ",\"cells\":" << r.cells << '}';
        }
        json << "]}";
    }
    json << "],\"unresolved\":" << unresolved << ",\"invalid\":" << invalid
        << ",\"parity_failed\":" << parity_failed << ",\"cells\":" << cells << "}\n";
    json.close();
    require(parity_failed == 0 && unresolved == 0 && invalid == 0, "Visual frame contains unverified rays");
    std::printf("ATLAS_VISUAL views=4 size=64x64 rays=%zu parity_failed=%u unresolved=%u invalid=%u cells=%llu gpu_ms=%.9g\n",
        f.rays.size(), parity_failed, unresolved, invalid, static_cast<unsigned long long>(cells), rendered.sample_gpu_ms);
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    std::string_view section = "traversal";
    std::filesystem::path output;
    if (argc > 1) section = argv[1];
    if (argc == 4 && std::string_view(argv[2]) == "--out") output = argv[3];
    else if (argc > 2) { std::fprintf(stderr, "Usage: atlas_traversal_bench [roundtrip|traversal|negative|visual] [--out DIR]\n"); return 1; }
    if (section != "roundtrip" && section != "traversal" && section != "negative" && section != "visual") return 1;
    return run_guarded_bench([&](BenchGpuBudget& budget) {
        if (section == "roundtrip") return run_roundtrip(budget, output);
        if (section == "negative") return run_negative(budget, output);
        if (section == "visual") return run_visual(budget, output);
        return run_traversal(budget, output);
    });
}
