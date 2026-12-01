#include "camera_dda_fixture.h"
#include "slab_clip.hlsli"

#include <cstdio>
#include <limits>

namespace {
using namespace camera_dda_fixture;

bool certified_grid(const CameraDdaCase& test) {
    if (test.pitch != 1 && test.pitch != 7) return false;
    uint64_t bound = 1;
    for (unsigned axis = 0; axis < 3; ++axis) {
        const int64_t extent = int64_t(test.upper[axis]) - test.lower[axis];
        if (extent <= 0 || extent % test.pitch != 0) return false;
        bound += uint64_t(extent / test.pitch) - 1;
    }
    return bound <= std::numeric_limits<uint32_t>::max();
}

bool mask(const CameraDdaCase& test) {
    SlabRawRay ray{};
    std::copy_n(test.ray, 3, ray.origin);
    std::copy_n(test.ray + 3, 3, ray.direction);
    ray.near_bits = test.ray[6];
    ray.far_bits = test.ray[7];
    return slab_exact_miss(ray, test.lower, test.upper);
}
}

int main() {
    uint32_t passed = 0, miss = 0, grazing = 0, invalid = 0, active = 0, excluded_grid = 0;
    for (const auto& test : camera_dda_cases) {
        const auto dda = begin(test);
        if (dda.status != test.begin_status || dda.reason != test.begin_reason) {
            std::fprintf(stderr, "%s DDA %u/%u, expected %u/%u\n",
                         test.name, dda.status, dda.reason, test.begin_status, test.begin_reason);
            return 1;
        }
        if (!certified_grid(test)) {
            ++excluded_grid;
            continue;
        }
        const bool expected_miss = test.begin_status == camera_dda_miss && test.begin_reason == camera_dda_outside;
        const bool actual_miss = mask(test);
        if (actual_miss != expected_miss) {
            std::fprintf(stderr, "%s slab=%u expected=%u DDA %u/%u\n",
                         test.name, unsigned(actual_miss), unsigned(expected_miss), dda.status, dda.reason);
            return 1;
        }
        ++passed;
        miss += actual_miss;
        grazing += dda.status == camera_dda_grazing;
        invalid += dda.status == camera_dda_invalid;
        active += dda.status == camera_dda_active;
    }

    // Packed empty scene имеет нулевые bounds. Renderer пропускает DDA для
    // пустой сцены, но предварительно проверяет входной луч. Slab передает ему оба случая.
    const CameraDdaCase empty_scene[] = {
        {"empty_valid_ray", {0x3f800000, 0, 0, 0x3f800000, 0, 0, 0, 0x3f800000}, {}, {}, 7},
        {"empty_invalid_ray", {0x7fc12345, 0, 0, 0x3f800000, 0, 0, 0, 0x3f800000}, {}, {}, 7},
    };
    if (mask(empty_scene[0]) || mask(empty_scene[1])) {
        std::fprintf(stderr, "empty scene was classified as a slab miss\n");
        return 1;
    }

    std::printf("SLAB_DDA_CPU_PASS certified_grid_rays=%u outside=%u grazing=%u invalid=%u active=%u "
                "excluded_grid=%u forwarded_empty=%zu\n",
                passed, miss, grazing, invalid, active, excluded_grid, std::size(empty_scene));
    return !(miss && grazing && invalid && active && excluded_grid);
}
