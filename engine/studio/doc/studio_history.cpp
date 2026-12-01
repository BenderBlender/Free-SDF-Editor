#include "studio_history.h"
#include "mcsg_codec.h"

namespace sdf_studio::doc {

void StudioHistory::reset(const SceneDocument& doc, const SelectionState& sel) {
    dragging_ = false;
    entries_.clear();
    std::string blob = serialize_sdfdoc(doc);
    saved_blob_ = blob;
    entries_.push_back(Entry{doc, sel, std::move(blob), "Initial"});
    cursor_ = 0u;
}

bool StudioHistory::commit(std::string label, const SceneDocument& doc, const SelectionState& sel) {
    if (entries_.empty()) {
        reset(doc, sel);
        return false;
    }
    dragging_ = false;
    std::string blob = serialize_sdfdoc(doc);
    if (blob == entries_[cursor_].canonical_blob) {
        entries_[cursor_].sel = sel;
        return false;
    }
    if (cursor_ + 1u < entries_.size()) {
        entries_.erase(entries_.begin() + static_cast<ptrdiff_t>(cursor_ + 1u), entries_.end());
    }
    entries_.push_back(Entry{doc, sel, std::move(blob), std::move(label)});
    if (entries_.size() > kDefaultMaxEntries) {
        const size_t drop = entries_.size() - kDefaultMaxEntries;
        entries_.erase(entries_.begin(), entries_.begin() + static_cast<ptrdiff_t>(drop));
    }
    cursor_ = entries_.size() - 1u;
    return true;
}

void StudioHistory::begin_drag(std::string label, const SceneDocument& doc, const SelectionState& sel) {
    if (entries_.empty()) {
        reset(doc, sel);
    }
    if (dragging_) return;
    dragging_ = true;
    drag_start_ = Entry{doc, sel, serialize_sdfdoc(doc), std::move(label)};
}

bool StudioHistory::commit_drag(const SceneDocument& doc, const SelectionState& sel) {
    if (!dragging_) return false;
    dragging_ = false;
    std::string after_blob = serialize_sdfdoc(doc);
    if (after_blob == drag_start_.canonical_blob) {
        return false;
    }
    // Keep cursor snapshot exact if pre-drag baseline wasn't identical to cursor
    if (!entries_.empty() && drag_start_.canonical_blob != entries_[cursor_].canonical_blob) {
        entries_[cursor_] = drag_start_;
    }
    if (cursor_ + 1u < entries_.size()) {
        entries_.erase(entries_.begin() + static_cast<ptrdiff_t>(cursor_ + 1u), entries_.end());
    }
    entries_.push_back(Entry{doc, sel, std::move(after_blob), drag_start_.label});
    if (entries_.size() > kDefaultMaxEntries) {
        const size_t drop = entries_.size() - kDefaultMaxEntries;
        entries_.erase(entries_.begin(), entries_.begin() + static_cast<ptrdiff_t>(drop));
    }
    cursor_ = entries_.size() - 1u;
    return true;
}

bool StudioHistory::cancel_drag(SceneDocument& out_doc, SelectionState& out_sel) {
    if (!dragging_) return false;
    dragging_ = false;
    out_doc = drag_start_.doc;
    out_sel = drag_start_.sel;
    return true;
}

std::string StudioHistory::undo_label() const {
    return can_undo() ? entries_[cursor_].label : std::string();
}

std::string StudioHistory::redo_label() const {
    return can_redo() ? entries_[cursor_ + 1u].label : std::string();
}

bool StudioHistory::undo(SceneDocument& out_doc, SelectionState& out_sel) {
    if (!can_undo()) return false;
    dragging_ = false;
    --cursor_;
    out_doc = entries_[cursor_].doc;
    out_sel = entries_[cursor_].sel;
    return true;
}

bool StudioHistory::redo(SceneDocument& out_doc, SelectionState& out_sel) {
    if (!can_redo()) return false;
    dragging_ = false;
    ++cursor_;
    out_doc = entries_[cursor_].doc;
    out_sel = entries_[cursor_].sel;
    return true;
}

void StudioHistory::mark_saved(const SceneDocument& doc) {
    saved_blob_ = serialize_sdfdoc(doc);
}

bool StudioHistory::is_dirty() const noexcept {
    if (entries_.empty() || cursor_ >= entries_.size()) return false;
    return entries_[cursor_].canonical_blob != saved_blob_;
}

} // namespace sdf_studio::doc
