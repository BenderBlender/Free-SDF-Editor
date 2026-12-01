#pragma once

#include "scene_document.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace sdf_studio::doc {

enum class CurveEditSubMode : uint8_t {
    Whole = 0,
    Spine = 1,
    Sections = 2,
};

struct SelectionState {
    uint32_t object_id = 0;
    uint32_t op_id = 0;
    std::vector<uint32_t> selected_object_ids; // multi-selection in OBJECTS / World
    std::vector<uint32_t> selected_op_ids;     // multi-selection in CSG STACK / Shape
    bool shape_mode = false; // false = World/Object mode, true = Shape mode (Tab toggle)
    bool mirror_x_side = false; // true when Mirror X (-X copy) was clicked/targeted
    uint8_t mirror_copy_mask = 0; // bitmask of mirrored axes clicked (bit0=X, bit1=Y, bit2=Z)
    int32_t curve_point_idx = -1; // selected control point index in active tube/pipe/bezier curve (-1 = whole op)
    int32_t bpoly_vert_idx = -1;  // selected vertex index in active bpoly contour (-1 = whole op)
    CurveEditSubMode tube_sub_mode = CurveEditSubMode::Whole; // 3-tier Loft/Tube submode: Whole | Spine | Sections
    int32_t loft_station_idx = -1; // selected Loft cross-section station (-1 = none)
    int32_t loft_vert_idx = -1;    // selected vertex index on active Loft station (-1 = station frame)
};

class StudioHistory {
public:
    static constexpr size_t kDefaultMaxEntries = 256u;

    void reset(const SceneDocument& doc, const SelectionState& sel);

    // Records a committed discrete edit if state actually changed. Drops any redo tail.
    bool commit(std::string label, const SceneDocument& doc, const SelectionState& sel);

    // Captures "before" snapshot once before an interactive drag / slider gesture.
    void begin_drag(std::string label, const SceneDocument& doc, const SelectionState& sel);
    bool is_dragging() const noexcept { return dragging_; }

    // Commits exactly 1 undo step if document changed since begin_drag(); returns true if pushed.
    bool commit_drag(const SceneDocument& doc, const SelectionState& sel);

    // Restores "before" snapshot (e.g., Esc during drag).
    bool cancel_drag(SceneDocument& out_doc, SelectionState& out_sel);

    bool can_undo() const noexcept { return cursor_ > 0u; }
    bool can_redo() const noexcept { return (cursor_ + 1u) < entries_.size(); }
    size_t undo_count() const noexcept { return cursor_; }
    size_t redo_count() const noexcept { return (entries_.size() > cursor_ + 1u) ? (entries_.size() - cursor_ - 1u) : 0u; }

    std::string undo_label() const;
    std::string redo_label() const;

    bool undo(SceneDocument& out_doc, SelectionState& out_sel);
    bool redo(SceneDocument& out_doc, SelectionState& out_sel);

    void mark_saved(const SceneDocument& doc);
    bool is_dirty() const noexcept;

private:
    struct Entry {
        SceneDocument doc;
        SelectionState sel;
        std::string canonical_blob;
        std::string label;
    };

    std::vector<Entry> entries_;
    size_t cursor_ = 0;
    bool dragging_ = false;
    Entry drag_start_{};
    std::string saved_blob_;
};

} // namespace sdf_studio::doc
