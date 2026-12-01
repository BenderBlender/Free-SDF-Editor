#include "bench_d3d12.h"
#include "compute_readback.h"
#include "camera_quotient_bytecode.h"
#include "camera_quotient_fixture.h"

#include <algorithm>
#include <array>
#include <bit>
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
using namespace camera_quotient_fixture;

struct Input {
    uint32_t descriptor[4];
    uint32_t seeded;
    uint32_t seed_low;
    uint32_t seed_high;
    uint32_t reserved;
};
static_assert(sizeof(Input) == 32);

using Packet = std::array<uint32_t, 12>;

struct ResultRow {
    Packet cpu{};
    Packet gpu{};
    bool cpu_pass = false;
    bool gpu_pass = false;
    bool parity = false;
};

struct Counters {
    uint32_t cases = 0;
    uint32_t exact = 0;
    uint32_t bracket = 0;
    uint32_t refusal = 0;
    std::array<uint32_t, 25> reasons{};
};

const char* reason_name(uint32_t reason) {
    switch (reason) {
    case camera_quotient_exact: return "exact";
    case camera_quotient_bracket: return "bracket";
    case camera_quotient_invalid_event: return "invalid_event";
    case camera_quotient_seed_domain: return "seed_domain";
    case camera_quotient_zero_seed: return "zero_seed";
    case camera_quotient_candidate_domain: return "candidate_domain";
    case camera_quotient_step_budget: return "step_budget";
    case camera_quotient_expansion_failure: return "expansion_failure";
    default: return "unknown";
    }
}

const char* status_name(uint32_t valid, uint32_t reason) {
    if (valid != 0) return reason == camera_quotient_exact ? "Exact" : "Bracket";
    return "Refused";
}

void count_result(Counters& counters, const Packet& packet) {
    ++counters.cases;
    if (packet[0] == 0) ++counters.refusal;
    else if (packet[1] == camera_quotient_exact) ++counters.exact;
    else if (packet[1] == camera_quotient_bracket) ++counters.bracket;
    if (packet[1] < counters.reasons.size()) ++counters.reasons[packet[1]];
}

void write_string(std::ostream& out, const char* value) {
    out << '"';
    for (const unsigned char c : std::string_view(value)) {
        switch (c) {
        case '"': out << "\\\""; break;
        case '\\': out << "\\\\"; break;
        case '\b': out << "\\b"; break;
        case '\f': out << "\\f"; break;
        case '\n': out << "\\n"; break;
        case '\r': out << "\\r"; break;
        case '\t': out << "\\t"; break;
        default:
            if (c < 0x20) out << "\\u00" << std::hex << std::setw(2) << std::setfill('0')
                              << unsigned(c) << std::dec << std::setfill(' ');
            else out << c;
        }
    }
    out << '"';
}

void write_packet(std::ostream& out, const Packet& packet) {
    out << '[';
    for (std::size_t i = 0; i < packet.size(); ++i) {
        if (i) out << ',';
        out << packet[i];
    }
    out << ']';
}

void write_hex64(std::ostream& out, uint64_t bits) {
    out << '"' << "0x" << std::hex << std::setw(16) << std::setfill('0') << bits
        << std::dec << std::setfill(' ') << '"';
}

void write_counters(std::ostream& out, const Counters& native, const Counters& seeded) {
    const auto write_one = [&out](const char* name, const Counters& c) {
        out << '"' << name << "\":{";
        out << "\"cases\":" << c.cases << ",\"exact\":" << c.exact
            << ",\"bracket\":" << c.bracket << ",\"refusal\":" << c.refusal
            << ",\"reasons\":{";
        bool first = true;
        for (uint32_t i = 0; i < c.reasons.size(); ++i) {
            if (c.reasons[i] == 0) continue;
            if (!first) out << ',';
            first = false;
            out << '"' << i << "\":" << c.reasons[i];
        }
        out << "}}";
    };
    out << '{'; write_one("native", native); out << ','; write_one("seeded", seeded); out << '}';
}

