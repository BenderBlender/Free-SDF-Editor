#include "oracle_atlas_fixture.h"
#include "atlas_texture_readback.h"
#include "s4_atlas_bake_bytecode.h"
#include "s4_atlas_sample_bytecode.h"
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <locale>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
constexpr size_t measured_repeats = 3;
constexpr double limit_ms = 50;
int run(BenchGpuBudget& budget, const std::filesystem::path& dump_directory) {
    auto fixture = make_oracle_atlas_fixture();
    const auto& prepared = fixture.prepared();
    const auto& packed = fixture.packed_bake();
    const uint32_t jobs = fixture.job_count();
    const uint32_t texel_count = fixture.texel_count();
    const double pack_cpu_ms = fixture.preparation_cpu_ms();
    fixture.print_layout(pack_cpu_ms);
    const auto constants = std::bit_cast<std::array<uint32_t, 8>>(packed.constants);
    std::printf("S4_ORACLE_BAKE_TIMING scope=bake_dispatch warmup=excluded workload=oracle_s2_1000 spacing_mm=1 cpu_pack_includes_bvh=yes device_setup_upload_readback=outside_gpu_timestamp\n");
    std::vector<int16_t> first_texels;
    std::optional<sdf::CertifiedRenderScene> certified;
    std::array<uint32_t, 3> sign_counts{};
    double certify_cpu_ms = 0;
    std::array<double, measured_repeats> timings{};
    double selected_error = 0, double_error = 0, probe_error = 0, verify_cpu_ms = 0;
    for (size_t repeat = 0; repeat <= timings.size(); ++repeat) {
        auto atlas = atlas_texture_readback(budget, s4_atlas_bake_bytecode, s4_atlas_sample_bytecode, packed.bytes, constants,
                                            prepared.atlas_extent(), jobs, packed.constants.sample_count);
        if (!std::isfinite(atlas.bake_gpu_ms) || atlas.bake_gpu_ms < 0 || atlas.texels.size() != texel_count || atlas.samples.size() != fixture.probes().size())
            throw std::runtime_error("Unexpected Oracle atlas GPU timing or readback dimensions");
        std::printf("S4_ORACLE_BAKE_REPEAT repeat=%zu phase=%s bake_gpu_ms=%.9g\n", repeat, repeat == 0 ? "warmup" : "measured", atlas.bake_gpu_ms);
        std::fflush(stdout);
        probe_error = std::max(probe_error, fixture.verify_probes(atlas));
        if (repeat == 0) {
            const auto verify_start = Clock::now();
            selected_error = fixture.verify_selected(atlas.texels);
            double_error = fixture.verify_double(atlas.texels);
            verify_cpu_ms = std::chrono::duration<double, std::milli>(Clock::now() - verify_start).count();
            const auto certify_start = Clock::now();
            certified.emplace(prepared.certify(atlas.texels));
            certify_cpu_ms = std::chrono::duration<double, std::milli>(Clock::now() - certify_start).count();
            if (!certified->belongs_to(prepared) || certified->unused_nodes() != 0) throw std::runtime_error("Resident certificate ownership mismatch");
            for (uint32_t job = 0; job < jobs; ++job) {
                if (prepared.lookup(fixture.placements()[job].brick) != job) throw std::runtime_error("Resident logical lookup changed the job order");
                int16_t minimum = 32767, maximum = -32767;
                for (uint32_t z = 0; z < 8; ++z) for (uint32_t y = 0; y < 8; ++y) for (uint32_t x = 0; x < 8; ++x) {
                    const std::array<uint32_t, 3> local{x, y, z};
                    const size_t old_offset = fixture.legacy_physical_offset(job, local);
                    if (prepared.physical_offset(job, local) != old_offset) throw std::runtime_error("Resident atlas node address changed");
                    minimum = std::min(minimum, atlas.texels[old_offset]); maximum = std::max(maximum, atlas.texels[old_offset]);
                }
                const auto expected = minimum > 0 ? sdf::RenderBrickSign::StrictPositive : maximum < 0 ? sdf::RenderBrickSign::StrictNegative : sdf::RenderBrickSign::MayContainRoot;
                const auto& summary = certified->summaries()[job];
                if (summary.minimum != minimum || summary.maximum != maximum || summary.sign != expected) throw std::runtime_error("Resident min/max certificate differs from direct raw scan");
                ++sign_counts[static_cast<size_t>(summary.sign)];
            }
            first_texels = std::move(atlas.texels);
        } else {
            if (atlas.texels != first_texels) throw std::runtime_error("Oracle atlas codes changed between repeats");
            timings[repeat - 1] = atlas.bake_gpu_ms;
        }
    }
    std::sort(timings.begin(), timings.end());
    const auto& stats = fixture.validation();
    std::printf("S4_ORACLE_BAKE_SUMMARY measured=%zu min_gpu_ms=%.9g median_gpu_ms=%.9g max_gpu_ms=%.9g limit_ms=%.9g verify_cpu_ms=%.9g selected_checks=%llu double_checks=%llu probes=%zu max_selected_error_mm=%.9g max_double_error_mm=%.9g max_probe_error_mm=%.9g\n",
        timings.size(),timings.front(),timings[timings.size()/2],timings.back(),limit_ms,verify_cpu_ms,
        static_cast<unsigned long long>(stats.selected_checks),static_cast<unsigned long long>(stats.double_checks),fixture.probes().size(),
        selected_error,double_error,probe_error);
    if (timings.back() >= limit_ms) return 1;
    std::printf("S5_RESIDENT_SUMMARY jobs=%u occupied_nodes=%u positive=%u negative=%u may_contain_root=%u shared_node_pairs=%llu unused_nodes=%llu prepare_cpu_ms=%.9g certify_cpu_ms=%.9g result=PASS\n",
        jobs,texel_count,sign_counts[1],sign_counts[2],sign_counts[0],static_cast<unsigned long long>(certified->shared_node_pairs()),
        static_cast<unsigned long long>(certified->unused_nodes()),pack_cpu_ms,certify_cpu_ms);
    if (!dump_directory.empty()) {
        fixture.dump(dump_directory, first_texels);
        std::ofstream metadata(dump_directory / "resident-scene.json");
        metadata.exceptions(std::ios::badbit | std::ios::failbit); metadata.imbue(std::locale::classic()); metadata << std::setprecision(17);
        metadata << "{\"jobs\":" << jobs << ",\"occupied_nodes\":" << texel_count << ",\"classes\":{\"StrictPositive\":" << sign_counts[1] << ",\"StrictNegative\":" << sign_counts[2] << ",\"MayContainRoot\":" << sign_counts[0] << "},\"shared_node_pairs\":" << certified->shared_node_pairs() << ",\"unused_nodes\":" << certified->unused_nodes() << ",\"prepare_cpu_ms\":" << pack_cpu_ms << ",\"certify_cpu_ms\":" << certify_cpu_ms << ",\"bake_median_gpu_ms\":" << timings[timings.size()/2] << ",\"summaries\":[\n";
        for (uint32_t job=0;job<jobs;++job) { if(job) metadata << ",\n"; const auto& q=certified->summaries()[job]; const auto& pl=fixture.placements()[job]; metadata << "{\"job\":"<<job<<",\"brick\":["<<pl.brick[0]<<','<<pl.brick[1]<<','<<pl.brick[2]<<"],\"min\":"<<q.minimum<<",\"max\":"<<q.maximum<<",\"sign\":"<<static_cast<uint32_t>(q.sign)<<'}'; }
        metadata << "\n],\"pass\":true}\n"; metadata.close();
        std::printf("S4_ORACLE_BAKE_DUMP texels=%zu jobs=%u\n", first_texels.size(), jobs);
    }
    return 0;
}
} // namespace

int main(int argc, char** argv) {
    std::filesystem::path dump_directory;
    if (argc == 3 && std::string_view(argv[1]) == "--dump" && *argv[2] &&
        !std::string_view(argv[2]).starts_with("--")) {
        dump_directory = argv[2];
    } else if (argc != 1) {
        std::fprintf(stderr, "Usage: atlas_oracle_bake_bench [--dump DIR]\n");
        return 1;
    }
    const int result = run_guarded_bench([&](BenchGpuBudget& budget) { return run(budget, dump_directory); });
    std::printf("S4_ORACLE_BAKE_%s\n", result == 0 ? "PASS" : "FAIL");
    return result;
}
