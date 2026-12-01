#include "bench_guard.h"

#include <chrono>
#include <thread>
#include <string_view>
#include <windows.h>

int main(int argc, char** argv) {
    return run_guarded_bench([&](BenchGpuBudget& budget) {
        if (argc == 2 && std::string_view(argv[1]) == "replay") {
            // Первый эталонный кадр стоил 4444 мс GPU. Моделируем ту же сумму без нагрузки.
            for (unsigned ms = 0; ms < 4444; ++ms) budget.after_batch(1.0, 4.0);
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "fence") {
            HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (!event) return 1;
            wait_for_bench_fence(event);
            CloseHandle(event);
            return 0;
        }
        std::this_thread::sleep_for(std::chrono::seconds(3));
        return 0;
    });
}
