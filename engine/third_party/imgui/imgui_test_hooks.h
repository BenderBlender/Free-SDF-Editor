#pragma once

#include <cstdint>
#include "imgui.h"
#include "imgui_internal.h"

namespace sdf_imgui_hooks {

struct ItemSemantics {
    const char* display_label = nullptr;
    const char* hint = nullptr;
    const char* role = nullptr;
    const char* value = nullptr;
    const char* asset_id = nullptr;
    uint32_t object_id = 0u;
    uint32_t op_id = 0u;
};

using ItemAddCallbackFn = void(*)(ImGuiContext* ctx, ImGuiID id, const ImRect& bb, const ImGuiLastItemData* item_data, void* user_data);
using ItemInfoCallbackFn = void(*)(ImGuiContext* ctx, ImGuiID id, const char* label, ImGuiItemStatusFlags flags, void* user_data);
using ItemSemanticsCallbackFn = void(*)(ImGuiContext* ctx, ImGuiID id, const ItemSemantics& sem, void* user_data);

void set_callbacks(ItemAddCallbackFn on_add, ItemInfoCallbackFn on_info, void* user_data) noexcept;
void set_semantics_callback(ItemSemanticsCallbackFn on_semantics, void* user_data) noexcept;
void emit_item_semantics(ImGuiContext* ctx, ImGuiID id, const ItemSemantics& sem) noexcept;

} // namespace sdf_imgui_hooks
