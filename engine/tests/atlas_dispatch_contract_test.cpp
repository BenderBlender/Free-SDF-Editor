#include "atlas_texture_readback.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
constexpr std::array<uint8_t, 1> dummy_shader{0x01};
constexpr std::array<std::byte, 1> dummy_input{std::byte{0}};
constexpr std::array<uint32_t, 3> valid_extent{8, 8, 8};

std::array<uint32_t, 10> valid_constants(uint32_t probes = 64, uint32_t jobs = 1) {
    std::array<uint32_t, 10> constants{};
    constants[2] = jobs;
    constants[4] = probes;
    return constants;
}

void expect_pre_device_rejection(std::string_view name, AtlasSampleDispatch dispatch,
                                 std::array<uint32_t, 10> constants, uint32_t jobs, uint32_t probes,
                                 std::array<uint32_t, 3> extent = valid_extent) {
    BenchGpuBudget budget(100.0);
    try {
        (void)atlas_texture_readback(budget, dummy_shader, dummy_shader, dummy_input, constants,
                                     extent, jobs, probes, &dispatch);
    } catch (const std::runtime_error& error) {
        const std::string_view message(error.what());
        if (message == "Invalid batched atlas sample layout" ||
            message == "Invalid or oversized atlas texture extent") {
            std::printf("ATLAS_DISPATCH_REJECT_PASS case=%.*s\n",
                        static_cast<int>(name.size()), name.data());
            return;
        }
        throw std::runtime_error(std::string("Unexpected rejection for ") + std::string(name) + ": " + error.what());
    }
    throw std::runtime_error(std::string("Invalid dispatch reached device creation: ") + std::string(name));
}

void expect_input_gate(size_t bytes, std::string_view expected) {
    std::vector<std::byte> input(bytes);
    BenchGpuBudget budget(100.0);
    // Допустимый input обязан дойти до следующей проверки, но ноль lanes
    // останавливает тест до создания device и не требует настоящего shader.
    const AtlasSampleDispatch invalid_dispatch{0, 1, 9};
    try {
        (void)atlas_texture_readback(budget, dummy_shader, dummy_shader, input, valid_constants(),
                                     valid_extent, 1, 64, &invalid_dispatch);
    } catch (const std::runtime_error& error) {
        if (std::string_view(error.what()) != expected)
            throw std::runtime_error("Wrong atlas input limit validation order");
        std::printf("ATLAS_INPUT_GATE_PASS bytes=%zu\n", bytes);
        return;
    }
    throw std::runtime_error("Atlas input gate reached device creation");
}
} // namespace

int main() {
    try {
        auto constants = valid_constants();
        expect_pre_device_rejection("zero_lanes", {0, 1, 9}, constants, 1, 64);
        expect_pre_device_rejection("lanes_above_limit", {2560u * 1440u + 1u, 1, 9},
                                    constants, 1, 64);
        expect_pre_device_rejection("zero_groups", {64, 0, 9}, constants, 1, 64);
        expect_pre_device_rejection("groups_above_limit", {64, 129, 9}, constants, 1, 64);
        expect_pre_device_rejection("first_lane_before_constants", {64, 1, 7}, constants, 1, 64);
        expect_pre_device_rejection("first_lane_out_of_range", {64, 1, 10}, constants, 1, 64);

        constants = valid_constants();
        constants[2] = 2;
        expect_pre_device_rejection("jobs_constant_mismatch", {64, 1, 9}, constants, 1, 64);
        constants = valid_constants();
        constants[4] = 63;
        expect_pre_device_rejection("output_words_mismatch", {64, 1, 9}, constants, 1, 64);
        constants = valid_constants(129);
        expect_pre_device_rejection("probes_exceed_eight_lanes", {16, 1, 9}, constants, 1, 129);
        // Восемь слов на луч не расширяют общий cap64MiB: даже одно
        // дополнительное слово статуса BAKE должно отвергнуть эту allocation.
        expect_pre_device_rejection("output_allocation_exceeds_64_mib", {2u * 1024u * 1024u, 128, 9},
                                    valid_constants(16u * 1024u * 1024u), 1, 16u * 1024u * 1024u);
        expect_pre_device_rejection("texture_layout_exceeds_limit", {64, 1, 9},
                                    valid_constants(), 1, 64, {1024, 1024, 2});

        expect_input_gate(2 * 1024 * 1024 + 1, "Invalid batched atlas sample layout");
        expect_input_gate(atlas_bench_max_input_bytes, "Invalid batched atlas sample layout");
        expect_input_gate(atlas_bench_max_input_bytes + 1, "Invalid atlas benchmark dimensions");
        std::puts("ATLAS_DISPATCH_CONTRACT_PASS cases=14 device_created=0");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "ATLAS_DISPATCH_CONTRACT_FAIL %s\n", error.what());
        return 1;
    }
}
