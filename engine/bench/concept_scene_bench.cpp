#include "concept_scene.h"
#include "atlas_texture_readback.h"
#include "render.h"
#include "s4_atlas_bake_bytecode.h"
#include "s4_atlas_sample_bytecode.h"
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <locale>
#include <stdexcept>
#include <string>

namespace {
using Clock = std::chrono::steady_clock;
using Index = std::array<uint32_t, 3>;
constexpr Index grid{16, 12, 8}, extent{128, 96, 64};
constexpr std::array<int32_t, 3> first{-8, -6, -4};
constexpr uint32_t job_count = 1536;
constexpr float band = 0.8660254037844386f;
// Действующий предел передачи стенда, не новая настройка GPU guard.
constexpr size_t input_limit = atlas_bench_max_input_bytes;
Index xyz(uint32_t n, Index shape) {
    return {n % shape[0], n / shape[0] % shape[1], n / (shape[0] * shape[1])};
}
auto placements() {
    std::array<sdf::AtlasBrickPlacement, job_count> out{};
    for (uint32_t j = 0; j < job_count; ++j) {
        const auto cell = xyz(j, grid);
        // Перестановка ловит ошибочное использование logical index вместо physical slot.
        out[j].slot = xyz((37 * j + 17) % job_count, grid);
        for (unsigned a = 0; a < 3; ++a) out[j].brick[a] = first[a] + static_cast<int32_t>(cell[a]);
    }
    return out;
}
auto probes() {
    std::array<sdf::AtlasSample, 32> out{};
    for (uint32_t i = 0; i < out.size(); ++i)
        out[i] = {{1.25f + float(i % 3), 2.5f, 3.75f}, (97 * i + 23) % job_count};
    return out;
}
std::ofstream output(const std::filesystem::path& path, bool binary = false) {
    std::ofstream out;
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out.open(path, binary ? std::ios::binary : std::ios::out);
    out.imbue(std::locale::classic());
    out << std::setprecision(17);
    return out;
}
template<class T> void axes(std::ostream& out, const T& v) {
    out << '[' << v[0] << ',' << v[1] << ',' << v[2] << ']';
}
double ms(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}
struct Statistics {
    uint64_t instructions_total = 0, edits_total = 0;
    uint32_t min = 0, median = 0, p95 = 0, max = 0, cpu_checks = 0;
    double cpu_max_error = 0, prepare_ms = 0;
};
std::vector<sdf::BrickInstruction> instructions(const sdf::ResidentRenderScene& scene, uint32_t j) {
    const auto& job = scene.jobs()[j];
    std::vector<sdf::BrickInstruction> out(job.program_count);
    if (!out.empty()) std::memcpy(out.data(), scene.bake().bytes.data() + job.program_offset,
                                  out.size() * sizeof(out.front()));
    return out;
}
sdf::Vec3 world(const sdf::AtlasBakeJob& job, Index p) {
    return {float(job.lattice_base[0] + int(p[0])), float(job.lattice_base[1] + int(p[1])),
            float(job.lattice_base[2] + int(p[2]))};
}
Statistics preflight(const ConceptScene& fixture, const sdf::BrickProgram& program,
                     const sdf::ResidentRenderScene& scene, double prepare_ms) {
    Statistics stats{};
    stats.prepare_ms = prepare_ms;
    std::vector<uint32_t> lengths;
    for (uint32_t j = 0; j < job_count; ++j) {
        const auto selected = instructions(scene, j);
        lengths.push_back(static_cast<uint32_t>(selected.size()));
        stats.instructions_total += selected.size();
        for (const auto& op : selected)
            if (op.kind == sdf::BrickInstructionKind::Edit) ++stats.edits_total;
        if (j % 19 != 0) continue;
        for (const Index p : {Index{0, 0, 0}, Index{7, 7, 7}, Index{2, 3, 4}}) {
            const auto point = world(scene.jobs()[j], p);
            const double error = std::abs(double(program.eval_full(point)) - program.eval_selected(selected, point));
            if (!(error <= 2e-5)) throw std::runtime_error("Concept selected/full field mismatch");
            stats.cpu_max_error = std::max(stats.cpu_max_error, error);
            ++stats.cpu_checks;
        }
    }
    for (const auto& p : fixture.probes) {
        const float d = program.eval_full({p.point[0], p.point[1], p.point[2]});
        if (!std::isfinite(d) || !(d * p.expected_sign > 1e-4f))
            throw std::runtime_error("Concept semantic probe failed: " + p.name);
        ++stats.cpu_checks;
    }
    std::sort(lengths.begin(), lengths.end());
    stats.min = lengths.front(); stats.max = lengths.back();
    stats.median = lengths[lengths.size() / 2]; stats.p95 = lengths[(lengths.size() - 1) * 95 / 100];
    return stats;
}
void manifest(const std::filesystem::path& dir, const ConceptScene& f, const sdf::BrickProgram& program,
              const sdf::ResidentRenderScene& scene, const Statistics& s, bool moved, const std::string& run_id) {
    auto out = output(dir / "scene.json");
    out << "{\"run_id\":" << std::quoted(run_id) << ",\"name\":" << std::quoted(f.name) << ",\"level\":" << int(f.level)
        << ",\"variant\":\"" << (moved ? "moved" : "base")
        << "\",\"spacing\":1,\"band\":" << band << ",\"evaluation_band\":" << program.evaluation_band()
        << ",\"first_brick\":"; axes(out, first);
    out << ",\"world_grid\":"; axes(out, grid); out << ",\"extent\":"; axes(out, extent);
    out << ",\"brick_side\":8,\"brick_pitch\":7,\"layout\":\"physical_xyz_x_fast\",\"format\":\"R16_SNORM\","
        << "\"edits_count\":" << f.edits.size() << ",\"source_instructions\":" << f.instructions.size()
        << ",\"packed_bytes\":" << scene.bake().bytes.size() << ",\"input_limit\":" << input_limit
        << ",\"prepare_cpu_ms\":" << s.prepare_ms << ",\"cpu_checks\":" << s.cpu_checks
        << ",\"cpu_max_error\":" << s.cpu_max_error << ",\"selected\":{\"min\":" << s.min
        << ",\"median\":" << s.median << ",\"p95\":" << s.p95 << ",\"max\":" << s.max
        << ",\"total_instructions\":" << s.instructions_total << ",\"total_edits\":" << s.edits_total << "},"
        << "\"movable_edit\":" << f.movable_edit << ",\"move_delta\":"; axes(out, f.move_delta);
    out << ",\"cameras\":[";
    for (size_t i = 0; i < f.cameras.size(); ++i) {
        const auto& c = f.cameras[i]; if (i) out << ',';
        out << "{\"name\":" << std::quoted(c.name) << ",\"eye\":"; axes(out, c.eye);
        out << ",\"target\":"; axes(out, c.target); out << ",\"up\":"; axes(out, c.up);
        out << ",\"vertical_fov_degrees\":" << c.vertical_fov_degrees << '}';
    }
    out << "],\"probes\":[";
    for (size_t i = 0; i < f.probes.size(); ++i) {
        const auto& p = f.probes[i]; if (i) out << ',';
        out << "{\"name\":" << std::quoted(p.name) << ",\"point\":"; axes(out, p.point);
        out << ",\"expected_sign\":" << p.expected_sign << '}';
    }
    out << "],\"edits\":[\n";
    for (size_t i = 0; i < f.edits.size(); ++i) {
        const auto& e = f.edits[i]; if (i) out << ",\n";
        out << "{\"name\":" << std::quoted(f.edit_names[i]) << ",\"type\":" << uint32_t(e.type)
            << ",\"op\":" << uint32_t(e.op) << ",\"blend\":" << uint32_t(e.blend)
            << ",\"k\":" << e.blend_radius_k << ",\"position\":"; axes(out, e.transform.position);
        out << ",\"scale\":" << e.transform.uniform_scale << ",\"to_local\":[";
        for (int r = 0; r < 3; ++r) for (int c = 0; c < 4; ++c) {
            if (r || c) out << ','; out << e.transform.to_local[r][c];
        }
        out << "],\"params\":[";
        for (int p = 0; p < 8; ++p) { if (p) out << ','; out << e.params[p]; }
        out << "]}";
    }
    out << "],\"instructions\":[";
    for (size_t i = 0; i < f.instructions.size(); ++i) {
        const auto& op = f.instructions[i]; if (i) out << ',';
        out << '[' << uint32_t(op.kind) << ',' << op.edit_index << ',' << uint32_t(op.op) << ','
            << uint32_t(op.blend) << ',' << op.k << ']';
    }
    out << "]}\n";
    auto csv = output(dir / "programs.csv");
    csv << "job,bx,by,bz,sx,sy,sz,instructions\n";
    const auto layout = placements();
    for (uint32_t j = 0; j < job_count; ++j) {
        csv << j;
        for (const auto v : layout[j].brick) csv << ',' << v;
        for (const auto v : layout[j].slot) csv << ',' << v;
        csv << ',' << scene.jobs()[j].program_count << '\n';
    }
}
double verify_gpu(const sdf::BrickProgram& program, const sdf::ResidentRenderScene& scene,
                   const AtlasTextureResult& gpu) {
    double maximum = 0;
    uint32_t count = 0;
    // Один узел каждого brick и все углы каждых 19 bricks: охвачены все области сцены.
    for (uint32_t j = 0; j < job_count; ++j) {
        const auto selected = instructions(scene, j);
        for (uint32_t n = 0; n < (j % 19 == 0 ? 9u : 1u); ++n) {
            const Index p = n == 0 ? xyz((109 * j + 43) % 512, {8, 8, 8}) :
                Index{7 * ((n - 1) & 1), 7 * (((n - 1) >> 1) & 1), 7 * (((n - 1) >> 2) & 1)};
            const double expected = program.eval_selected(selected, world(scene.jobs()[j], p));
            const double actual = double(gpu.texels[scene.physical_offset(j, p)]) / 32767 * band;
            const double error = std::abs(actual - expected);
            if (!(error <= 1e-4 + double(band) / 65534))
                throw std::runtime_error("Concept GPU/CPU SDF mismatch at job " + std::to_string(j));
            maximum = std::max(maximum, error); ++count;
        }
    }
    const auto samples = probes();
    for (uint32_t i = 0; i < samples.size(); ++i) {
        const auto& p = samples[i]; double expected = 0;
        for (uint32_t c = 0; c < 8; ++c) {
            Index local{}; double weight = 1;
            for (uint32_t a = 0; a < 3; ++a) {
                const auto lo = static_cast<uint32_t>(p.local[a]), upper = (c >> a) & 1;
                local[a] = lo + upper; const double f = p.local[a] - float(lo);
                weight *= upper ? f : 1 - f;
            }
            expected += weight * double(gpu.texels[scene.physical_offset(p.job_index, local)]) / 32767 * band;
        }
        if (!(std::abs(gpu.samples[i] - expected) <= 2e-5))
            throw std::runtime_error("Concept hardware interpolation mismatch");
    }
    std::printf("CONCEPT_GPU_VERIFY checks=%u samples=%zu max_error_mm=%.9g\n", count, samples.size(), maximum);
    return maximum;
}
void dump_raw(const std::filesystem::path& path, std::span<const int16_t> data) {
    static_assert(std::endian::native == std::endian::little);
    auto raw = output(path, true);
    raw.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size_bytes()));
}
} // namespace

