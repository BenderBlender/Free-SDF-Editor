#pragma once

#include "brick_atlas_layout.h"
#include <cstddef>
#include <cstdint>

// Первые восемь слов по-прежнему читает BAKE. Остальные принадлежат
// только кадровому стенду; смещение first_ray используется пакетным запуском.
struct OracleFrameConstants {
    sdf::AtlasBakeConstants atlas;
    uint32_t width, height, mode, first_ray;
    float epsilon, normal_step;
    uint32_t max_steps;
    float node_error, exact_error, advance_error;
    uint32_t reserved[2];
};
static_assert(sizeof(OracleFrameConstants) == 80);
static_assert(offsetof(OracleFrameConstants, width) == 32);
static_assert(offsetof(OracleFrameConstants, first_ray) == 44);
static_assert(offsetof(OracleFrameConstants, epsilon) == 48);
static_assert(offsetof(OracleFrameConstants, node_error) == 60);
static_assert(offsetof(OracleFrameConstants, exact_error) == 64);
static_assert(offsetof(OracleFrameConstants, advance_error) == 68);
