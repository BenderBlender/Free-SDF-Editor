#define NOMINMAX
#include <windows.h>
#include "bench_guard.h"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>

namespace {
constexpr double max_gpu_ms = 2000;
constexpr unsigned max_wall_ms = 15000;
constexpr double max_batch_ms = 50;
constexpr double duty_fraction = 0.25;

double limit_from_env(const char* key, double maximum) {
    const char* text = std::getenv(key);
    if (!text) return maximum;
    double value = 0;
    const char* end = text + std::strlen(text);
    const auto parsed = std::from_chars(text, end, value);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(value) || value <= 0 || value > maximum)
        throw std::runtime_error(std::string("Invalid limit: ") + key);
    return value;
}

BenchLimit exceeded(const char* reason, double value, double threshold) {
    char message[160];
    std::snprintf(message, sizeof(message), "%s measured_ms=%.6f limit_ms=%.6f", reason, value, threshold);
    return BenchLimit(message);
}
} // namespace

BenchGpuBudget::BenchGpuBudget(double limit_ms) : limit_ms_(limit_ms) {
    if (!std::isfinite(limit_ms) || limit_ms <= 0) throw std::invalid_argument("Invalid GPU budget");
}

double BenchGpuBudget::after_batch(double gpu_ms, double elapsed_ms) {
    if (!std::isfinite(gpu_ms) || gpu_ms < 0 || !std::isfinite(elapsed_ms) || elapsed_ms < 0)
        throw BenchLimit("INVALID_TIMING");
    if (gpu_ms > max_batch_ms) throw exceeded("SLOW_BATCH", gpu_ms, max_batch_ms);
    used_ms_ += gpu_ms;
    if (used_ms_ >= limit_ms_) throw exceeded("GPU_BUDGET", used_ms_, limit_ms_);
    return std::max(0.0, gpu_ms / duty_fraction - elapsed_ms);
}

[[noreturn]] static void terminate_bench(const char* reason, unsigned ms) {
    std::fprintf(stderr, "BENCH_LIMIT %s limit_ms=%u\n", reason, ms);
    std::fflush(stderr);
    // При зависшем fence освобождение объектов D3D12 может заблокировать поток ещё раз.
    TerminateProcess(GetCurrentProcess(), 3);
    std::_Exit(3);
}

void wait_for_bench_fence(void* event) {
    const unsigned timeout_ms = BenchGpuBudget::fence_timeout_ms;
    const DWORD wait = WaitForSingleObject(event, timeout_ms);
    if (wait != WAIT_OBJECT_0) terminate_bench(wait == WAIT_TIMEOUT ? "FENCE_TIMEOUT" : "FENCE_WAIT_FAILED", timeout_ms);
}

int run_guarded_bench(const std::function<int(BenchGpuBudget&)>& run) {
    try {
        // Именованный объект живёт до выхода процесса. Два стенда не суммируют свою нагрузку.
        HANDLE raw = CreateMutexW(nullptr, FALSE, L"Local\\SDFStudioGpuBenchmark");
        const DWORD create_error = GetLastError();
        std::unique_ptr<void, decltype(&CloseHandle)> instance(raw, CloseHandle);
        if (!instance) throw std::runtime_error("Cannot create GPU benchmark lock");
        if (create_error == ERROR_ALREADY_EXISTS) throw BenchLimit("OTHER_BENCH_RUNNING");
        BenchGpuBudget budget(limit_from_env("SDF_BENCH_GPU_MS", max_gpu_ms));
        const auto wall_ms = static_cast<unsigned>(std::ceil(limit_from_env("SDF_BENCH_WALL_MS", max_wall_ms)));
        std::mutex mutex;
        std::condition_variable_any wake;
        std::jthread watchdog([&](std::stop_token stop) {
            std::unique_lock lock(mutex);
            wake.wait_for(lock, stop, std::chrono::milliseconds(wall_ms), [] { return false; });
            if (!stop.stop_requested()) terminate_bench("WALL_TIME", wall_ms);
        });
        return run(budget);
    } catch (const BenchLimit& e) {
        std::fprintf(stderr, "BENCH_LIMIT %s\n", e.what());
        return 3;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Benchmark failed: %s\n", e.what());
        return 1;
    }
}
