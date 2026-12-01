#include "bench_d3d12.h"
#include "compute_readback.h"
#include "camera_event_bytecode.h"
#include "camera_event_fixture.h"

#include <algorithm>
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
using namespace camera_event_fixture;
struct Input { uint32_t a[4], b[4]; };
static_assert(sizeof(Input) == 32);

int run(BenchGpuBudget& budget, const std::filesystem::path& output) {
    const uint32_t count = uint32_t(std::size(camera_event_cases));
    std::vector<Input> inputs(count);
    std::vector<std::array<uint32_t, 16>> cpu(count);
    for (uint32_t i = 0; i < count; ++i) {
        const auto& test = camera_event_cases[i];
        std::copy(std::begin(test.a), std::end(test.a), inputs[i].a);
        std::copy(std::begin(test.b), std::end(test.b), inputs[i].b);
        cpu[i] = cpu_packet(test, i);
        if (!verify(test, cpu[i], i)) {
            std::fprintf(stderr, "CAMERA_EVENT_CPU_FAIL case=%s\n", test.name);
            return 1;
        }
    }
    auto device = bench_d3d12::hardware_device();
    bench_d3d12::require_double_precision(device.Get());
    std::vector<float> output_words(size_t(count) * 16);
    const std::array constants{count};
    const double gpu_ms = 1000 * compute_readback(budget, camera_event_bytecode,
        std::as_bytes(std::span(inputs)), output_words, constants, count, 4);
    std::ofstream json;
    if (!output.empty()) {
        if (!output.parent_path().empty()) std::filesystem::create_directories(output.parent_path());
        json.exceptions(std::ios::badbit | std::ios::failbit);
        json.open(output); json.imbue(std::locale::classic());
        json << std::setprecision(17) << "{\"gpu_ms\":" << gpu_ms << ",\"cases\":[\n";
    }
    uint32_t failed = 0, parity_failed = 0, valid = 0, ties = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const auto& test = camera_event_cases[i];
        std::array<uint32_t, 16> packet{};
        for (uint32_t word = 0; word < 16; ++word)
            packet[word] = std::bit_cast<uint32_t>(output_words[size_t(i) * 16 + word]);
        const bool pass = verify(test, packet, i);
        const bool parity = packet == cpu[i];
        failed += !pass; parity_failed += !parity;
        valid += packet[0] == 1;
        ties += packet[0] == 1 && packet[1] == 0;
        if (!pass || !parity) std::fprintf(stderr, "CAMERA_EVENT_FAIL case=%s valid=%u order=%d expected=%u/%d\n",
            test.name, packet[0], std::bit_cast<int32_t>(packet[1]), test.expected_valid, test.expected_order);
        if (json.is_open()) {
            if (i) json << ",\n";
            json << "{\"name\":\"" << test.name << "\",\"valid\":" << packet[0]
                 << ",\"order\":" << std::bit_cast<int32_t>(packet[1])
                 << ",\"pass\":" << (pass ? "true" : "false") << ",\"parity\":" << (parity ? "true" : "false")
                 << ",\"packet\":[";
            for (uint32_t word = 0; word < 16; ++word) { if (word) json << ','; json << packet[word]; }
            json << "]}";
        }
    }
    if (json.is_open()) json << "\n],\"failed\":" << failed << ",\"parity_failed\":" << parity_failed
        << ",\"valid\":" << valid << ",\"ties\":" << ties << ",\"invalid\":" << count - valid << "}\n";
    std::printf("CAMERA_EVENT_SUMMARY cases=%u failed=%u parity_failed=%u valid=%u ties=%u invalid=%u gpu_ms=%.9g\n",
        count, failed, parity_failed, valid, ties, count - valid, gpu_ms);
    return failed || parity_failed ? 1 : 0;
}
}

int main(int argc, char** argv) {
    std::filesystem::path output;
    if (argc == 3 && std::string_view(argv[1]) == "--json") output = argv[2];
    else if (argc != 1) { std::fprintf(stderr, "Usage: camera_event_bench [--json PATH]\n"); return 1; }
    return run_guarded_bench([&](BenchGpuBudget& budget) { return run(budget, output); });
}
