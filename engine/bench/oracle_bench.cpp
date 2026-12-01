#include "compute_readback.h"
#include "oracle_bytecode.h"
#include "oracle_scene.h"
#include "oracle_validator.h"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <filesystem>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
constexpr unsigned width1440 = 2560;
constexpr unsigned samples = 2048;

unsigned number(std::string_view text) {
    unsigned result = 0;
    auto [last, ec] = std::from_chars(text.data(), text.data() + text.size(), result);
    if (ec != std::errc{} || last != text.data() + text.size()) throw std::runtime_error("Invalid integer");
    return result;
}

// Из карты глубины строим освещение и отмечаем незавершённые лучи пурпурным.
void write_frame(const std::filesystem::path& path, std::span<const float> depth, unsigned width, unsigned height) {
    std::ofstream out(path, std::ios::binary);
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out << "P6\n" << width << " " << height << "\n255\n";
    const float pixel = 200.0f / width;
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = 0; x < width; ++x) {
            unsigned i = y * width + x;
            float z = depth[i];
            unsigned char color[3]{23, 29, 37};
            if (std::isnan(z)) {
                color[0] = color[2] = 255;
                color[1] = 0;
            } else if (std::isfinite(z)) {
                float dzx = x + 1 < width ? depth[i + 1] - z : 0.0f;
                float dzy = y + 1 < height ? depth[i + width] - z : 0.0f;
                float nx = std::clamp(dzx / pixel, -4.0f, 4.0f), ny = std::clamp(dzy / pixel, -4.0f, 4.0f);
                if (!std::isfinite(nx)) nx = 0;
                if (!std::isfinite(ny)) ny = 0;
                const float diffuse = std::max(0.0f, (0.42f * nx + 0.52f * ny + 0.74f) /
                                                       std::sqrt(1.0f + nx * nx + ny * ny));
                const float tone = std::clamp(0.4f + 0.5f * diffuse - z * 0.009f, 0.17f, 1.0f);
                color[0] = static_cast<unsigned char>(218 * tone);
                color[1] = static_cast<unsigned char>(221 * tone);
                color[2] = static_cast<unsigned char>(225 * tone);
            }
            out.write(reinterpret_cast<const char*>(color), 3);
        }
    }
    out.close();
}

int run(BenchGpuBudget& budget, unsigned edits_count, unsigned width, const char* path) {
    if ((edits_count != 1000 && edits_count != 10000) || width < 64 || width > width1440 || width % 16)
        throw std::runtime_error("Expected 1000 or 10000 edits, width 64..2560 divisible by 16");
    const unsigned height = width / 16 * 9;
    const auto edits = make_oracle_scene(edits_count);
    if (edits.size() != edits_count) throw std::runtime_error("Scene edit count mismatch");
    const unsigned pixels = width * height;
    std::vector<float> output(2 * pixels);
    const auto depth = std::span(output).first(pixels);
    const uint32_t constants[]{width, height, edits_count};
    auto start = std::chrono::steady_clock::now();
    const double gpu_time = compute_readback(budget, oracle_bytecode, std::as_bytes(std::span(edits)), output, constants,
                                              width * height, edits_count == 1000 ? 128 : 16);
    const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    unsigned hits = 0, unfinished = 0;
    for (float z : depth) {
        if (std::isfinite(z)) ++hits;
        else if (z != std::numeric_limits<float>::infinity()) ++unfinished;
    }
    const auto fallback = std::count(output.begin() + pixels, output.end(), 1.0f);
    std::vector<double> errors;
    unsigned classification_errors = 0;
    uint32_t rng = 0x932f51u;
    // Стратификация по линейному индексу покрывает все строки, выборка воспроизводима.
    const unsigned n = std::min<unsigned>(samples, width * height);
    for (unsigned k = 0; k < n; ++k) {
        unsigned lo = static_cast<uint64_t>(k) * depth.size() / n;
        unsigned hi = static_cast<uint64_t>(k + 1) * depth.size() / n;
        rng = 1664525u * rng + 1013904223u;
        unsigned i = lo + (rng >> 8) % (hi - lo);
        const double px = 200.0 / width;
        const double x = (double(i % width) + 0.5 - width * 0.5) * px;
        const double y = (height * 0.5 - double(i / width) - 0.5) * px;
        double ref = oracle_reference_depth(edits, x, y);
        if (std::isfinite(ref) || std::isfinite(depth[i])) {
            if (!std::isfinite(ref) || !std::isfinite(depth[i])) {
                ++classification_errors;
                errors.push_back(std::numeric_limits<double>::infinity());
            } else {
                errors.push_back(std::abs(ref - depth[i]) / px);
            }
        }
    }
    std::sort(errors.begin(), errors.end());
    if (errors.empty()) throw std::runtime_error("CPU sample contains no surface");
    size_t accurate = std::upper_bound(errors.begin(), errors.end(), 0.02) - errors.begin();
    double p999 = errors[static_cast<size_t>(std::ceil(0.999 * errors.size())) - 1];
    std::printf("Scene: %u edits, frame: %ux%u, GPU dispatch: %.6f s, wall: %.6f s\n",
                edits_count, width, height, gpu_time, elapsed);
    std::printf("Hit pixels: %u, boundary sweeps: %zu, unfinished rays: %u\n", hits, size_t(fallback), unfinished);
    std::printf("CPU rays: %u, object rays: %zu, hit/miss errors: %u, <=0.02px: %zu, p99.9: %.8f px, max: %.8f px\n",
                n, errors.size(), classification_errors, accurate, p999, errors.back());
    if (path) {
        // Таймер может завершить процесс во время записи. Предыдущий готовый кадр заменяем после close.
        const std::filesystem::path frame(path);
        auto temporary = frame;
        temporary += ".partial." + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        try {
            write_frame(temporary, depth, width, height);
            std::filesystem::rename(temporary, frame);
        } catch (...) {
            std::error_code ignored;
            std::filesystem::remove(temporary, ignored);
            throw;
        }
    }
    return unfinished == 0 && classification_errors == 0 && p999 <= 0.02 ? 0 : 1;
}
} // namespace

int main(int argc, char** argv) {
    return run_guarded_bench([&](BenchGpuBudget& budget) {
        if (argc > 4) throw std::runtime_error("Usage: sdf_oracle_bench [1000|10000] [width] [frame.ppm]");
        return run(budget, argc > 1 ? number(argv[1]) : 1000, argc > 2 ? number(argv[2]) : 320,
                   argc > 3 ? argv[3] : nullptr);
    });
}
