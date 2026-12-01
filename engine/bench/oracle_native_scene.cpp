#include "oracle_native_scene.h"

#include <cmath>
#include <stdexcept>

namespace {

float dimension(float value) {
    if (!std::isfinite(value) || value < 0) throw std::invalid_argument("Invalid Oracle dimension");
    return value;
}

sdf_engine::Edit native_edit(const OracleEdit& source) {
    sdf_engine::Edit edit{};
    switch (source.op) {
    case OracleOp::Union: edit.op = sdf_engine::Operation::Union; break;
    case OracleOp::Difference: edit.op = sdf_engine::Operation::Difference; break;
    default: throw std::invalid_argument("Unknown Oracle operation");
    }
    edit.blend = sdf_engine::BlendMode::None;
    for (unsigned axis = 0; axis < 3; ++axis) {
        if (!std::isfinite(source.center[axis])) throw std::invalid_argument("Invalid Oracle center");
        edit.transform.position[axis] = source.center[axis];
    }

    switch (source.shape) {
    case OracleShape::Box:
        edit.type = sdf_engine::PrimitiveType::Box;
        for (unsigned axis = 0; axis < 3; ++axis) {
            edit.params[axis] = dimension(2 * source.size[axis]);
        }
        break;
    case OracleShape::Sphere:
        // Совпадающие центры и радиусы задают точную сферу в общем dispatch.
        edit.type = sdf_engine::PrimitiveType::Bicapsule;
        edit.params[0] = edit.params[1] = dimension(source.size[0]);
        break;
    case OracleShape::CylinderZ:
        edit.type = sdf_engine::PrimitiveType::Cylinder;
        edit.params[0] = dimension(source.size[0]);
        edit.params[1] = dimension(2 * source.size[1]);
        // Нативная ось цилиндра Y. Точная перестановка (x,z,-y) сохраняет геометрию S2
        // без округления поворота и оставляет масштаб и обратный масштаб равными 1.
        edit.transform.to_local[1][1] = 0;
        edit.transform.to_local[1][2] = 1;
        edit.transform.to_local[2][1] = -1;
        edit.transform.to_local[2][2] = 0;
        break;
    default: throw std::invalid_argument("Unknown Oracle shape");
    }
    return edit;
}

} // namespace

std::vector<sdf_engine::Edit> native_oracle_edits(std::span<const OracleEdit> edits) {
    std::vector<sdf_engine::Edit> result;
    result.reserve(edits.size());
    for (const auto& source : edits) result.push_back(native_edit(source));
    return result;
}
