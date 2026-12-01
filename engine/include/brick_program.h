#pragma once

#include "edit_bvh.h"
#include "sdf_cpu_api.h"
#include "sdf_types.h"

#include <cstdint>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

namespace sdf {

enum class BrickInstructionKind : uint32_t { Begin = 0, Edit = 1, End = 2, ResetToPositiveBand = 3 };

enum class CullingMode : uint32_t {
    // S4 exact axis-permutation whitelist (Box, Cylinder, sphere-Bicapsule, scale == 1).
    StrictExact = 0,
    // S6+ conservative world bounds across all 14 primitives (including RoundCone) and arbitrary transforms/scales.
    ConservativeAll = 1
};

struct BrickInstruction {
    BrickInstructionKind kind;
    uint32_t edit_index = 0;
    sdf_engine::Operation op = sdf_engine::Operation::Union;
    sdf_engine::BlendMode blend = sdf_engine::BlendMode::None;
    float k = 0;
};
static_assert(std::is_trivially_copyable_v<BrickInstruction> && std::is_standard_layout_v<BrickInstruction>);
static_assert(sizeof(BrickInstruction) == 20 && offsetof(BrickInstruction, kind) == 0);
static_assert(offsetof(BrickInstruction, edit_index) == 4 && offsetof(BrickInstruction, op) == 8);
static_assert(offsetof(BrickInstruction, blend) == 12 && offsetof(BrickInstruction, k) == 16);

struct SelectedBrickProgram {
    std::vector<BrickInstruction> instructions;
    float evaluation_band = 0.0f;
};

// Computes conservative local-to-world influence AABB for any finite primitive + blend radius + expansion band.
// Returns std::nullopt if the edit is infinite/unrepresentable or has degenerate/non-orthonormal transform.
std::optional<Bounds3> conservative_influence_bounds(const sdf_engine::Edit& edit,
                                                     const Bounds3& geometry_bounds,
                                                     float threshold_band);

class BrickProgram {
public:
    // Edit ссылается на запись правки. op, blend и k задают операцию только для End.
    // ResetToPositiveBand создаётся при отборе, в исходном стеке он недопустим.
    // Примитивы используют параметры dispatch и трансформы из make_transform.
    BrickProgram(std::span<const sdf_engine::Edit> edits,
                 std::span<const BrickInstruction> instructions,
                 float band,
                 CullingMode mode = CullingMode::ConservativeAll);

    std::vector<BrickInstruction> select(const Bounds3& region) const;
    // Локальный отбор с фиксированной точкой W_local для устранения линейного раздувания на длинных сценах (S6).
    SelectedBrickProgram select_local(const Bounds3& region) const;

    float eval_full(Vec3 point) const;
    std::span<const sdf_engine::Edit> edits() const { return edits_; }
    float band() const { return band_; }
    float evaluation_band() const { return evaluation_band_; }
    CullingMode culling_mode() const { return mode_; }

    // Равенство с eval_full гарантируется для результата select этого объекта
    // в точке из переданной select рамки. Ошибки структуры дают invalid_argument.
    // Промежуточная полоса учитывает последующие сопряжения; band ограничивает
    // только возвращаемое значение. NaN даёт domain_error.
    float eval_selected(std::span<const BrickInstruction> selected, Vec3 point) const;
    float eval_selected_with_band(std::span<const BrickInstruction> selected, float eval_band, Vec3 point) const;

private:
    static constexpr unsigned max_group_depth = 8;

    struct GroupSpan {
        uint32_t begin_seq = 0;
        uint32_t end_seq = 0;
        uint32_t parent_idx = UINT32_MAX;
        Bounds3 bounds{};
        bool has_bounds = false;
        bool unbounded = false;
        bool is_intersect = false;
        float end_k = 0.0f;
    };

    void ensure_global_bvh() const;

    CullingMode mode_ = CullingMode::ConservativeAll;
    std::vector<sdf_engine::Edit> edits_;
    std::vector<BrickInstruction> instructions_;
    float band_;
    float evaluation_band_;
    mutable std::once_flag bvh_once_;
    mutable EditBVH bvh_;
    EditBVH local_bvh_;
    mutable std::vector<uint32_t> indexed_edits_;
    std::vector<uint32_t> local_indexed_edits_;
    mutable std::vector<bool> has_influence_bounds_;
    std::vector<bool> has_local_bounds_;
    std::vector<Bounds3> all_local_bounds_;
    std::vector<std::vector<uint32_t>> edit_to_seqs_;
    std::vector<uint32_t> unindexed_seqs_;
    std::vector<std::pair<uint32_t, uint32_t>> intersect_seqs_;
    std::vector<GroupSpan> groups_;
    std::vector<uint32_t> seq_to_group_;
};

} // namespace sdf
