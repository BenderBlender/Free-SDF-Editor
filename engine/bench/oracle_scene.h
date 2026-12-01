#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

enum class OracleShape : uint32_t { Box, Sphere, CylinderZ };
enum class OracleOp : uint32_t { Union, Difference };

struct OracleEdit {
    float center[3];
    OracleShape shape;
    float size[3];
    OracleOp op;
};

static_assert(sizeof(OracleEdit) == 32);
static_assert(offsetof(OracleEdit, shape) == 12);
static_assert(offsetof(OracleEdit, op) == 28);

std::vector<OracleEdit> make_oracle_scene(unsigned count);
