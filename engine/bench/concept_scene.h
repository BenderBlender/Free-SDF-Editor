#pragma once

#include "brick_program.h"
#include "sdf_types.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

enum class ConceptLevel { Blockout, Detailed, Stress };

struct ConceptCamera {
    std::string name;
    std::array<float, 3> eye, target, up;
    float vertical_fov_degrees;
};

struct ConceptProbe {
    std::string name;
    std::array<float, 3> point;
    int expected_sign;
};

struct ConceptScene {
    std::string name;
    ConceptLevel level;
    std::vector<sdf_engine::Edit> edits;
    std::vector<sdf::BrickInstruction> instructions;
    std::vector<std::string> edit_names;
    std::vector<ConceptCamera> cameras;
    std::vector<ConceptProbe> probes;
    uint32_t movable_edit;
    std::array<float, 3> move_delta;
};

ConceptScene make_concept_scene(ConceptLevel level);
