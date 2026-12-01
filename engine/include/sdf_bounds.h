#pragma once
#include "sdf_primitive_type.h"
#include "sdf_transform.h"

namespace sdf {
struct Bounds3 {
    float lower[3];
    float upper[3];
};
static_assert(sizeof(Bounds3) == 24);

// Замкнутая мировая рамка формы без полосы уровня и смешивания. Поза из make_transform
// или единичная. Неверные размеры и тип вызывают invalid_argument, переполнение — overflow_error.
Bounds3 primitive_bounds(sdf_engine::PrimitiveType type, const sdf_engine::Transform& pose, const float params[8]);
}
