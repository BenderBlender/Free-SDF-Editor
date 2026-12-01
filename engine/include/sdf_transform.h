#pragma once
#include <cstddef>
#include <type_traits>

namespace sdf_engine {
// Готовая запись для CPU и StructuredBuffer. В xyz строк хранится Rᵀ, в первой w — 1/scale.
// Вычитание мирового центра до умножения сохраняет малые локальные смещения.
struct alignas(16) Transform {
    float to_local[3][4] = {{1, 0, 0, 1}, {0, 1, 0, 0}, {0, 0, 1, 0}};
    float position[3] = {};
    float uniform_scale = 1;
};
static_assert(std::is_trivially_copyable_v<Transform> && std::is_standard_layout_v<Transform>);
static_assert(sizeof(Transform) == 64 && alignof(Transform) == 16);
static_assert(offsetof(Transform, position) == 48 && offsetof(Transform, uniform_scale) == 60);
}
