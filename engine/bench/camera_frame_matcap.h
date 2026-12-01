#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

inline std::vector<uint8_t> make_matcap() {
    constexpr uint32_t matcap_side = 64;
    using Point = std::array<double, 3>;
    const auto normalized = [](Point p) {
        const double length = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
        for (double& component : p) component /= length;
        return p;
    };
    std::vector<uint8_t> rgba(size_t(matcap_side) * matcap_side * 4);
    const Point key = normalized({-0.4, 0.65, 0.7});
    const Point fill = normalized({-0.2, 0.3, 1.0});
    for (uint32_t y = 0; y < matcap_side; ++y) {
        for (uint32_t x = 0; x < matcap_side; ++x) {
            const size_t i = (size_t(y) * matcap_side + x) * 4;
            const double nx = 2.0 * (double(x) + 0.5) / matcap_side - 1.0;
            const double ny = 1.0 - 2.0 * (double(y) + 0.5) / matcap_side;
            const double radius2 = nx * nx + ny * ny;
            Point normal{nx, ny, std::sqrt(std::max(0.0, 1.0 - radius2))};
            if (radius2 > 1.0) normal = normalized({nx, ny, 0.0});
            const double key_light = std::max(0.0, normal[0] * key[0] + normal[1] * key[1] + normal[2] * key[2]);
            const double fill_light = std::max(0.0, normal[0] * fill[0] + normal[1] * fill[1] + normal[2] * fill[2]);
            const double intensity = std::clamp(0.16 + 0.62 * key_light + 0.20 * std::pow(fill_light, 32.0), 0.0, 1.0);
            rgba[i + 0] = uint8_t(std::floor(std::clamp(intensity * 0.92, 0.0, 1.0) * 255.0 + 0.5));
            rgba[i + 1] = uint8_t(std::floor(std::clamp(intensity * 0.95, 0.0, 1.0) * 255.0 + 0.5));
            rgba[i + 2] = uint8_t(std::floor(intensity * 255.0 + 0.5));
            rgba[i + 3] = 255;
        }
    }
    return rgba;
}
