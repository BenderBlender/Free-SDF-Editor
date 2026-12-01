#pragma once
#include <cstdint>

namespace sdf_engine {
enum class Operation : std::uint32_t {
#define SDF_OPERATION_ID(name, value) name = value,
#include "sdf_operation_ids.inc"
#undef SDF_OPERATION_ID
    COUNT
};
enum class BlendMode : std::uint32_t {
#define SDF_BLEND_ID(name, value) name = value,
#include "sdf_operation_ids.inc"
#undef SDF_BLEND_ID
    COUNT
};
}
