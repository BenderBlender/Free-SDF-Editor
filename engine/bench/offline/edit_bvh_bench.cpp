#include "edit_bvh.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <locale>
#include <random>
#include <span>
#include <stdexcept>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
using sdf::Bounds3;

constexpr uint32_t seed = 173420u;
constexpr std::array<uint32_t, 3> grid = {25, 25, 16};
constexpr uint32_t edit_count = grid[0] * grid[1] * grid[2];
constexpr size_t build_count = 31;
constexpr uint32_t refit_count = 512;
constexpr size_t query_count = 512;
constexpr double build_limit_ms = 50.0;
constexpr double refit_limit_ms = 1.0;

double elapsed_ms(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

struct Timing {
    double median;
    double p95;
    double max;
};

Timing timing(std::span<const double> samples) {
    std::vector<double> ordered(samples.begin(), samples.end());
    std::sort(ordered.begin(), ordered.end());
    const size_t middle = ordered.size() / 2;
    const size_t p95_rank = (95 * ordered.size() + 99) / 100;
    return {(ordered[(ordered.size() - 1) / 2] + ordered[middle]) * 0.5,
            ordered[p95_rank - 1], ordered.back()};
}

float random_fraction(std::mt19937& rng) {
    // Старшие 24 бита одинаково переводятся во float при разных реализациях STL.
    return static_cast<float>(rng() >> 8) * 0x1p-24f;
}

std::vector<Bounds3> make_edits(std::mt19937& rng) {
    std::vector<Bounds3> edits(edit_count);
    for (uint32_t index = 0; index < edit_count; ++index) {
        // Взаимно простой шаг перемешивает пространственный порядок исходного стека.
        uint32_t cell = (index * 7793u) % edit_count;
        for (size_t axis = 0; axis < grid.size(); ++axis) {
            const float center = 5.0f * (cell % grid[axis]) + 2.0f * random_fraction(rng) - 1.0f;
            const float radius = 0.25f + 2.5f * random_fraction(rng);
            cell /= grid[axis];
            edits[index].lower[axis] = center - radius;
            edits[index].upper[axis] = center + radius;
        }
    }
    return edits;
}

std::array<Bounds3, query_count> make_queries(std::mt19937& rng) {
    std::array<Bounds3, query_count> queries;
    for (Bounds3& query : queries) {
        for (size_t axis = 0; axis < grid.size(); ++axis) {
            const float center = 5.0f * (static_cast<float>(grid[axis]) * random_fraction(rng) - 0.5f);
            const float radius = 0.5f + 5.0f * random_fraction(rng);
            query.lower[axis] = center - radius;
            query.upper[axis] = center + radius;
        }
    }
    return queries;
}

std::vector<uint32_t> scan(std::span<const Bounds3> edits, const Bounds3& query) {
    std::vector<uint32_t> hits;
    for (uint32_t i = 0; i < edits.size(); ++i) {
        const Bounds3& edit = edits[i];
        if (edit.lower[0] <= query.upper[0] && edit.upper[0] >= query.lower[0] &&
            edit.lower[1] <= query.upper[1] && edit.upper[1] >= query.lower[1] &&
            edit.lower[2] <= query.upper[2] && edit.upper[2] >= query.lower[2]) {
            hits.push_back(i);
        }
    }
    return hits;
}

void write_timing(std::ostream& out, const char* name, const Timing& result) {
    out << "  \"" << name << "\": {\"median_ms\": " << result.median
        << ", \"p95_ms\": " << result.p95 << ", \"max_ms\": " << result.max << "}";
}

int run(std::ostream& out) {
    std::mt19937 rng(seed);
    std::vector<Bounds3> edits = make_edits(rng);
    const auto queries = make_queries(rng);
    sdf::EditBVH tree;
    tree.build(edits);

    // Каждая сборка получает пустое дерево. Прогрев выполнен отдельно, освобождение памяти вне замера.
    std::array<double, build_count> build_samples;
    for (double& sample : build_samples) {
        sdf::EditBVH fresh;
        const auto start = Clock::now();
        fresh.build(edits);
        sample = elapsed_ms(start);
        if (fresh.nodes().empty() || fresh.edit_indices().size() != edits.size()) {
            throw std::runtime_error("Build did not index all edits");
        }
    }

    std::array<double, refit_count> refit_samples;
    size_t changed_refits = 0;
    size_t total_changed_nodes = 0;
    for (uint32_t i = 0; i < refit_count; ++i) {
        const uint32_t index = ((i + 1) * 3929u) % edit_count;
        const size_t axis = i % grid.size();
        const float shift = (i % 2 == 0 ? 6.0f : -6.0f);
        edits[index].lower[axis] += shift;
        edits[index].upper[axis] += shift;
        const auto start = Clock::now();
        const auto changed = tree.refit(index, edits[index]);
        refit_samples[i] = elapsed_ms(start);
        changed_refits += !changed.empty();
        total_changed_nodes += changed.size();
    }
    if (changed_refits == 0) {
        throw std::runtime_error("No tree node changed across all refit samples");
    }

    std::array<double, query_count> scan_samples;
    std::array<double, query_count> bvh_samples;
    size_t queries_with_hits = 0;
    size_t total_hits = 0;
    for (size_t i = 0; i < queries.size(); ++i) {
        std::vector<uint32_t> expected;
        std::vector<uint32_t> actual;
        const auto measure_scan = [&] {
            const auto start = Clock::now();
            expected = scan(edits, queries[i]);
            scan_samples[i] = elapsed_ms(start);
        };
        const auto measure_bvh = [&] {
            const auto start = Clock::now();
            actual = tree.query(queries[i]);
            bvh_samples[i] = elapsed_ms(start);
        };
        // Чередуем порядок замеров на одной и той же рамке, чтобы уменьшить влияние прогрева кеша.
        if (i % 2 == 0) {
            measure_scan();
            measure_bvh();
        } else {
            measure_bvh();
            measure_scan();
        }
        if (actual != expected) {
            std::cerr << "Wrong hit list for query " << i << '\n';
            return 1;
        }
        queries_with_hits += !expected.empty();
        total_hits += expected.size();
    }
    if (queries_with_hits == 0) {
        throw std::runtime_error("No edit intersects any local query");
    }

    const Timing build = timing(build_samples);
    const Timing refit = timing(refit_samples);
    const bool passed = build.max < build_limit_ms && refit.max < refit_limit_ms;
    out.imbue(std::locale::classic());
    out << std::fixed << std::setprecision(6)
        << "{\n  \"seed\": " << seed << ",\n"
        << "  \"edits\": " << edits.size() << ",\n"
        << "  \"nodes\": " << tree.nodes().size() << ",\n"
        << "  \"build_samples\": " << build_count << ",\n"
        << "  \"refit_samples\": " << refit_count << ",\n"
        << "  \"changed_refits\": " << changed_refits << ",\n"
        << "  \"total_changed_nodes\": " << total_changed_nodes << ",\n"
        << "  \"queries_checked\": " << query_count << ",\n"
        << "  \"queries_with_hits\": " << queries_with_hits << ",\n"
        << "  \"total_hits\": " << total_hits << ",\n"
        << "  \"build_limit_ms\": " << build_limit_ms << ",\n"
        << "  \"refit_limit_ms\": " << refit_limit_ms << ",\n"
        << "  \"passed\": " << std::boolalpha << passed << ",\n";
    write_timing(out, "build", build);
    out << ",\n";
    write_timing(out, "refit", refit);
    out << ",\n";
    write_timing(out, "scan", timing(scan_samples));
    out << ",\n";
    write_timing(out, "bvh", timing(bvh_samples));
    out << "\n}\n";
    return passed ? 0 : 1;
}
}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 1) {
            return run(std::cout);
        }
        if (argc == 2) {
            const std::filesystem::path path(argv[1]);
            if (path.has_parent_path()) {
                std::filesystem::create_directories(path.parent_path());
            }
            std::ofstream out;
            out.exceptions(std::ios::badbit | std::ios::failbit);
            out.open(path);
            const int result = run(out);
            out.close();
            return result;
        }
        std::cerr << "Usage: edit_bvh_bench [results.json]\n";
        return 2;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 2;
    }
}