int main(int argc, char** argv) {
    try {
        ConceptLevel level = ConceptLevel::Blockout;
        std::filesystem::path dir;
        bool cpu_only = false, cpu_field = false, moved = false;
        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "--cpu-only") cpu_only = true;
            else if (arg == "--cpu-field") { cpu_only = true; cpu_field = true; }
            else if (arg == "--moved") moved = true;
            else if (arg == "--dump" && i + 1 < argc) dir = argv[++i];
            else if (arg == "--level" && i + 1 < argc) {
                const std::string name = argv[++i];
                if (name == "blockout") level = ConceptLevel::Blockout;
                else if (name == "detailed") level = ConceptLevel::Detailed;
                else if (name == "stress") level = ConceptLevel::Stress;
                else throw std::invalid_argument("Unknown concept level");
            } else throw std::invalid_argument("Usage: concept_scene_bench --level blockout|detailed|stress --dump DIR [--cpu-only|--cpu-field] [--moved]");
        }
        if (dir.empty()) throw std::invalid_argument("A result directory is required");
        std::filesystem::create_directories(dir);
        const std::string run_id = std::to_string(std::chrono::system_clock::now().time_since_epoch().count());
        {
            auto status = output(dir / "run-status.json");
            status << "{\"run_id\":" << std::quoted(run_id) << ",\"phase\":\"preparing\"}\n";
        }
        // Повторный CPU-only или аварийный запуск не должен унаследовать старый
        // GPU PASS и связать предыдущий atlas с новым положением детали.
        for (const char* name : {"atlas.i16", "cpu-atlas.i16", "gpu-status.json", "cpu-field.json",
                                 "scene.json", "programs.csv"})
            std::filesystem::remove(dir / name);
        auto fixture = make_concept_scene(level);
        if (moved) {
            for (unsigned a = 0; a < 3; ++a)
                fixture.edits.at(fixture.movable_edit).transform.position[a] += fixture.move_delta[a];
            // Эта семантическая проба обозначает центр самой ручки. После сдвига
            // старый центр попадает на грань; остальные пробы остаются мировыми.
            for (auto& probe : fixture.probes) if (probe.name == "service_pull_tab_center")
                for (unsigned a = 0; a < 3; ++a) probe.point[a] += fixture.move_delta[a];
        }
        const auto start = Clock::now();
        const sdf::BrickProgram program(fixture.edits, fixture.instructions, band);
        const auto scene = sdf::ResidentRenderScene::prepare(program, 1, placements(), extent, probes());
        const auto stats = preflight(fixture, program, scene, ms(start));
        manifest(dir, fixture, program, scene, stats, moved, run_id);
        std::printf("CONCEPT_PREFLIGHT level=%d edits=%zu instructions=%zu selected_min=%u median=%u p95=%u max=%u packed_bytes=%zu input_limit=%zu evaluation_band=%.9g prepare_cpu_ms=%.9g checks=%u error=%.9g\n",
                    int(level), fixture.edits.size(), fixture.instructions.size(), stats.min, stats.median,
                    stats.p95, stats.max, scene.bake().bytes.size(), input_limit, program.evaluation_band(),
                    stats.prepare_ms, stats.cpu_checks, stats.cpu_max_error);
        std::fflush(stdout);
        if (cpu_field) {
            const auto field_start = Clock::now();
            std::vector<int16_t> raw(size_t(extent[0]) * extent[1] * extent[2]);
            for (uint32_t j = 0; j < job_count; ++j) {
                const auto selected = instructions(scene, j);
                for (uint32_t n = 0; n < 512; ++n) {
                    const auto local = xyz(n, {8, 8, 8});
                    const float d = program.eval_selected(selected, world(scene.jobs()[j], local));
                    if (!std::isfinite(d)) throw std::runtime_error("Nonfinite concept CPU field");
                    raw[scene.physical_offset(j, local)] =
                        int16_t(std::lround(std::clamp(d / band, -1.0f, 1.0f) * 32767));
                }
            }
            const auto cert = scene.certify(raw);
            dump_raw(dir / "cpu-atlas.i16", raw);
            auto status = output(dir / "cpu-field.json");
            status << "{\"run_id\":" << std::quoted(run_id)
                   << ",\"source\":\"native CPU eval_selected\",\"field_cpu_ms\":" << ms(field_start)
                   << ",\"shared_node_pairs\":" << cert.shared_node_pairs() << ",\"pass\":true}\n";
        }
        if (cpu_only) {
            auto status = output(dir / "run-status.json");
            status << "{\"run_id\":" << std::quoted(run_id) << ",\"phase\":\"cpu_complete\"}\n";
            std::printf("CONCEPT_CPU_PASS\n"); return 0;
        }
        if (scene.bake().bytes.size() > input_limit) {
            auto status = output(dir / "gpu-status.json");
            status << "{\"run_id\":" << std::quoted(run_id)
                   << ",\"executed\":false,\"reason\":\"ATLAS_INPUT_LIMIT\",\"bytes\":" << scene.bake().bytes.size()
                   << ",\"limit\":" << input_limit << ",\"pass\":false}\n";
            std::printf("CONCEPT_GPU_NOT_RUN reason=ATLAS_INPUT_LIMIT\n");
            return 4;
        }
        const int result = run_guarded_bench([&](BenchGpuBudget& budget) {
            const auto constants = std::bit_cast<std::array<uint32_t, 8>>(scene.bake().constants);
            auto gpu = atlas_texture_readback(budget, s4_atlas_bake_bytecode, s4_atlas_sample_bytecode,
                scene.bake().bytes, constants, extent, job_count, uint32_t(probes().size()));
            const auto cert = scene.certify(gpu.texels);
            const double error = verify_gpu(program, scene, gpu);
            std::array<uint32_t, 3> signs{};
            for (const auto& entry : cert.summaries()) ++signs[uint32_t(entry.sign)];
            dump_raw(dir / "atlas.i16", gpu.texels);
            auto status = output(dir / "gpu-status.json");
            status << "{\"run_id\":" << std::quoted(run_id)
                   << ",\"executed\":true,\"pass\":true,\"measured_repeats\":1,\"bake_gpu_ms\":" << gpu.bake_gpu_ms
                   << ",\"sample_gpu_ms\":" << gpu.sample_gpu_ms << ",\"max_error_mm\":" << error
                   << ",\"shared_node_pairs\":" << cert.shared_node_pairs() << ",\"classes\":{\"MayContainRoot\":"
                   << signs[0] << ",\"StrictPositive\":" << signs[1] << ",\"StrictNegative\":" << signs[2] << "}}\n";
            std::printf("CONCEPT_GPU_PASS bake_gpu_ms=%.9g positive=%u negative=%u mixed=%u seams=%llu\n",
                        gpu.bake_gpu_ms, signs[1], signs[2], signs[0], static_cast<unsigned long long>(cert.shared_node_pairs()));
            return 0;
        });
        if (result) {
            auto status = output(dir / "gpu-status.json");
            status << "{\"run_id\":" << std::quoted(run_id)
                   << ",\"executed\":true,\"pass\":false,\"exit_code\":" << result
                   << ",\"reason\":\"see raw run log; no successful readback\"}\n";
        }
        auto run_status = output(dir / "run-status.json");
        run_status << "{\"run_id\":" << std::quoted(run_id) << ",\"phase\":\""
                   << (result == 0 ? "gpu_complete" : "gpu_failed") << "\"}\n";
        return result;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "CONCEPT_FAIL %s\n", e.what());
        return 1;
    }
}
