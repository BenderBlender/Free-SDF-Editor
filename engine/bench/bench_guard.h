#pragma once

#include <functional>
#include <stdexcept>

class BenchLimit : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class BenchGpuBudget {
public:
    explicit BenchGpuBudget(double limit_ms);
    double after_batch(double gpu_ms, double elapsed_ms);
    static constexpr unsigned fence_timeout_ms = 250;
private:
    double limit_ms_;
    double used_ms_ = 0;
};

// У ожидания аппаратного сигнала свой срок, короче предельного времени всего процесса.
void wait_for_bench_fence(void* event);
int run_guarded_bench(const std::function<int(BenchGpuBudget&)>& run);
