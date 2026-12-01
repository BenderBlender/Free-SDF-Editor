#include "bench_d3d12.h"
#include "compute_readback.h"
#include "camera_cell_bytecode.h"
#include "camera_cell_fixture.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <locale>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using namespace camera_cell_fixture;

void words_json(std::ostream& out, std::span<const uint32_t> words) {
    out << '[';
    for (size_t i = 0; i < words.size(); ++i) { if (i) out << ','; out << words[i]; }
    out << ']';
}
void expected_json(std::ostream& out, const CameraCellCase& test) {
    out << "{\"kind\":" << test.expected_kind
        << ",\"must_resolve\":" << (test.must_resolve ? "true" : "false")
        << ",\"must_report_provenance\":" << (test.must_report_provenance ? "true" : "false")
        << ",\"zero_faces\":" << test.zero_faces
        << ",\"certified_zero_controls\":" << test.certified_zero_controls
        << ",\"provenance\":" << test.expected_provenance << '}';
}

int run(BenchGpuBudget& budget, const std::filesystem::path& output, bool cpu_only) {
    const auto started = std::chrono::steady_clock::now();
    auto phase = [&](const char* name) {
        const double ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - started).count();
        // Watchdog завершает процесс без flush stdout: stderr сохраняет
        // последнюю достигнутую фазу, не изменяя область или бюджет проверки.
        std::fprintf(stderr, "CAMERA_CELL_PHASE %s elapsed_ms=%.3f\n", name, ms);
        std::fflush(stderr);
    };
    phase("cpu_begin");
    const uint32_t ray_count = uint32_t(std::size(camera_cell_cases));
    const uint32_t mul_count = uint32_t(std::size(camera_cell_mul_cases));
    const uint32_t total = ray_count + mul_count;
    const size_t output_count = size_t(total) * camera_cell_packet_words;
    if (ray_count == 0 || mul_count == 0 || output_count > (2 * 1024 * 1024) / sizeof(uint32_t))
        throw std::runtime_error("Camera cell fixture exceeds readback budget");

    std::vector<Input> inputs;
    std::vector<Packet> cpu(total);
    inputs.reserve(total);
    uint32_t cpu_failed = 0;
    for (uint32_t i = 0; i < ray_count; ++i) {
        inputs.push_back(input(camera_cell_cases[i]));
        cpu[i] = cpu_packet(camera_cell_cases[i], i);
        if (!verify(camera_cell_cases[i], cpu[i], i)) {
            ++cpu_failed;
            std::fprintf(stderr, "CAMERA_CELL_CPU_FAIL case=%s\n", camera_cell_cases[i].name);
        }
    }
    for (uint32_t i = 0; i < mul_count; ++i) {
        const uint32_t index = ray_count + i;
        inputs.push_back(input(camera_cell_mul_cases[i]));
        cpu[index] = cpu_packet(camera_cell_mul_cases[i], i);
        if (!verify(camera_cell_mul_cases[i], cpu[index], i)) {
            ++cpu_failed;
            std::fprintf(stderr, "CAMERA_CELL_MUL_CPU_FAIL case=%s\n", camera_cell_mul_cases[i].name);
        }
    }

    phase("cpu_complete");
    std::vector<uint32_t> gpu(output_count);
    bool gpu_executed = false;
    double gpu_ms = 0;
    uint32_t gpu_failed = 0, parity_failed = 0;
    if (cpu_failed == 0 && !cpu_only) {
        auto device = bench_d3d12::hardware_device();
        bench_d3d12::require_double_precision(device.Get());
        phase("fp64_device_ready");
        std::vector<float> readback(output_count);
        const std::array constants{total, camera_cell_packet_words};
        // Один thread на запись; число dispatch-групп не превышает guarded batch=1.
        gpu_ms = 1000 * compute_readback(budget, camera_cell_bytecode,
            std::as_bytes(std::span(inputs)), readback, constants, total, 1);
        phase("compute_readback_complete");
        gpu_executed = true;
        for (size_t i = 0; i < output_count; ++i) gpu[i] = std::bit_cast<uint32_t>(readback[i]);
        for (uint32_t i = 0; i < ray_count; ++i) {
            const auto actual = std::span(gpu).subspan(size_t(i) * camera_cell_packet_words,
                                                        camera_cell_packet_words);
            const bool pass = verify(camera_cell_cases[i], actual, i);
            const bool parity = std::equal(actual.begin(), actual.end(), cpu[i].begin());
            gpu_failed += !pass; parity_failed += !parity;
            if (!pass || !parity) std::fprintf(stderr,
                "CAMERA_CELL_GPU_FAIL case=%s pass=%u parity=%u\n",
                camera_cell_cases[i].name, unsigned(pass), unsigned(parity));
        }
        for (uint32_t i = 0; i < mul_count; ++i) {
            const uint32_t index = ray_count + i;
            const auto actual = std::span(gpu).subspan(size_t(index) * camera_cell_packet_words,
                                                        camera_cell_packet_words);
            const bool pass = verify(camera_cell_mul_cases[i], actual, i);
            const bool parity = std::equal(actual.begin(), actual.end(), cpu[index].begin());
            gpu_failed += !pass; parity_failed += !parity;
            if (!pass || !parity) std::fprintf(stderr,
                "CAMERA_CELL_MUL_GPU_FAIL case=%s pass=%u parity=%u\n",
                camera_cell_mul_cases[i].name, unsigned(pass), unsigned(parity));
        }
    }

    phase(gpu_executed ? "gpu_verification_complete" : "gpu_not_executed");
    if (!output.empty()) {
        if (!output.parent_path().empty()) std::filesystem::create_directories(output.parent_path());
        std::ofstream out(output);
        out.exceptions(std::ios::badbit | std::ios::failbit);
        out.imbue(std::locale::classic());
        out << std::setprecision(17) << "{\"schema\":1,\"gpu_executed\":"
            << (gpu_executed ? "true" : "false") << ",\"gpu_ms\":";
        if (gpu_executed) out << gpu_ms; else out << "null";
        out << ",\"input_words\":" << camera_cell_input_words
            << ",\"packet_words\":" << camera_cell_packet_words
            << ",\"cases\":[";
        for (uint32_t i = 0; i < ray_count; ++i) {
            if (i) out << ',';
            out << "{\"name\":" << std::quoted(camera_cell_cases[i].name) << ",\"input\":";
            words_json(out, inputs[i]); out << ",\"expected\":";
            expected_json(out, camera_cell_cases[i]);
            out << ",\"cpu\":"; words_json(out, cpu[i]);
            out << ",\"gpu\":";
            if (gpu_executed) words_json(out, std::span(gpu).subspan(size_t(i) * camera_cell_packet_words,
                                                                         camera_cell_packet_words));
            else out << "null";
            out << ",\"parity\":";
            if (!gpu_executed) out << "null";
            else out << (std::equal(gpu.begin() + size_t(i) * camera_cell_packet_words,
                gpu.begin() + size_t(i + 1) * camera_cell_packet_words, cpu[i].begin()) ? "true" : "false");
            out << '}';
        }
        out << "],\"multiplication_cases\":[";
        for (uint32_t i = 0; i < mul_count; ++i) {
            if (i) out << ',';
            const uint32_t index = ray_count + i;
            out << "{\"name\":" << std::quoted(camera_cell_mul_cases[i].name) << ",\"input\":";
            words_json(out, inputs[index]);
            out << ",\"expected\":{\"identity_exact\":"
                << (camera_cell_mul_cases[i].identity_exact ? "true" : "false") << '}';
            out << ",\"cpu\":"; words_json(out, cpu[index]);
            out << ",\"gpu\":";
            if (gpu_executed) words_json(out, std::span(gpu).subspan(size_t(index) * camera_cell_packet_words,
                                                                         camera_cell_packet_words));
            else out << "null";
            out << ",\"parity\":";
            if (!gpu_executed) out << "null";
            else out << (std::equal(gpu.begin() + size_t(index) * camera_cell_packet_words,
                gpu.begin() + size_t(index + 1) * camera_cell_packet_words, cpu[index].begin()) ? "true" : "false");
            out << '}';
        }
        out << "],\"summary\":{\"rays\":" << ray_count
            << ",\"multiplication_cases\":" << mul_count << ",\"total_records\":" << total
            << ",\"cpu_failed\":" << cpu_failed << ",\"gpu_executed\":"
            << (gpu_executed ? "true" : "false") << ",\"gpu_failed\":" << gpu_failed
            << ",\"parity_failed\":" << parity_failed << "}}\n";
    }
    phase("dump_complete");
    std::printf("CAMERA_CELL_SUMMARY rays=%u multiplication_cases=%u records=%u cpu_failed=%u "
        "gpu_executed=%u gpu_failed=%u parity_failed=%u gpu_ms=%.9g\n",
        ray_count, mul_count, total, cpu_failed, unsigned(gpu_executed), gpu_failed, parity_failed, gpu_ms);
    return cpu_failed || gpu_failed || parity_failed ? 1 : 0;
}
}

int main(int argc, char** argv) {
    std::filesystem::path output;
    bool cpu_only = false;
    if (argc == 3 && (std::string_view(argv[1]) == "--json" ||
                      std::string_view(argv[1]) == "--cpu-json")) {
        output = argv[2];
        cpu_only = std::string_view(argv[1]) == "--cpu-json";
    }
    else if (argc != 1) {
        std::fprintf(stderr, "Usage: camera_cell_bench [--json PATH | --cpu-json PATH]\n");
        return 1;
    }
    return run_guarded_bench([&](BenchGpuBudget& budget) { return run(budget, output, cpu_only); });
}
