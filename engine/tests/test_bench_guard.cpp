#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "../bench/bench_guard.h"

#include <limits>

using Catch::Matchers::WithinAbs;

TEST_CASE("Bench guard computes the standard idle pause", "[bench_guard]") {
    BenchGpuBudget budget{2000.0};

    REQUIRE_THAT(budget.after_batch(8.0, 10.0), WithinAbs(22.0, 1e-9));
    REQUIRE_THAT(budget.after_batch(8.0, 40.0), WithinAbs(0.0, 1e-9));
}

TEST_CASE("Bench guard rejects the batch that reaches the GPU budget", "[bench_guard]") {
    BenchGpuBudget budget{20.0};

    REQUIRE_NOTHROW(budget.after_batch(8.0, 10.0));
    REQUIRE_NOTHROW(budget.after_batch(8.0, 40.0));
    REQUIRE_THROWS_AS(budget.after_batch(4.0, 10.0), BenchLimit);
}

TEST_CASE("Bench guard rejects a single oversized batch", "[bench_guard]") {
    BenchGpuBudget budget{2000.0};

    REQUIRE_THROWS_AS(budget.after_batch(51.0, 100.0), BenchLimit);
}

TEST_CASE("Bench guard accepts a zero-duration batch", "[bench_guard]") {
    BenchGpuBudget budget{2000.0};

    REQUIRE_THAT(budget.after_batch(0.0, 0.0), WithinAbs(0.0, 1e-9));
}

TEST_CASE("Bench guard rejects non-finite and negative measurements", "[bench_guard]") {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();

    SECTION("GPU duration") {
        BenchGpuBudget budget{2000.0};
        REQUIRE_THROWS_AS(budget.after_batch(nan, 1.0), BenchLimit);
        REQUIRE_THROWS_AS(budget.after_batch(inf, 1.0), BenchLimit);
        REQUIRE_THROWS_AS(budget.after_batch(-1.0, 1.0), BenchLimit);
    }

    SECTION("Elapsed duration") {
        BenchGpuBudget budget{2000.0};
        REQUIRE_THROWS_AS(budget.after_batch(1.0, nan), BenchLimit);
        REQUIRE_THROWS_AS(budget.after_batch(1.0, inf), BenchLimit);
        REQUIRE_THROWS_AS(budget.after_batch(1.0, -1.0), BenchLimit);
    }
}