void write_results(const std::filesystem::path& path, double gpu_ms, bool gpu_executed,
                   const ResultRow* rows, uint32_t count, const Counters& cpu_native,
                   const Counters& cpu_seeded, const Counters& gpu_native,
                   const Counters& gpu_seeded, uint32_t cpu_failed,
                   uint32_t gpu_failed, uint32_t parity_failed) {
    if (path.empty()) return;
    if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path);
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out.imbue(std::locale::classic());
    out << std::setprecision(17) << "{\"gpu_executed\":" << (gpu_executed ? "true" : "false")
        << ",\"gpu_ms\":";
    if (gpu_executed) out << gpu_ms; else out << "null";
    out << ",\"cases\":[\n";
    for (uint32_t i = 0; i < count; ++i) {
        const auto& test = camera_quotient_cases[i];
        const auto& row = rows[i];
        const Packet& shown = gpu_executed ? row.gpu : row.cpu;
        if (i) out << ",\n";
        out << "{\"name\":"; write_string(out, test.name);
        out << ",\"family\":\"" << (test.seeded ? "seeded" : "native") << "\",\"input\":{\"descriptor\":[";
        for (uint32_t word = 0; word < 4; ++word) {
            if (word) out << ',';
            out << '"' << "0x" << std::hex << std::setw(8) << std::setfill('0')
                << test.descriptor[word] << std::dec << std::setfill(' ') << '"';
        }
        out << "],\"seeded\":" << test.seeded << ",\"seed_bits\":";
        write_hex64(out, test.seed_bits);
        out << ",\"reserved\":0},\"expected\":{\"valid\":" << test.expected_valid
            << ",\"reason\":" << test.expected_reason << ",\"reason_name\":\""
            << reason_name(test.expected_reason) << "\",\"steps\":";
        if (test.expected_steps == UINT32_MAX) out << "null";
        else out << test.expected_steps;
        out << ",\"lo_bits\":"; write_hex64(out, test.expected_lo_bits);
        out << ",\"hi_bits\":"; write_hex64(out, test.expected_hi_bits);
        out << "},\"cpu\":{\"valid\":" << row.cpu[0] << ",\"reason\":" << row.cpu[1]
            << ",\"reason_name\":\"" << reason_name(row.cpu[1]) << "\",\"steps\":" << row.cpu[2]
            << ",\"lo_bits\":";
        write_hex64(out, uint64_t(row.cpu[4]) | (uint64_t(row.cpu[5]) << 32));
        out << ",\"hi_bits\":";
        write_hex64(out, uint64_t(row.cpu[6]) | (uint64_t(row.cpu[7]) << 32));
        out << ",\"pass\":" << (row.cpu_pass ? "true" : "false") << ",\"packet\":";
        write_packet(out, row.cpu);
        out << "},\"gpu\":";
        if (gpu_executed) {
            out << "{\"valid\":" << row.gpu[0] << ",\"reason\":" << row.gpu[1]
                << ",\"reason_name\":\"" << reason_name(row.gpu[1]) << "\",\"steps\":" << row.gpu[2]
                << ",\"lo_bits\":";
            write_hex64(out, uint64_t(row.gpu[4]) | (uint64_t(row.gpu[5]) << 32));
            out << ",\"hi_bits\":";
            write_hex64(out, uint64_t(row.gpu[6]) | (uint64_t(row.gpu[7]) << 32));
            out << ",\"pass\":" << (row.gpu_pass ? "true" : "false")
                << ",\"parity\":" << (row.parity ? "true" : "false") << ",\"packet\":";
            write_packet(out, row.gpu);
            out << '}';
        } else {
            out << "null";
        }
        out << ",\"actual_packet\":"; write_packet(out, shown);
        out << "}";
    }
    out << "\n],\"cpu_counters\":";
    write_counters(out, cpu_native, cpu_seeded);
    out << ",\"gpu_counters\":";
    if (gpu_executed) write_counters(out, gpu_native, gpu_seeded);
    else out << "{\"native\":null,\"seeded\":null}";
    out << ",\"summary\":{\"cases\":" << count << ",\"cpu_failed\":" << cpu_failed
        << ",\"failed\":" << gpu_failed << ",\"parity_failed\":" << parity_failed << "}}\n";
}

