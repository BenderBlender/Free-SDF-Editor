#include "imgui_test_hooks.h"

namespace {
sdf_imgui_hooks::ItemAddCallbackFn g_on_add = nullptr;
sdf_imgui_hooks::ItemInfoCallbackFn g_on_info = nullptr;
void* g_user_data = nullptr;
sdf_imgui_hooks::ItemSemanticsCallbackFn g_on_semantics = nullptr;
void* g_sem_user_data = nullptr;
} // namespace

namespace sdf_imgui_hooks {

void set_callbacks(ItemAddCallbackFn on_add, ItemInfoCallbackFn on_info, void* user_data) noexcept {
    g_on_add = on_add;
    g_on_info = on_info;
    g_user_data = user_data;
}

void set_semantics_callback(ItemSemanticsCallbackFn on_semantics, void* user_data) noexcept {
    g_on_semantics = on_semantics;
    g_sem_user_data = user_data;
}

void emit_item_semantics(ImGuiContext* ctx, ImGuiID id, const ItemSemantics& sem) noexcept {
    if (g_on_semantics && ctx && id != 0) {
        g_on_semantics(ctx, id, sem, g_sem_user_data);
    }
}

} // namespace sdf_imgui_hooks

void ImGuiTestEngineHook_ItemAdd(ImGuiContext* ctx, ImGuiID id, const ImRect& bb, const ImGuiLastItemData* item_data) {
    if (g_on_add) g_on_add(ctx, id, bb, item_data, g_user_data);
}

void ImGuiTestEngineHook_ItemInfo(ImGuiContext* ctx, ImGuiID id, const char* label, ImGuiItemStatusFlags flags) {
    if (g_on_info) g_on_info(ctx, id, label, flags, g_user_data);
}

void ImGuiTestEngineHook_Log(ImGuiContext* /*ctx*/, const char* /*fmt*/, ...) {
}

const char* ImGuiTestEngine_FindItemDebugLabel(ImGuiContext* /*ctx*/, ImGuiID /*id*/) {
    return nullptr;
}
