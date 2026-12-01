#pragma once

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "sdf_cpu_api.h"

namespace sdf_test {

constexpr float kGridLipschitzEpsilon = 2.0e-5f;

template <typename DistanceFunction>
void require_grid_lipschitz(DistanceFunction distance,
                            sdf::Vec3 minimum, sdf::Vec3 maximum) {
    constexpr int kSide = 21;
    constexpr std::array<std::array<int, 3>, 7> kNeighborOffsets = {{
        {{1, 0, 0}}, {{0, 1, 0}}, {{0, 0, 1}},
        {{1, 1, 0}}, {{1, 0, 1}}, {{0, 1, 1}}, {{1, 1, 1}},
    }};
    const sdf::Vec3 step((float(maximum.x) - float(minimum.x)) / (kSide - 1),
                         (float(maximum.y) - float(minimum.y)) / (kSide - 1),
                         (float(maximum.z) - float(minimum.z)) / (kSide - 1));
    std::vector<float> values(kSide * kSide * kSide);
    bool all_finite = true;
    for (int i = 0; i < kSide; ++i) {
        for (int j = 0; j < kSide; ++j) {
            for (int k = 0; k < kSide; ++k) {
                const sdf::Vec3 p(float(minimum.x) + i * float(step.x),
                                  float(minimum.y) + j * float(step.y),
                                  float(minimum.z) + k * float(step.z));
                const float d = distance(p);
                all_finite = all_finite && std::isfinite(d);
                values[(i * kSide + j) * kSide + k] = d;
            }
        }
    }

    float maximum_excess = -INFINITY;
    for (int i = 0; i < kSide; ++i) {
        for (int j = 0; j < kSide; ++j) {
            for (int k = 0; k < kSide; ++k) {
                const float d = values[(i * kSide + j) * kSide + k];
                if (!std::isfinite(d)) continue;
                for (const auto& offset : kNeighborOffsets) {
                    const int ni = i + offset[0];
                    const int nj = j + offset[1];
                    const int nk = k + offset[2];
                    if (ni >= kSide || nj >= kSide || nk >= kSide) continue;
                    const float neighbor = values[(ni * kSide + nj) * kSide + nk];
                    if (!std::isfinite(neighbor)) continue;
                    const float separation = std::sqrt(
                        offset[0] * offset[0] * float(step.x) * float(step.x) +
                        offset[1] * offset[1] * float(step.y) * float(step.y) +
                        offset[2] * offset[2] * float(step.z) * float(step.z));
                    maximum_excess = std::max(maximum_excess,
                        std::abs(neighbor - d) - separation);
                }
            }
        }
    }
    CAPTURE(maximum_excess, kSide);
    REQUIRE(all_finite);
    REQUIRE(maximum_excess <= kGridLipschitzEpsilon);
}

} // общие помощники тестов sdf
