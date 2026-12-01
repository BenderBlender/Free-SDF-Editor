#include "bench_d3d12.h"
#include "compute_readback.h"
#include "camera_dda_bytecode.h"
#include "camera_dda_fixture.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <locale>
#include <stdexcept>
#include <string_view>

namespace {
using namespace camera_dda_fixture;

void words_json(std::ostream& out, std::span<const uint32_t> words) {
    out << '[';
    for (size_t i = 0; i < words.size(); ++i) { if (i) out << ','; out << words[i]; }
    out << ']';
}

int run(BenchGpuBudget& budget, const std::filesystem::path& output) {
    const uint32_t count = uint32_t(std::size(camera_dda_cases));
    const size_t output_count = size_t(count) * packet_words;
    if (count == 0 || output_count > (2 * 1024 * 1024) / sizeof(uint32_t))
        throw std::runtime_error("Camera DDA fixture exceeds readback budget");
    std::vector<Input> inputs;
    std::vector<std::vector<uint32_t>> cpu;
    uint32_t cpu_failed = 0;
    for (uint32_t i = 0; i < count; ++i) {
        inputs.push_back(input(camera_dda_cases[i]));
        cpu.push_back(cpu_packet(camera_dda_cases[i], i));
        if (!verify(camera_dda_cases[i], cpu.back(), i)) {
            ++cpu_failed;
            std::fprintf(stderr, "CAMERA_DDA_CPU_FAIL case=%s\n", camera_dda_cases[i].name);
        }
    }
    std::vector<uint32_t> gpu(output_count);
    bool gpu_executed = false;
    double gpu_ms = 0;
    uint32_t gpu_failed = 0, parity_failed = 0;
    if (cpu_failed == 0) {
        auto device = bench_d3d12::hardware_device();
        bench_d3d12::require_double_precision(device.Get());
        std::vector<float> readback(output_count);
        const std::array constants{count, camera_dda_trace_capacity};
        // По одной группе: сложность exact predicate не скрываем увеличением
        // аппаратного batch/wall budget или параллельными процессами.
        gpu_ms = 1000 * compute_readback(budget, camera_dda_bytecode,
            std::as_bytes(std::span(inputs)), readback, constants, count, 1);
        gpu_executed = true;
        for (size_t i = 0; i < output_count; ++i) gpu[i] = std::bit_cast<uint32_t>(readback[i]);
        for (uint32_t i = 0; i < count; ++i) {
            const auto actual = std::span(gpu).subspan(size_t(i) * packet_words, packet_words);
            const bool pass = verify(camera_dda_cases[i], actual, i);
            const bool parity = std::equal(actual.begin(), actual.end(), cpu[i].begin());
            gpu_failed += !pass; parity_failed += !parity;
            if (!pass || !parity)
                std::fprintf(stderr, "CAMERA_DDA_GPU_FAIL case=%s pass=%u parity=%u\n",
                    camera_dda_cases[i].name, unsigned(pass), unsigned(parity));
        }
    }
    if (!output.empty()) {
        if (!output.parent_path().empty()) std::filesystem::create_directories(output.parent_path());
        std::ofstream out(output);
        out.exceptions(std::ios::badbit | std::ios::failbit);
        out.imbue(std::locale::classic());
        out << std::setprecision(17) << "{\"schema\":1,\"gpu_executed\":"
            << (gpu_executed ? "true" : "false") << ",\"gpu_ms\":";
        if (gpu_executed) out << gpu_ms; else out << "null";
        out << ",\"trace_capacity\":" << camera_dda_trace_capacity
            << ",\"packet_words\":" << packet_words << ",\"cases\":[";
        for (uint32_t i = 0; i < count; ++i) {
            if (i) out << ',';
            out << "{\"name\":" << std::quoted(camera_dda_cases[i].name) << ",\"input\":";
            words_json(out, inputs[i]);
            out << ",\"cpu\":"; words_json(out, cpu[i]);
            out << ",\"gpu\":";
            if (gpu_executed) words_json(out, std::span(gpu).subspan(size_t(i) * packet_words, packet_words));
            else out << "null";
            out << '}';
        }
        out << "],\"summary\":{\"cases\":" << count << ",\"cpu_failed\":" << cpu_failed
            << ",\"gpu_failed\":" << gpu_failed << ",\"parity_failed\":" << parity_failed << "}}\n";
    }
    std::printf("CAMERA_DDA_SUMMARY cases=%u segments=%zu cpu_failed=%u gpu_executed=%u gpu_failed=%u parity_failed=%u gpu_ms=%.9g\n",
        count, std::size(camera_dda_expected_segments), cpu_failed, unsigned(gpu_executed), gpu_failed, parity_failed, gpu_ms);
    return cpu_failed || gpu_failed || parity_failed ? 1 : 0;
}
}

int main(int argc, char** argv) {
    std::filesystem::path output;
    if (argc == 3 && std::string_view(argv[1]) == "--json") output = argv[2];
    else if (argc != 1) {
        std::fprintf(stderr, "Usage: camera_dda_bench [--json PATH]\n");
        return 1;
    }
    return run_guarded_bench([&](BenchGpuBudget& budget) { return run(budget, output); });
}
