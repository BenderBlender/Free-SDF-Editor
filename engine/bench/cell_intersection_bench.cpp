#include "bench_d3d12.h"
#include "compute_readback.h"
#include "cell_intersection_bytecode.h"
#include "../shaders/cell_intersection.hlsli"

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <locale>
#include <span>
#include <string_view>
#include <vector>

namespace {
struct CellCase {
    const char* name;
    int32_t nodes[8];
    uint32_t a_bits[3], b_bits[3];
    uint32_t tau_power, expected_kind, root_count;
    double first_lo, first_hi;
    bool must_resolve;
};
#include "cell_cases.inc"

struct Input {
    int32_t nodes[8];
    uint32_t a_bits[3], b_bits[3], tau_power, reserved;
};
static_assert(sizeof(Input) == 64);

double decode_double(float lo, float hi) {
    uint64_t bits = std::bit_cast<uint32_t>(lo);
    bits |= uint64_t(std::bit_cast<uint32_t>(hi)) << 32;
    return std::bit_cast<double>(bits);
}

bool verify(const CellCase& test, const CellHit& hit) {
    if (hit.status > 4 || hit.visited > 1024 || hit.depth > 48 ||
        !std::isfinite(hit.lo) || !std::isfinite(hit.hi)) return false;
    if (test.expected_kind == 2) return hit.status == 4;
    if (test.expected_kind == 1) return hit.status == 2;
    if (hit.status == 4 || hit.status == 2) return false;
    if (hit.status == 3) return !test.must_resolve;
    if (hit.status == 0) return test.root_count == 0;
    // Независимый Sturm-эталон задаёт внешнюю double-скобку первого корня.
    // Нужна именно первая поверхность; малый остаток поля здесь не проверка.
    return test.root_count > 0 && hit.lo >= 0 && hit.hi <= 1 && hit.lo <= hit.hi &&
        hit.lo <= test.first_lo && hit.hi >= test.first_hi &&
        hit.hi - hit.lo <= std::ldexp(1.0, -int(test.tau_power));
}

int run(BenchGpuBudget& budget, const std::filesystem::path& output) {
    const size_t count = std::size(cell_cases);
    std::vector<Input> inputs(count);
    std::vector<CellHit> cpu(count);
    for (size_t i = 0; i < count; ++i) {
        const auto& test = cell_cases[i];
        auto& input = inputs[i];
        std::copy(std::begin(test.nodes), std::end(test.nodes), input.nodes);
        std::copy(std::begin(test.a_bits), std::end(test.a_bits), input.a_bits);
        std::copy(std::begin(test.b_bits), std::end(test.b_bits), input.b_bits);
        input.tau_power = test.tau_power;
        cpu[i] = cell_first_hit(input.nodes, input.a_bits, input.b_bits, input.tau_power);
        if (!verify(test, cpu[i])) {
            std::fprintf(stderr, "CELL_CPU_FAIL case=%s status=%u bracket=[%.17g,%.17g] expected=[%.17g,%.17g]\n",
                         test.name, cpu[i].status, cpu[i].lo, cpu[i].hi, test.first_lo, test.first_hi);
            return 1;
        }
    }
    auto device = bench_d3d12::hardware_device();
    bench_d3d12::require_double_precision(device.Get());
    std::vector<float> words(count * 8);
    const std::array constants{uint32_t(count)};
    double gpu_seconds = compute_readback(budget, cell_intersection_bytecode,
        std::as_bytes(std::span(inputs)), words, constants, uint32_t(count), 4);
    std::array<uint32_t, 5> statuses{};
    uint32_t failed = 0, parity_failed = 0, visited = 0, max_visited = 0;
    std::ofstream json;
    if (!output.empty()) {
        if (!output.parent_path().empty()) std::filesystem::create_directories(output.parent_path());
        json.exceptions(std::ios::badbit | std::ios::failbit);
        json.open(output);
        json.imbue(std::locale::classic()); json << std::setprecision(17);
        json << "{\"gpu_ms\":" << gpu_seconds * 1000 << ",\"cases\":[\n";
    }
    for (size_t i = 0; i < count; ++i) {
        const auto& test = cell_cases[i];
        CellHit hit{};
        hit.status = std::bit_cast<uint32_t>(words[i * 8]);
        hit.reason = std::bit_cast<uint32_t>(words[i * 8 + 1]);
        hit.lo = decode_double(words[i * 8 + 2], words[i * 8 + 3]);
        hit.hi = decode_double(words[i * 8 + 4], words[i * 8 + 5]);
        hit.visited = std::bit_cast<uint32_t>(words[i * 8 + 6]);
        hit.depth = std::bit_cast<uint32_t>(words[i * 8 + 7]);
        const bool valid = verify(test, hit);
        const bool parity = hit.status == cpu[i].status && hit.reason == cpu[i].reason &&
            hit.lo == cpu[i].lo && hit.hi == cpu[i].hi &&
            hit.visited == cpu[i].visited && hit.depth == cpu[i].depth;
        failed += !valid; parity_failed += !parity;
        if (hit.status <= 4) ++statuses[hit.status];
        visited += hit.visited; max_visited = std::max(max_visited, hit.visited);
        if (!valid || !parity || i < 32) std::printf(
            "CELL_CASE name=%s status=%u reason=%u bracket=[%.17g,%.17g] nodes=%u result=%s parity=%s\n",
            test.name, hit.status, hit.reason, hit.lo, hit.hi, hit.visited,
            valid ? "PASS" : "FAIL", parity ? "PASS" : "FAIL");
        if (json.is_open()) {
            if (i) json << ",\n";
            json << "{\"name\":\"" << test.name << "\",\"status\":" << hit.status
                << ",\"reason\":" << hit.reason << ",\"lo\":" << hit.lo << ",\"hi\":" << hit.hi
                << ",\"visited\":" << hit.visited << ",\"depth\":" << hit.depth
                << ",\"pass\":" << (valid ? "true" : "false")
                << ",\"parity\":" << (parity ? "true" : "false") << '}';
        }
    }
    if (json.is_open()) json << "\n],\"failed\":" << failed << ",\"parity_failed\":" << parity_failed
        << ",\"statuses\":[" << statuses[0] << ',' << statuses[1] << ',' << statuses[2] << ','
        << statuses[3] << ',' << statuses[4] << "]}\n";
    std::printf("CELL_SUMMARY cases=%zu failed=%u parity_failed=%u miss=%u hit=%u coincident=%u unresolved=%u invalid=%u "
                "visited=%u max_visited=%u gpu_ms=%.9g\n", count, failed, parity_failed,
                statuses[0], statuses[1], statuses[2], statuses[3], statuses[4], visited, max_visited, gpu_seconds * 1000);
    return failed || parity_failed ? 1 : 0;
}
}

int main(int argc, char** argv) {
    std::filesystem::path output;
    if (argc == 3 && std::string_view(argv[1]) == "--json") output = argv[2];
    else if (argc != 1) { std::fprintf(stderr, "Usage: cell_intersection_bench [--json PATH]\n"); return 1; }
    return run_guarded_bench([&](BenchGpuBudget& budget) { return run(budget, output); });
}
