#pragma once

#include "brick_program.h"
#include "engine.h"

#include <span>
#include <string>

namespace sdf_engine {

Result<ExportObjStats> export_program_to_obj(
    std::span<const Edit> edits,
    std::span<const sdf::BrickInstruction> instructions,
    const std::string& path,
    const ExportObjOptions& options = {},
    std::span<const ContourSegGPU> contours = {});

} // namespace sdf_engine
