#pragma once
#include <cstdint>

namespace sdf_engine {
enum class PrimitiveType : std::uint32_t {
#define SDF_PRIMITIVE_ID(name, value) name = value,
#include "sdf_primitive_ids.inc"
#undef SDF_PRIMITIVE_ID
    COUNT
};
static_assert(static_cast<std::uint32_t>(PrimitiveType::COUNT) == 25);
}