void log_failure(const char* stage, const CameraQuotientCase& test, const Packet& actual) {
    std::fprintf(stderr,
        "CAMERA_QUOTIENT_%s_FAIL family=%s case=%s status=%s reason=%u steps=%u "
        "lo=0x%08x%08x hi=0x%08x%08x expected=%u/%u/%u "
        "expected_lo=0x%016llx expected_hi=0x%016llx\n",
        stage, test.seeded ? "seeded" : "native", test.name,
        status_name(actual[0], actual[1]), actual[1], actual[2], actual[5], actual[4],
        actual[7], actual[6], test.expected_valid, test.expected_reason, test.expected_steps,
        static_cast<unsigned long long>(test.expected_lo_bits),
        static_cast<unsigned long long>(test.expected_hi_bits));
}

int run(BenchGpuBudget& budget, const std::filesystem::path& output) {
    const uint32_t count = static_cast<uint32_t>(std::size(camera_quotient_cases));
    std::vector<Input> inputs(count);
    std::vector<ResultRow> rows(count);
    Counters cpu_native{}, cpu_seeded{};
    uint32_t cpu_failed = 0;

    for (uint32_t i = 0; i < count; ++i) {
        const auto& test = camera_quotient_cases[i];
        std::copy(std::begin(test.descriptor), std::end(test.descriptor), inputs[i].descriptor);
        inputs[i].seeded = test.seeded;
        inputs[i].seed_low = static_cast<uint32_t>(test.seed_bits);
        inputs[i].seed_high = static_cast<uint32_t>(test.seed_bits >> 32);
        inputs[i].reserved = 0;
        rows[i].cpu = cpu_packet(test, i);
        rows[i].cpu_pass = verify(test, rows[i].cpu, i);
        count_result(test.seeded ? cpu_seeded : cpu_native, rows[i].cpu);
        if (!rows[i].cpu_pass) {
            ++cpu_failed;
            log_failure("CPU", test, rows[i].cpu);
        }
    }

    if (cpu_failed != 0) {
        // Оставляем настоящий native packet и expected в JSON, не маскируя сбой GPU-данными.
        write_results(output, 0, false, rows.data(), count, cpu_native, cpu_seeded,
                      {}, {}, cpu_failed, 0, 0);
        std::printf("CAMERA_QUOTIENT_SUMMARY cases=%u cpu_failed=%u gpu_executed=0\n", count, cpu_failed);
        return 1;
    }

    auto device = bench_d3d12::hardware_device();
    bench_d3d12::require_double_precision(device.Get());
    std::vector<float> output_words(static_cast<size_t>(count) * 12);
    const std::array constants{count};
    const double gpu_ms = 1000 * compute_readback(budget, camera_quotient_bytecode,
        std::as_bytes(std::span(inputs)), output_words, constants, count, 4);

    Counters gpu_native{}, gpu_seeded{};
    uint32_t failed = 0, parity_failed = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const auto& test = camera_quotient_cases[i];
        for (uint32_t word = 0; word < 12; ++word)
            rows[i].gpu[word] = std::bit_cast<uint32_t>(output_words[size_t(i) * 12 + word]);
        rows[i].gpu_pass = verify(test, rows[i].gpu, i);
        rows[i].parity = rows[i].gpu == rows[i].cpu;
        count_result(test.seeded ? gpu_seeded : gpu_native, rows[i].gpu);
        failed += !rows[i].gpu_pass;
        parity_failed += !rows[i].parity;
        if (!rows[i].gpu_pass || !rows[i].parity) log_failure("GPU", test, rows[i].gpu);
    }

    write_results(output, gpu_ms, true, rows.data(), count, cpu_native, cpu_seeded,
                  gpu_native, gpu_seeded, cpu_failed, failed, parity_failed);
    std::printf("CAMERA_QUOTIENT_SUMMARY cases=%u native=%u/%u/%u seeded=%u/%u/%u "
                "failed=%u parity_failed=%u gpu_ms=%.9g\n",
        count, gpu_native.exact, gpu_native.bracket, gpu_native.refusal,
        gpu_seeded.exact, gpu_seeded.bracket, gpu_seeded.refusal,
        failed, parity_failed, gpu_ms);
    return failed || parity_failed ? 1 : 0;
}
} // namespace

int main(int argc, char** argv) {
    std::filesystem::path output;
    if (argc == 3 && std::string_view(argv[1]) == "--json") output = argv[2];
    else if (argc != 1) {
        std::fprintf(stderr, "Usage: camera_quotient_bench [--json PATH]\n");
        return 1;
    }
    return run_guarded_bench([&](BenchGpuBudget& budget) { return run(budget, output); });
}
