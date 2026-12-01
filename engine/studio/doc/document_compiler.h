#pragma once

#include "scene_document.h"
#include "engine.h"

#include <cstdint>
#include <string>
#include <vector>

namespace sdf_studio::doc {

enum class DiagnosticKind : uint32_t {
    MirroredMatrix = 0,          // r имел det < 0 (обработано ортогональным отражением без искажений)
    AnisotropicApproximation,    // s анизотропен для радиального/сферического примитива (уточняется в P5.4)
    ApproximatedShape,           // jt/bezier/bpoly/polygon/triangle/revolve аппроксимирован в рамках P-004
    MissingGroupReference,
    DepthLimitExceeded,          // вложенность групп достигла предела 8; обёртка невозможна без искажения
    KaleidoscopeCopyCap,         // калейдоскоп+зеркало превысили лимит 32 копии (или k_count > 16)
    ArrayCycleOrInvalidPath,     // цикл или вырожденная кривая в Path Array
    ArrayLimitClamped,           // число инстансов/эдитов/групп ограничено защитным порогом
    NonUniformParentScale,       // родительская папка содержала неоднородный масштаб — приведён к UniformOnly
};

struct CompileDiagnostic {
    DiagnosticKind kind = DiagnosticKind::ApproximatedShape;
    uint32_t object_id = 0;
    uint32_t op_id = 0;
    std::string message;
};

struct CompileStats {
    uint32_t compiled_objects = 0;
    uint32_t compiled_folders = 0;
    uint32_t skipped_empty_objects = 0;
    uint32_t compiled_ops = 0;
    uint32_t mirrored_matrices = 0;
    uint32_t anisotropic_warnings = 0;
    uint32_t approximated_shapes = 0;
    uint32_t depth_limit_warnings = 0;
    uint32_t kaleidoscope_cap_warnings = 0;
    uint32_t array_warnings = 0;
    uint32_t emitted_edits = 0;
    uint32_t emitted_groups = 0;
    uint32_t max_depth = 0;
};

struct PickMapping {
    sdf_engine::Engine::EditID gpu_edit_id = 0;
    uint32_t object_id = 0;
    uint32_t group_id = 0;
    uint32_t op_id = 0;
    bool mirror_x_copy = false;
    uint8_t mirror_copy_mask = 0; // bit 0=X, 1=Y, 2=Z
    uint32_t array_index = 0;
    bool array_from_object = false;
};

inline bool is_axis_self_symmetric(const CsgOpNode& node, int axis) noexcept {
    if (axis < 0 || axis > 2) return false;
    if (node.type == "stroke") return node.stroke_samples.empty();
    if (node.has_half && (node.half_mask & (1u << axis)) != 0u) return false;
    if (node.type == "triangle") {
        // Asymmetric top_v% shifts apex along local X
        if (axis == 0) {
            for (const auto& ef : node.extra_fields) {
                if (ef.key == "top_v%" && std::abs(std::strtod(ef.value.c_str(), nullptr)) > 1e-4) return false;
            }
        }
    }
    if (std::abs(node.transform.t[axis]) > 1e-2f) return false;
    const auto& r = node.transform.r;
    // Check orthogonality alignment of node axis with document axis: row `axis` and col `axis` off-diagonals small.
    const int i1 = (axis + 1) % 3;
    const int i2 = (axis + 2) % 3;
    return std::abs(r[axis * 3 + i1]) < 1e-3f && std::abs(r[axis * 3 + i2]) < 1e-3f &&
           std::abs(r[i1 * 3 + axis]) < 1e-3f && std::abs(r[i2 * 3 + axis]) < 1e-3f;
}

inline bool is_x_self_symmetric(const CsgOpNode& node) noexcept {
    return is_axis_self_symmetric(node, 0);
}

struct CompiledStudioScene {
    std::vector<sdf_engine::Edit> world_edits;
    std::vector<sdf_engine::Engine::EditID> gpu_to_edit_id;
    std::vector<sdf::BrickInstruction> instructions;
    std::vector<sdf_engine::PaintStamp> paint_stamps;
    std::vector<sdf_engine::MaterialShaderDesc> materials;
    std::vector<sdf_engine::ContourSegGPU> contours;
    std::vector<PickMapping> pick_map;
    std::vector<CompileDiagnostic> diagnostics;
    CompileStats stats{};
    bool has_bounds = false;
    std::array<float, 3> bounds_min{-32.0f, -32.0f, -32.0f};
    std::array<float, 3> bounds_max{32.0f, 32.0f, 32.0f};

    sdf_engine::Engine::CompiledSceneInput as_engine_input() const noexcept {
        return sdf_engine::Engine::CompiledSceneInput{
            world_edits,
            gpu_to_edit_id,
            instructions,
            paint_stamps,
            materials,
            contours,
        };
    }

    const PickMapping* find_pick(sdf_engine::Engine::EditID id) const noexcept;
};

struct CompileOptions {
    bool wrap_each_object = true;
    float max_object_size_mm = 4000.0f;
    uint32_t max_compiled_edits = 16384u;
    uint32_t max_compiled_groups = 960u;
};

CompiledStudioScene compile_document(const SceneDocument& doc, const CompileOptions& opts = {});

} // namespace sdf_studio::doc
