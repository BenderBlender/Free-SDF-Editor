#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "studio_app.h"
#include "studio_icons.h"
#include "imgui_internal.h"
#include "imgui_test_hooks.h"
#include "doc/contour_builder.h"
#include "export_obj.h"
#include "sdf_cpu_api.h"
#include "sdf_bounds.h"

#include <windows.h>
#include <commdlg.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <unordered_map>

namespace sdf_studio {

namespace {

const char* debug_view_name(sdf_engine::DebugView v) {
    switch (v) {
    case sdf_engine::DebugView::Clay: return "Clay";
    case sdf_engine::DebugView::Bricks: return "Bricks";
    case sdf_engine::DebugView::Levels: return "LOD Levels";
    case sdf_engine::DebugView::Steps: return "Steps";
    case sdf_engine::DebugView::ErrorVsOracle: return "Error";
    case sdf_engine::DebugView::Normals: return "Normals";
    case sdf_engine::DebugView::FrameBricks: return "Frame Bricks";
    case sdf_engine::DebugView::Shaded: return "Shaded";
    case sdf_engine::DebugView::PathRender: return "PathRender";
    }
    return "Clay";
}

struct ShaderPresetDef {
    const char* label;
    uint32_t shader_type;
    uint32_t proc_mode;
    uint32_t flags;
    float rough;
    float metal;
    float emit;
    float ior;
    float coat_w;
    float coat_r;
    float sss_r;
    float proc_scale;
    float proc_str;
    float proc_det;
    float bump;
    float wear;
    float cav;
    float sec_rd;
    float warp;
    float alb_ov;
    std::array<float, 3> alb;
    std::array<float, 3> sec;
    std::array<float, 3> tint;
};

static constexpr ShaderPresetDef kMaterialPresets[12] = {
    {"Plastic",   0u, 0u, 1u,              0.38f, 0.00f, 0.00f, 1.48f, 0.00f, 0.08f, 2.0f, 0.20f, 0.30f, 3.0f, 0.10f, 0.00f, 0.00f, 0.15f, 0.00f, 0.00f, {0.78f,0.78f,0.78f}, {0.18f,0.20f,0.24f}, {0.90f,0.95f,0.98f}},
    {"CarPaint",  1u, 0u, 1u,              0.24f, 0.35f, 0.00f, 1.52f, 0.95f, 0.04f, 2.0f, 0.20f, 0.30f, 3.0f, 0.10f, 0.00f, 0.00f, 0.10f, 0.00f, 0.00f, {0.82f,0.14f,0.14f}, {0.10f,0.12f,0.16f}, {0.96f,0.98f,1.00f}},
    {"Chrome",    0u, 0u, 1u | 32u,        0.02f, 1.00f, 0.00f, 2.20f, 0.00f, 0.02f, 2.0f, 0.20f, 0.00f, 3.0f, 0.00f, 0.00f, 0.00f, 0.00f, 0.00f, 1.00f, {0.93f,0.95f,0.98f}, {0.50f,0.52f,0.55f}, {0.96f,0.98f,1.00f}},
    {"Gold",      0u, 0u, 1u | 32u,        0.14f, 1.00f, 0.00f, 2.10f, 0.00f, 0.05f, 2.0f, 0.20f, 0.00f, 3.0f, 0.00f, 0.00f, 0.00f, 0.00f, 0.00f, 1.00f, {0.96f,0.76f,0.32f}, {0.42f,0.28f,0.08f}, {1.00f,0.88f,0.55f}},
    {"Brushed",   4u, 3u, 1u | 8u | 32u,   0.24f, 0.95f, 0.00f, 1.90f, 0.85f, 0.06f, 2.0f, 1.40f, 0.25f, 3.5f, 0.14f, 0.00f, 0.00f, 0.12f, 0.05f, 0.85f, {0.74f,0.77f,0.81f}, {0.52f,0.55f,0.60f}, {0.88f,0.92f,0.96f}},
    {"Glass",     2u, 0u, 1u,              0.03f, 0.00f, 0.00f, 1.52f, 0.00f, 0.06f, 2.0f, 0.20f, 0.00f, 3.0f, 0.00f, 0.00f, 0.00f, 0.00f, 0.00f, 0.00f, {0.82f,0.96f,0.99f}, {0.40f,0.60f,0.70f}, {0.72f,0.94f,0.99f}},
    {"Wax/SSS",   3u, 0u, 1u,              0.38f, 0.00f, 0.00f, 1.42f, 0.00f, 0.08f, 4.8f, 0.20f, 0.00f, 3.0f, 0.00f, 0.00f, 0.25f, 0.00f, 0.00f, 0.00f, {0.56f,0.92f,0.72f}, {0.25f,0.55f,0.38f}, {0.98f,0.52f,0.42f}},
    {"Neon",      5u, 0u, 1u,              0.15f, 0.00f, 2.80f, 1.45f, 0.00f, 0.05f, 2.0f, 0.20f, 0.00f, 3.0f, 0.00f, 0.00f, 0.00f, 0.00f, 0.00f, 0.00f, {0.20f,0.88f,1.00f}, {0.05f,0.30f,0.40f}, {0.45f,0.95f,1.00f}},
    {"Velvet",    6u, 0u, 1u,              0.84f, 0.00f, 0.00f, 1.38f, 0.00f, 0.12f, 2.0f, 0.20f, 0.00f, 3.0f, 0.00f, 0.00f, 0.35f, 0.00f, 0.00f, 0.00f, {0.42f,0.22f,0.52f}, {0.22f,0.12f,0.30f}, {0.92f,0.72f,1.00f}},
    {"Toon",      7u, 0u, 1u,              0.50f, 0.00f, 0.00f, 1.45f, 0.00f, 0.08f, 2.0f, 0.20f, 0.00f, 3.0f, 0.00f, 0.00f, 0.20f, 0.00f, 0.00f, 0.00f, {0.92f,0.65f,0.30f}, {0.30f,0.22f,0.12f}, {0.98f,0.98f,1.00f}},
    {"WearMtl",   0u, 1u, 1u|2u|4u|8u|32u, 0.32f, 0.78f, 0.00f, 1.65f, 0.00f, 0.08f, 2.0f, 0.28f, 0.42f, 4.0f, 0.22f, 0.78f, 0.60f, 0.22f, 0.35f, 0.85f, {0.26f,0.34f,0.28f}, {0.15f,0.19f,0.16f}, {0.88f,0.90f,0.94f}},
    {"Carbon",    0u, 2u, 1u|8u|16u|32u,   0.22f, 0.25f, 0.00f, 1.55f, 0.50f, 0.05f, 2.0f, 0.85f, 0.85f, 3.0f, 0.26f, 0.15f, 0.30f, 0.20f, 0.00f, 1.00f, {0.16f,0.17f,0.19f}, {0.07f,0.08f,0.10f}, {0.82f,0.86f,0.92f}},
};

sdf_engine::MaterialShaderDesc material_def_to_desc(const doc::MaterialDef& md) {
    sdf_engine::MaterialShaderDesc sd{};
    sd.shader_type = static_cast<sdf_engine::MaterialShaderType>(std::min<uint32_t>(md.shader_type, 7u));
    sd.proc_mode = static_cast<sdf_engine::MaterialProcMode>(std::min<uint32_t>(md.proc_mode, 6u));
    sd.flags = md.flags;
    sd.ior = md.ior;
    sd.roughness = md.rough;
    sd.metallic = md.metal;
    sd.emission = md.emit;
    sd.coat_weight = md.coat_weight;
    sd.coat_roughness = md.coat_rough;
    sd.sss_radius = md.sss_radius;
    sd.proc_scale = md.proc_scale;
    sd.proc_strength = md.proc_strength;
    sd.proc_detail = md.proc_detail;
    sd.bump_strength = md.bump_strength;
    sd.edge_wear = md.edge_wear;
    sd.cavity_strength = md.cavity_strength;
    sd.secondary_rgb = md.secondary_rgb;
    sd.sec_rough_delta = md.sec_rough_delta;
    sd.tint_rgb = md.tint_rgb;
    sd.spec_tint = md.spec_tint;
    sd.proc_offset = md.proc_offset;
    sd.proc_warp = md.proc_warp;
    sd.albedo_rgb = md.albedo_rgb;
    sd.albedo_override = md.albedo_override;
    return sd;
}

inline void annotate_ui_item(const char* display_label,
                             const char* hint = nullptr,
                             const char* role = nullptr,
                             const char* value = nullptr,
                             const char* asset_id = nullptr,
                             uint32_t object_id = 0u,
                             uint32_t op_id = 0u) noexcept {
    ImGuiContext* ctx = ImGui::GetCurrentContext();
    if (!ctx || !ctx->TestEngineHookItems) return;
    const ImGuiID id = ImGui::GetItemID();
    if (id == 0) return;
    sdf_imgui_hooks::ItemSemantics sem{};
    sem.display_label = display_label;
    sem.hint = hint;
    sem.role = role;
    sem.value = value;
    sem.asset_id = asset_id;
    sem.object_id = object_id;
    sem.op_id = op_id;
    sdf_imgui_hooks::emit_item_semantics(ctx, id, sem);
}

bool studio_icon_button(ImTextureID atlas,
                        const char* str_id,
                        StudioIconId icon,
                        const ImVec2& btn_size,
                        float icon_px,
                        const char* text_if_wide,
                        bool active = false,
                        const ImVec4& active_col = ImVec4(0.227f, 0.494f, 0.941f, 1.0f),
                        const ImVec4& tint_col = ImVec4(0.92f, 0.93f, 0.95f, 1.0f)) {
    if (active) ImGui::PushStyleColor(ImGuiCol_Button, active_col);
    const bool draw_text = (text_if_wide && text_if_wide[0] != '\0' && (atlas == 0 || btn_size.x >= 44.0f));
    bool clicked = false;
    if (draw_text && atlas == 0) {
        clicked = ImGui::Button(text_if_wide, btn_size);
    } else {
        clicked = ImGui::Button(str_id, btn_size);
    }
    if (active) ImGui::PopStyleColor();

    if (atlas != 0) {
        const ImVec2 p0 = ImGui::GetItemRectMin();
        const ImVec2 p1 = ImGui::GetItemRectMax();
        const float bw = p1.x - p0.x;
        const float bh = p1.y - p0.y;
        const float isz = std::min(icon_px, std::min(bw - 4.0f, bh - 2.0f));
        const IconUvRect uv = icon_uv_rect(icon);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float ix = draw_text ? (p0.x + 5.0f) : (p0.x + 0.5f * (bw - isz));
        const float iy = p0.y + 0.5f * (bh - isz);
        dl->PushClipRect(ImVec2(p0.x + 2.0f, p0.y), ImVec2(std::max(p0.x + 3.0f, p1.x - 2.0f), p1.y), true);
        dl->AddImage(ImTextureRef(atlas),
                     ImVec2(ix, iy),
                     ImVec2(ix + isz, iy + isz),
                     ImVec2(uv.u0, uv.v0),
                     ImVec2(uv.u1, uv.v1),
                     ImGui::GetColorU32(tint_col));
        if (draw_text) {
            const ImVec2 ts = ImGui::CalcTextSize(text_if_wide);
            const float tx = ix + isz + 4.0f;
            const float ty = p0.y + 0.5f * (bh - ts.y);
            dl->AddText(ImVec2(tx, ty), ImGui::GetColorU32(ImGuiCol_Text), text_if_wide);
        }
        dl->PopClipRect();
    }
    if (text_if_wide && text_if_wide[0] != '\0') {
        annotate_ui_item(text_if_wide, nullptr, active ? "toggle_active" : "button");
    }
    return clicked;
}

bool wrap_op_in_subgroup(doc::SceneDocument& doc,
                         std::vector<doc::CsgOpNode>& ops,
                         uint32_t target_id,
                         uint32_t* out_grp_id) {
    for (size_t i = 0; i < ops.size(); ++i) {
        if (ops[i].id == target_id) {
            if (ops[i].type == "group") {
                if (out_grp_id) *out_grp_id = ops[i].id;
                return true;
            }
            doc::CsgOpNode g = doc::make_basic_op(doc, "group", ops[i].mode);
            const std::string base = ops[i].name.empty() ? ops[i].type : ops[i].name;
            g.name = base + "_Grp";
            g.has_blend = ops[i].has_blend;
            g.blend = ops[i].blend;
            g.blend_style = ops[i].blend_style;
            g.blend_chamfer = ops[i].blend_chamfer;
            doc::CsgOpNode ch = std::move(ops[i]);
            ch.mode.clear();
            ch.has_blend = false;
            ch.blend = 0.0f;
            ch.blend_style = 0u;
            ch.blend_chamfer = false;
            g.children.push_back(std::move(ch));
            const uint32_t gid = g.id;
            ops[i] = std::move(g);
            if (out_grp_id) *out_grp_id = gid;
            return true;
        }
        if (!ops[i].children.empty() && wrap_op_in_subgroup(doc, ops[i].children, target_id, out_grp_id)) {
            return true;
        }
    }
    return false;
}

uint32_t add_child_box_to_op(doc::SceneDocument& doc,
                             std::vector<doc::CsgOpNode>& ops,
                             uint32_t target_id) {
    auto* tgt = doc::find_op_recursive(ops, target_id);
    if (!tgt) return 0u;
    if (tgt->type != "group") {
        uint32_t gid = 0u;
        if (!wrap_op_in_subgroup(doc, ops, target_id, &gid)) return 0u;
        tgt = doc::find_op_recursive(ops, gid);
        if (!tgt) return 0u;
    }
    doc::CsgOpNode child = doc::make_basic_op(doc, "cube", "");
    child.name = "ChildBox_" + std::to_string(child.id);
    const uint32_t cid = child.id;
    tgt->children.push_back(std::move(child));
    return cid;
}

void studio_icon_badge(ImTextureID atlas, StudioIconId icon, float sz = 14.0f,
                       const ImVec4& tint = ImVec4(0.47f, 0.75f, 0.63f, 1.0f)) {
    if (atlas == 0) return;
    const IconUvRect uv = icon_uv_rect(icon);
    ImGui::Dummy(ImVec2(sz, sz));
    ImGui::GetWindowDrawList()->AddImage(
        ImTextureRef(atlas), ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
        ImVec2(uv.u0, uv.v0), ImVec2(uv.u1, uv.v1), ImGui::GetColorU32(tint));
    ImGui::SameLine(0.0f, 4.0f);
}

bool block_dialog_if_disabled(bool disabled,
                             uint64_t* blocked_count,
                             std::string* status_out,
                             const char* dialog_kind) {
    if (!disabled) return false;
    if (blocked_count) ++(*blocked_count);
    if (status_out) {
        *status_out = std::string("OS file dialog blocked (--no-dialogs): ") + dialog_kind;
    }
    return true;
}

bool save_obj_file_dialog(void* hwnd_ptr,
                          std::filesystem::path& out_path,
                          bool disabled = false,
                          uint64_t* blocked_count = nullptr,
                          std::string* status_out = nullptr) {
    if (block_dialog_if_disabled(disabled, blocked_count, status_out, "Export OBJ")) return false;
    wchar_t buf[MAX_PATH] = L"model.obj";
    OPENFILENAMEW sfn{};
    sfn.lStructSize = sizeof(sfn);
    sfn.hwndOwner = static_cast<HWND>(hwnd_ptr);
    sfn.lpstrFilter = L"Wavefront OBJ (*.obj)\0*.obj\0All Files (*.*)\0*.*\0";
    sfn.lpstrDefExt = L"obj";
    sfn.lpstrFile = buf;
    sfn.nMaxFile = MAX_PATH;
    sfn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
    if (GetSaveFileNameW(&sfn)) {
        out_path = buf;
        return true;
    }
    return false;
}

bool open_json_file_dialog(void* hwnd_ptr,
                           std::filesystem::path& out_path,
                           bool disabled = false,
                           uint64_t* blocked_count = nullptr,
                           std::string* status_out = nullptr) {
    if (block_dialog_if_disabled(disabled, blocked_count, status_out, "Load Rig JSON")) return false;
    wchar_t buf[MAX_PATH] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = static_cast<HWND>(hwnd_ptr);
    ofn.lpstrFilter = L"Creature Rig JSON (*.json)\0*.json\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) {
        out_path = buf;
        return true;
    }
    return false;
}

bool save_json_file_dialog(void* hwnd_ptr,
                           std::filesystem::path& out_path,
                           bool disabled = false,
                           uint64_t* blocked_count = nullptr,
                           std::string* status_out = nullptr) {
    if (block_dialog_if_disabled(disabled, blocked_count, status_out, "Save Rig JSON")) return false;
    wchar_t buf[MAX_PATH] = L"creature.json";
    OPENFILENAMEW sfn{};
    sfn.lStructSize = sizeof(sfn);
    sfn.hwndOwner = static_cast<HWND>(hwnd_ptr);
    sfn.lpstrFilter = L"Creature Rig JSON (*.json)\0*.json\0All Files (*.*)\0*.*\0";
    sfn.lpstrDefExt = L"json";
    sfn.lpstrFile = buf;
    sfn.nMaxFile = MAX_PATH;
    sfn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
    if (GetSaveFileNameW(&sfn)) {
        out_path = buf;
        return true;
    }
    return false;
}

bool open_image_file_dialog(void* hwnd_ptr,
                            std::filesystem::path& out_path,
                            bool disabled = false,
                            uint64_t* blocked_count = nullptr,
                            std::string* status_out = nullptr) {
    if (block_dialog_if_disabled(disabled, blocked_count, status_out, "Load Reference Image")) return false;
    wchar_t buf[MAX_PATH] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = static_cast<HWND>(hwnd_ptr);
    ofn.lpstrFilter = L"Reference Images (*.png;*.jpg;*.jpeg;*.bmp)\0*.png;*.jpg;*.jpeg;*.bmp\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) {
        out_path = buf;
        return true;
    }
    return false;
}

bool open_hdr_file_dialog(void* hwnd_ptr,
                          std::filesystem::path& out_path,
                          bool disabled = false,
                          uint64_t* blocked_count = nullptr,
                          std::string* status_out = nullptr) {
    if (block_dialog_if_disabled(disabled, blocked_count, status_out, "Browse HDRI")) return false;
    wchar_t buf[MAX_PATH] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = static_cast<HWND>(hwnd_ptr);
    ofn.lpstrFilter = L"Radiance HDR (*.hdr)\0*.hdr\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) {
        out_path = buf;
        return true;
    }
    return false;
}

bool save_png_file_dialog(void* hwnd_ptr,
                          std::filesystem::path& out_path,
                          bool disabled = false,
                          uint64_t* blocked_count = nullptr,
                          std::string* status_out = nullptr) {
    if (block_dialog_if_disabled(disabled, blocked_count, status_out, "Save PNG")) return false;
    wchar_t buf[MAX_PATH] = L"render_output.png";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = static_cast<HWND>(hwnd_ptr);
    ofn.lpstrFilter = L"PNG Image (*.png)\0*.png\0";
    ofn.lpstrDefExt = L"png";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
    if (GetSaveFileNameW(&ofn)) {
        out_path = buf;
        return true;
    }
    return false;
}

bool write_rgba_png_file(const std::filesystem::path& path,
                         uint32_t w,
                         uint32_t h,
                         const std::vector<uint8_t>& rgba,
                         std::string* out_error = nullptr) {
    if (w == 0u || h == 0u || rgba.size() != size_t(w) * size_t(h) * 4u) {
        if (out_error) *out_error = "Invalid RGBA image buffer";
        return false;
    }
    std::error_code ec;
    if (!path.parent_path().empty()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }
    auto write_be32 = [](std::vector<uint8_t>& out, uint32_t v) {
        out.push_back(uint8_t((v >> 24) & 0xffu));
        out.push_back(uint8_t((v >> 16) & 0xffu));
        out.push_back(uint8_t((v >> 8) & 0xffu));
        out.push_back(uint8_t(v & 0xffu));
    };
    auto crc32 = [](const uint8_t* p, size_t n) -> uint32_t {
        uint32_t c = 0xffffffffu;
        for (size_t i = 0; i < n; ++i) {
            c ^= p[i];
            for (int b = 0; b < 8; ++b) c = (c >> 1) ^ ((c & 1u) ? 0xedb88320u : 0u);
        }
        return c ^ 0xffffffffu;
    };
    auto add_chunk = [&](std::vector<uint8_t>& out, const char tag[4], const uint8_t* data, size_t n) {
        write_be32(out, uint32_t(n));
        const size_t s = out.size();
        out.insert(out.end(), tag, tag + 4);
        if (n > 0u) out.insert(out.end(), data, data + n);
        write_be32(out, crc32(out.data() + s, 4u + n));
    };

    const size_t raw_row = 1u + size_t(w) * 4u;
    std::vector<uint8_t> raw(raw_row * size_t(h), 0u);
    for (uint32_t y = 0; y < h; ++y) {
        std::memcpy(&raw[size_t(y) * raw_row + 1u], &rgba[size_t(y) * size_t(w) * 4u], size_t(w) * 4u);
    }
    std::vector<uint8_t> z;
    z.push_back(0x78u);
    z.push_back(0x01u);
    uint32_t s1 = 1u, s2 = 0u;
    size_t pos = 0u;
    while (pos < raw.size()) {
        const size_t blk = std::min<size_t>(65535u, raw.size() - pos);
        const bool last = (pos + blk >= raw.size());
        z.push_back(last ? 1u : 0u);
        z.push_back(uint8_t(blk & 0xffu));
        z.push_back(uint8_t((blk >> 8) & 0xffu));
        const uint16_t nlen = static_cast<uint16_t>(~blk);
        z.push_back(uint8_t(nlen & 0xffu));
        z.push_back(uint8_t((nlen >> 8) & 0xffu));
        z.insert(z.end(), raw.begin() + pos, raw.begin() + pos + blk);
        for (size_t i = 0; i < blk; ++i) {
            s1 = (s1 + raw[pos + i]) % 65521u;
            s2 = (s2 + s1) % 65521u;
        }
        pos += blk;
    }
    write_be32(z, (s2 << 16) | s1);

    std::vector<uint8_t> png{0x89u, 'P', 'N', 'G', 0x0du, 0x0au, 0x1au, 0x0au};
    std::vector<uint8_t> ihdr;
    write_be32(ihdr, w);
    write_be32(ihdr, h);
    ihdr.insert(ihdr.end(), {8u, 6u, 0u, 0u, 0u});
    add_chunk(png, "IHDR", ihdr.data(), ihdr.size());
    add_chunk(png, "IDAT", z.data(), z.size());
    add_chunk(png, "IEND", nullptr, 0u);
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) {
        if (out_error) *out_error = "Cannot open file for writing: " + path.string();
        return false;
    }
    f.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    return f.good();
}

std::filesystem::path find_ibl_preset_path(int preset_idx) {
    const char* name = (preset_idx == 1) ? "venice_sunset_1k.hdr" :
                       (preset_idx == 2) ? "HDR_112_River_Road_2_Env.hdr" : nullptr;
    if (!name) return {};
    std::error_code ec;
    const auto cwd = std::filesystem::current_path(ec);
    const std::filesystem::path rel = std::filesystem::path("Protoype/Magical/MagicaCSG-Demo/MagicaCSG-Demo/asset/ibl") / name;
    for (const auto& base : {
             cwd,
             cwd.parent_path(),
             cwd.parent_path().parent_path(),
             std::filesystem::path("M:/Neyrosety/Conept-Art-3D-Modeler")
         }) {
        if (base.empty()) continue;
        const auto p = base / rel;
        if (std::filesystem::exists(p, ec)) return p;
    }
    return {};
}

void init_default_palette(doc::SceneDocument& doc) {
    doc.has_palette = true;
    // Standard 256-slot artist palette: neutrals + hue ramp + metallic accents
    for (uint32_t i = 0; i < 256u; ++i) {
        if (i < 16u) {
            const uint8_t g = static_cast<uint8_t>((i * 255u) / 15u);
            doc.palette[i] = {g, g, g};
        } else {
            const float h = static_cast<float>((i - 16u) % 24u) / 24.0f * 6.0f;
            const uint32_t band = (i - 16u) / 24u;
            const float s = (band < 5u) ? 0.85f : 0.45f;
            const float v = std::clamp(0.28f + 0.14f * static_cast<float>(band % 5u), 0.2f, 0.98f);
            const float c = v * s;
            const float x = c * (1.0f - std::abs(std::fmod(h, 2.0f) - 1.0f));
            const float m = v - c;
            float r = 0.0f, g = 0.0f, b = 0.0f;
            if (h < 1.0f) { r = c; g = x; }
            else if (h < 2.0f) { r = x; g = c; }
            else if (h < 3.0f) { g = c; b = x; }
            else if (h < 4.0f) { g = x; b = c; }
            else if (h < 5.0f) { r = x; b = c; }
            else { r = c; b = x; }
            doc.palette[i] = {
                static_cast<uint8_t>(std::clamp(std::lround((r + m) * 255.0f), 0L, 255L)),
                static_cast<uint8_t>(std::clamp(std::lround((g + m) * 255.0f), 0L, 255L)),
                static_cast<uint8_t>(std::clamp(std::lround((b + m) * 255.0f), 0L, 255L)),
            };
        }
    }
}

bool contains_case_insensitive(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return true;
    auto it = std::search(
        haystack.begin(), haystack.end(),
        needle.begin(), needle.end(),
        [](char a, char b) {
            return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
        });
    return it != haystack.end();
}

const char* mode_short_tag(const std::string& mode) {
    if (mode == "sub") return "SUB";
    if (mode == "intersect") return "INT";
    if (mode == "inset") return "INS";
    if (mode == "rep") return "REP";
    if (mode == "paint") return "PNT";
    return "UNI";
}

struct CsgVisualInfo {
    const char* short_tag;
    const char* sym;
    const char* full_name;
    ImVec4 color;
    StudioIconId icon;
};

CsgVisualInfo csg_visual_info(const std::string& mode) {
    if (mode == "sub") return {"SUB", "-", "Subtract", ImVec4(0.851f, 0.306f, 0.306f, 1.0f), StudioIconId::CsgSubtract};
    if (mode == "intersect") return {"INT", "&", "Intersect", ImVec4(0.878f, 0.620f, 0.180f, 1.0f), StudioIconId::CsgIntersect};
    if (mode == "inset") return {"INS", "[]", "Inset", ImVec4(0.545f, 0.361f, 0.965f, 1.0f), StudioIconId::CsgInset};
    if (mode == "rep") return {"REP", "=", "Replace", ImVec4(0.180f, 0.722f, 0.541f, 1.0f), StudioIconId::CsgReplace};
    if (mode == "paint") return {"PNT", "*", "Paint", ImVec4(0.320f, 0.780f, 0.640f, 1.0f), StudioIconId::SprayPaint};
    return {"UNI", "+", "Union", ImVec4(0.227f, 0.494f, 0.941f, 1.0f), StudioIconId::CsgUnion};
}

std::string truncate_utf8(std::string_view s, size_t max_chars) {
    size_t i = 0;
    size_t chars = 0;
    while (i < s.size() && chars < max_chars) {
        const unsigned char b = static_cast<unsigned char>(s[i]);
        size_t adv = 1;
        if ((b & 0x80u) == 0u) adv = 1;
        else if ((b & 0xE0u) == 0xC0u) adv = 2;
        else if ((b & 0xF0u) == 0xE0u) adv = 3;
        else if ((b & 0xF8u) == 0xF0u) adv = 4;
        if (i + adv > s.size()) break;
        i += adv;
        ++chars;
    }
    std::string out(s.substr(0, i));
    if (i < s.size() && max_chars > 2) out += "...";
    return out;
}

StudioIconId primitive_icon_for_type(const std::string& t) {
    if (t == "sphere" || t == "ellipsoid") return StudioIconId::PrimSphere;
    if (t == "cylinder") return StudioIconId::PrimCylinder;
    if (t == "torus") return StudioIconId::PrimTorus;
    if (t == "capsule") return StudioIconId::PrimCapsule;
    if (t == "cone") return StudioIconId::PrimCone;
    if (t == "round_cone") return StudioIconId::PrimRoundCone;
    if (t == "bicapsule") return StudioIconId::PrimBicapsule;
    if (t == "stretched_cylinder") return StudioIconId::PrimPill;
    if (t == "tube" || t == "bezier") return StudioIconId::PrimTube;
    if (t == "pipe") return StudioIconId::PrimPipe;
    if (t == "gear") return StudioIconId::PrimGear;
    if (t == "rhombus" || t == "jt") return StudioIconId::PrimRhombus;
    if (t == "bpoly") return StudioIconId::PrimBPoly;
    if (t == "chr") return StudioIconId::PrimChr;
    if (t == "svg") return StudioIconId::PrimSvg;
    if (t == "circle") return StudioIconId::PrimCircle;
    if (t == "triangle") return StudioIconId::PrimTriangle;
    if (t == "polygon") return StudioIconId::PrimPolygon;
    if (t == "hex_prism") return StudioIconId::PrimHexPrism;
    if (t == "link") return StudioIconId::PrimLink;
    if (t == "coin") return StudioIconId::PrimCoin;
    return StudioIconId::PrimBox;
}

bool begin_prop_table(const char* table_id) {
    if (!ImGui::BeginTable(table_id, 2,
                           ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoBordersInBody)) {
        return false;
    }
    ImGui::TableSetupColumn("##Lbl", ImGuiTableColumnFlags_WidthStretch, 0.42f);
    ImGui::TableSetupColumn("##Val", ImGuiTableColumnFlags_WidthStretch, 0.58f);
    return true;
}

void prop_row_label(const char* label) {
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ImVec4(0.69f, 0.72f, 0.78f, 1.0f), "%s", label);
    ImGui::TableSetColumnIndex(1);
    ImGui::SetNextItemWidth(-1.0f);
}

void clamp_next_floating_window(float top_chrome_h, float status_h, float default_w, float default_h) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    if (!vp) return;
    const float margin = 8.0f;
    const float max_w = std::max(280.0f, vp->WorkSize.x - 2.0f * margin);
    const float max_h = std::max(220.0f, vp->WorkSize.y - top_chrome_h - status_h - 2.0f * margin);
    const float min_w = std::min(320.0f, max_w);
    const float min_h = std::min(240.0f, max_h);
    const float cw = std::min(default_w, max_w);
    const float ch = std::min(default_h, max_h);
    ImGui::SetNextWindowSizeConstraints(ImVec2(min_w, min_h), ImVec2(max_w, max_h));
    ImGui::SetNextWindowSize(ImVec2(cw, ch), ImGuiCond_FirstUseEver);
    const ImVec2 def_pos(vp->WorkPos.x + std::max(margin, 0.5f * (vp->WorkSize.x - cw)),
                         vp->WorkPos.y + top_chrome_h + std::max(margin, 0.5f * (max_h - ch)));
    ImGui::SetNextWindowPos(def_pos, ImGuiCond_FirstUseEver);
}

void keep_current_floating_window_in_bounds(float top_chrome_h, float status_h) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    if (!vp) return;
    const ImVec2 wp = ImGui::GetWindowPos();
    const ImVec2 ws = ImGui::GetWindowSize();
    const float min_x = vp->WorkPos.x + 4.0f;
    const float min_y = vp->WorkPos.y + top_chrome_h + 2.0f;
    const float max_x = vp->WorkPos.x + vp->WorkSize.x - std::min(ws.x, vp->WorkSize.x - 8.0f) - 4.0f;
    const float max_y = vp->WorkPos.y + vp->WorkSize.y - status_h - std::min(ws.y, vp->WorkSize.y - top_chrome_h - status_h - 6.0f) - 2.0f;
    const float nx = std::clamp(wp.x, min_x, std::max(min_x, max_x));
    const float ny = std::clamp(wp.y, min_y, std::max(min_y, max_y));
    if (std::abs(nx - wp.x) > 0.5f || std::abs(ny - wp.y) > 0.5f) {
        ImGui::SetWindowPos(ImVec2(nx, ny));
    }
}

bool open_filter_file_dialog(void* hwnd_ptr,
                             const wchar_t* filter,
                             std::filesystem::path& out_path,
                             bool disabled = false,
                             uint64_t* blocked_count = nullptr,
                             std::string* status_out = nullptr) {
    if (block_dialog_if_disabled(disabled, blocked_count, status_out, "Open File")) return false;
    wchar_t buf[MAX_PATH] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = static_cast<HWND>(hwnd_ptr);
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) {
        out_path = buf;
        return true;
    }
    return false;
}

bool open_file_dialog(void* hwnd_ptr,
                      std::filesystem::path& out_path,
                      bool disabled = false,
                      uint64_t* blocked_count = nullptr,
                      std::string* status_out = nullptr) {
    return open_filter_file_dialog(
        hwnd_ptr, L"MagicaCSG / SDF-Studio (*.mcsg;*.sdfdoc)\0*.mcsg;*.sdfdoc\0All Files (*.*)\0*.*\0",
        out_path, disabled, blocked_count, status_out);
}

struct PaletteDropPayload {
    char prim[24]{};
    char mode[16]{};
    bool round_box = false;
    bool cone = false;
};

struct KitbashDropPayload {
    int asset_idx = -1;
};

std::string get_op_extra(const doc::CsgOpNode& op, std::string_view key, const std::string& def = {}) {
    for (const auto& ef : op.extra_fields) {
        if (ef.key == key) return ef.value;
    }
    return def;
}

void set_op_extra(doc::CsgOpNode& op, std::string_view key, const std::string& val) {
    for (auto& ef : op.extra_fields) {
        if (ef.key == key) {
            ef.value = val;
            ef.is_array_or_object = false;
            return;
        }
    }
    op.extra_fields.push_back({std::string(key), val, false});
}

struct BPolyVertUI {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float r = 0.0f;
    bool smooth = false;
    float hin_x = 0.0f;
    float hin_y = 0.0f;
    float hout_x = 0.0f;
    float hout_y = 0.0f;
};

std::vector<BPolyVertUI> parse_bpoly_ui(const doc::CsgOpNode& op) {
    std::vector<double> vs;
    auto parse_list = [](const std::string& s, std::vector<double>& dst) {
        const char* p = s.c_str();
        while (*p) {
            while (*p && (std::isspace(static_cast<unsigned char>(*p)) || *p == ',' || *p == ';')) ++p;
            if (!*p) break;
            char* endp = nullptr;
            const double v = std::strtod(p, &endp);
            if (endp == p) break;
            if (std::isfinite(v)) dst.push_back(v);
            p = endp;
        }
    };
    parse_list(get_op_extra(op, "v"), vs);
    std::vector<double> vrs;
    parse_list(get_op_extra(op, "v_r"), vrs);
    std::vector<double> vsmooth;
    parse_list(get_op_extra(op, "v_smooth"), vsmooth);
    std::vector<double> vhandles;
    parse_list(get_op_extra(op, "v_handles"), vhandles);
    std::vector<BPolyVertUI> out;
    auto fill_extra = [&](BPolyVertUI& v, size_t vi) {
        if (vi < vrs.size()) v.r = static_cast<float>(std::max(0.0, vrs[vi]));
        if (vi < vsmooth.size()) v.smooth = (std::abs(vsmooth[vi]) > 0.5);
        const size_t hi = vi * 4u;
        if (hi + 3u < vhandles.size()) {
            v.hin_x = static_cast<float>(vhandles[hi + 0u]);
            v.hin_y = static_cast<float>(vhandles[hi + 1u]);
            v.hout_x = static_cast<float>(vhandles[hi + 2u]);
            v.hout_y = static_cast<float>(vhandles[hi + 3u]);
        }
    };
    if (vs.size() >= 6u && (vs.size() % 3u == 0u)) {
        for (size_t i = 0; i + 2u < vs.size(); i += 3u) {
            BPolyVertUI v{};
            v.x = static_cast<float>(vs[i]);
            v.y = static_cast<float>(vs[i + 1u]);
            v.z = static_cast<float>(vs[i + 2u]);
            fill_extra(v, i / 3u);
            out.push_back(v);
        }
    } else {
        for (size_t i = 0; i + 1u < vs.size(); i += 2u) {
            BPolyVertUI v{};
            v.x = static_cast<float>(vs[i]);
            v.y = static_cast<float>(vs[i + 1u]);
            fill_extra(v, i / 2u);
            out.push_back(v);
        }
    }
    return out;
}

void write_bpoly_ui(doc::CsgOpNode& op, const std::vector<BPolyVertUI>& verts) {
    std::ostringstream sv, svr, svs, svh;
    sv.precision(5);
    svr.precision(4);
    svh.precision(4);
    bool any_smooth = false;
    bool any_handle = false;
    for (size_t i = 0; i < verts.size(); ++i) {
        if (i > 0u) {
            sv << ' ';
            svr << ' ';
            svs << ' ';
            svh << ' ';
        }
        sv << verts[i].x << ' ' << verts[i].y << ' ' << verts[i].z;
        svr << verts[i].r;
        svs << (verts[i].smooth ? 1 : 0);
        svh << verts[i].hin_x << ' ' << verts[i].hin_y << ' ' << verts[i].hout_x << ' ' << verts[i].hout_y;
        if (verts[i].smooth) any_smooth = true;
        if (std::hypot(verts[i].hin_x, verts[i].hin_y) > 1e-4f ||
            std::hypot(verts[i].hout_x, verts[i].hout_y) > 1e-4f) {
            any_handle = true;
        }
    }
    set_op_extra(op, "v_n", std::to_string(verts.size()));
    set_op_extra(op, "v", sv.str());
    set_op_extra(op, "v_r", svr.str());
    auto erase_extra = [&](std::string_view key) {
        op.extra_fields.erase(
            std::remove_if(op.extra_fields.begin(), op.extra_fields.end(),
                           [&](const doc::ExtraField& ef) { return ef.key == key; }),
            op.extra_fields.end());
    };
    if (any_smooth || any_handle) set_op_extra(op, "v_smooth", svs.str());
    else erase_extra("v_smooth");
    if (any_handle) set_op_extra(op, "v_handles", svh.str());
    else erase_extra("v_handles");
}

bool save_file_dialog(void* hwnd_ptr,
                      bool as_sdfdoc,
                      std::filesystem::path& out_path,
                      bool disabled = false,
                      uint64_t* blocked_count = nullptr,
                      std::string* status_out = nullptr) {
    if (block_dialog_if_disabled(disabled, blocked_count, status_out, as_sdfdoc ? "Save SDFDoc" : "Export MCSG")) {
        return false;
    }
    wchar_t buf[MAX_PATH] = {};
    const wchar_t* def_name = as_sdfdoc ? L"scene.sdfdoc" : L"scene.mcsg";
    std::wcsncpy(buf, def_name, MAX_PATH - 1);
    OPENFILENAMEW sfn{};
    sfn.lStructSize = sizeof(sfn);
    sfn.hwndOwner = static_cast<HWND>(hwnd_ptr);
    sfn.lpstrFilter = as_sdfdoc
                          ? L"SDF-Studio Document (*.sdfdoc)\0*.sdfdoc\0All Files (*.*)\0*.*\0"
                          : L"MagicaCSG Text (*.mcsg)\0*.mcsg\0All Files (*.*)\0*.*\0";
    sfn.lpstrDefExt = as_sdfdoc ? L"sdfdoc" : L"mcsg";
    sfn.lpstrFile = buf;
    sfn.nMaxFile = MAX_PATH;
    sfn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
    if (GetSaveFileNameW(&sfn)) {
        out_path = buf;
        return true;
    }
    return false;
}

} // namespace

void StudioApp::apply_magicacsg_style() {
    if (!ImGui::GetCurrentContext()) return;
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowPadding = ImVec2(6.0f, 5.0f);
    st.FramePadding = ImVec2(5.0f, 3.0f);
    st.CellPadding = ImVec2(3.0f, 2.0f);
    st.ItemSpacing = ImVec2(4.0f, 3.5f);
    st.ItemInnerSpacing = ImVec2(4.0f, 3.5f);
    st.IndentSpacing = 12.0f;
    st.ScrollbarSize = 10.0f;
    st.GrabMinSize = 10.0f;

    st.WindowRounding = 0.0f;
    st.ChildRounding = 3.0f;
    st.FrameRounding = 3.0f;
    st.PopupRounding = 4.0f;
    st.ScrollbarRounding = 4.0f;
    st.GrabRounding = 2.5f;
    st.TabRounding = 3.0f;

    st.WindowBorderSize = 1.0f;
    st.ChildBorderSize = 1.0f;
    st.FrameBorderSize = 1.0f;
    st.TabBorderSize = 0.0f;

    // 4-Level MODO-Hybrid Dark Luminance Hierarchy
    ImVec4* col = st.Colors;
    col[ImGuiCol_Text] = ImVec4(0.886f, 0.898f, 0.925f, 1.00f);          // #E2E5EC
    col[ImGuiCol_TextDisabled] = ImVec4(0.541f, 0.573f, 0.639f, 1.00f);  // #8A92A3
    col[ImGuiCol_WindowBg] = ImVec4(0.110f, 0.122f, 0.149f, 1.00f);      // #1C1F26 Panel Bg
    col[ImGuiCol_ChildBg] = ImVec4(0.133f, 0.149f, 0.180f, 1.00f);       // #22262E Elevated child/card
    col[ImGuiCol_PopupBg] = ImVec4(0.118f, 0.133f, 0.165f, 0.98f);
    col[ImGuiCol_Border] = ImVec4(0.204f, 0.224f, 0.275f, 1.00f);        // #343946 Hairline border
    col[ImGuiCol_BorderShadow] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    col[ImGuiCol_FrameBg] = ImVec4(0.078f, 0.086f, 0.106f, 1.00f);       // #14161B Deep recessed numeric input
    col[ImGuiCol_FrameBgHovered] = ImVec4(0.165f, 0.184f, 0.227f, 1.00f);
    col[ImGuiCol_FrameBgActive] = ImVec4(0.180f, 0.265f, 0.400f, 1.00f);
    col[ImGuiCol_TitleBg] = ImVec4(0.094f, 0.102f, 0.125f, 1.00f);
    col[ImGuiCol_TitleBgActive] = ImVec4(0.149f, 0.165f, 0.204f, 1.00f); // #262A34
    col[ImGuiCol_ScrollbarBg] = ImVec4(0.090f, 0.098f, 0.122f, 1.00f);
    col[ImGuiCol_ScrollbarGrab] = ImVec4(0.255f, 0.278f, 0.333f, 1.00f);
    col[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.340f, 0.370f, 0.440f, 1.00f);
    col[ImGuiCol_ScrollbarGrabActive] = ImVec4(0.227f, 0.494f, 0.941f, 1.00f); // #3A7EF0
    col[ImGuiCol_CheckMark] = ImVec4(0.851f, 0.498f, 0.141f, 1.00f);     // #D97F24 MODO Amber check
    col[ImGuiCol_SliderGrab] = ImVec4(0.280f, 0.510f, 0.870f, 1.00f);
    col[ImGuiCol_SliderGrabActive] = ImVec4(0.851f, 0.498f, 0.141f, 1.00f);
    col[ImGuiCol_Button] = ImVec4(0.175f, 0.192f, 0.235f, 1.00f);
    col[ImGuiCol_ButtonHovered] = ImVec4(0.235f, 0.260f, 0.320f, 1.00f);
    col[ImGuiCol_ButtonActive] = ImVec4(0.227f, 0.494f, 0.941f, 1.00f);
    col[ImGuiCol_Header] = ImVec4(0.180f, 0.220f, 0.280f, 0.95f);
    col[ImGuiCol_HeaderHovered] = ImVec4(0.230f, 0.300f, 0.400f, 0.98f);
    col[ImGuiCol_HeaderActive] = ImVec4(0.227f, 0.494f, 0.941f, 1.00f);
    col[ImGuiCol_Separator] = ImVec4(0.204f, 0.224f, 0.275f, 1.00f);
    col[ImGuiCol_Tab] = ImVec4(0.130f, 0.145f, 0.180f, 1.00f);
    col[ImGuiCol_TabHovered] = ImVec4(0.240f, 0.360f, 0.560f, 1.00f);
    col[ImGuiCol_TabSelected] = ImVec4(0.195f, 0.335f, 0.555f, 1.00f);
    col[ImGuiCol_TabSelectedOverline] = ImVec4(0.851f, 0.498f, 0.141f, 1.00f); // MODO Amber overline
    col[ImGuiCol_TabDimmed] = ImVec4(0.115f, 0.125f, 0.155f, 1.00f);
    col[ImGuiCol_TabDimmedSelected] = ImVec4(0.175f, 0.265f, 0.415f, 1.00f);
    col[ImGuiCol_TextSelectedBg] = ImVec4(0.227f, 0.494f, 0.941f, 0.45f);
}

void StudioApp::copy_shape_attrs(const doc::CsgOpNode& op) {
    copied_shape_attrs_ = {};
    copied_shape_attrs_.valid = true;
    copied_shape_attrs_.mode = op.mode;
    copied_shape_attrs_.op = op.op;
    copied_shape_attrs_.has_blend = op.has_blend;
    copied_shape_attrs_.blend = op.blend;
    copied_shape_attrs_.blend_style = op.blend_style;
    copied_shape_attrs_.blend_chamfer = op.blend_chamfer;
    copied_shape_attrs_.has_bevel = op.has_bevel;
    copied_shape_attrs_.bevel_in_mm = op.bevel_in_mm;
    copied_shape_attrs_.has_bevel_pct = op.has_bevel_pct;
    copied_shape_attrs_.bevel = op.bevel;
    copied_shape_attrs_.bevel_pct = op.bevel_pct;
    copied_shape_attrs_.has_round_pct = op.has_round_pct;
    copied_shape_attrs_.has_round_v = op.has_round_v;
    copied_shape_attrs_.round_in_mm = op.round_in_mm;
    copied_shape_attrs_.round_pct = op.round_pct;
    copied_shape_attrs_.round_v = op.round_v;
    copied_shape_attrs_.has_hole_pct = op.has_hole_pct;
    copied_shape_attrs_.has_hole_v = op.has_hole_v;
    copied_shape_attrs_.hole_in_mm = op.hole_in_mm;
    copied_shape_attrs_.hole_pct = op.hole_pct;
    copied_shape_attrs_.hole_v = op.hole_v;
    copied_shape_attrs_.has_cone_pct = op.has_cone_pct;
    copied_shape_attrs_.has_cone_v = op.has_cone_v;
    copied_shape_attrs_.cone_in_mm = op.cone_in_mm;
    copied_shape_attrs_.cone_iso = op.cone_iso;
    copied_shape_attrs_.cone_pct = op.cone_pct;
    copied_shape_attrs_.cone_v = op.cone_v;
    copied_shape_attrs_.has_shell_pct = op.has_shell_pct;
    copied_shape_attrs_.has_shell_v = op.has_shell_v;
    copied_shape_attrs_.shell_in_mm = op.shell_in_mm;
    copied_shape_attrs_.shell_pct = op.shell_pct;
    copied_shape_attrs_.shell_v = op.shell_v;
    copied_shape_attrs_.has_star_pct = op.has_star_pct;
    copied_shape_attrs_.star_pct = op.star_pct;
    copied_shape_attrs_.has_edge_chamfer = op.has_edge_chamfer;
    copied_shape_attrs_.edge_chamfer_in_mm = op.edge_chamfer_in_mm;
    copied_shape_attrs_.edge_chamfer_pct = op.edge_chamfer_pct;
    copied_shape_attrs_.has_top_w = op.has_top_w;
    copied_shape_attrs_.has_top_v = op.has_top_v;
    copied_shape_attrs_.top_w_pct = op.top_w_pct;
    copied_shape_attrs_.top_v_pct = op.top_v_pct;
    copied_shape_attrs_.has_curved = op.has_curved;
    copied_shape_attrs_.jt_curved = op.jt_curved;
    copied_shape_attrs_.has_power = op.has_power;
    copied_shape_attrs_.power = op.power;
    copied_shape_attrs_.has_n_sides = op.has_n_sides;
    copied_shape_attrs_.n_sides = op.n_sides;
    copied_shape_attrs_.has_half = op.has_half;
    copied_shape_attrs_.half_mask = op.half_mask;
    copied_shape_attrs_.has_m_flag = op.has_m_flag;
    copied_shape_attrs_.m_flag = op.m_flag;
    copied_shape_attrs_.has_lm = op.has_lm;
    copied_shape_attrs_.lm_mask = op.lm_mask;
    copied_shape_attrs_.rhombus_y_mid = op.rhombus_y_mid;
    copied_shape_attrs_.has_rgb = op.has_rgb;
    copied_shape_attrs_.rgb = op.rgb;
    last_status_ = "Copied shape attributes";
}

void StudioApp::paste_shape_attrs(doc::CsgOpNode& op) {
    if (!copied_shape_attrs_.valid) return;
    op.mode = copied_shape_attrs_.mode;
    op.op = copied_shape_attrs_.op;
    op.has_blend = copied_shape_attrs_.has_blend;
    op.blend = copied_shape_attrs_.blend;
    op.blend_style = copied_shape_attrs_.blend_style;
    op.blend_chamfer = copied_shape_attrs_.blend_chamfer;
    op.has_bevel = copied_shape_attrs_.has_bevel;
    op.bevel_in_mm = copied_shape_attrs_.bevel_in_mm;
    op.has_bevel_pct = copied_shape_attrs_.has_bevel_pct;
    op.bevel = copied_shape_attrs_.bevel;
    op.bevel_pct = copied_shape_attrs_.bevel_pct;
    op.has_round_pct = copied_shape_attrs_.has_round_pct;
    op.has_round_v = copied_shape_attrs_.has_round_v;
    op.round_in_mm = copied_shape_attrs_.round_in_mm;
    op.round_pct = copied_shape_attrs_.round_pct;
    op.round_v = copied_shape_attrs_.round_v;
    op.has_hole_pct = copied_shape_attrs_.has_hole_pct;
    op.has_hole_v = copied_shape_attrs_.has_hole_v;
    op.hole_in_mm = copied_shape_attrs_.hole_in_mm;
    op.hole_pct = copied_shape_attrs_.hole_pct;
    op.hole_v = copied_shape_attrs_.hole_v;
    op.has_cone_pct = copied_shape_attrs_.has_cone_pct;
    op.has_cone_v = copied_shape_attrs_.has_cone_v;
    op.cone_in_mm = copied_shape_attrs_.cone_in_mm;
    op.cone_iso = copied_shape_attrs_.cone_iso;
    op.cone_pct = copied_shape_attrs_.cone_pct;
    op.cone_v = copied_shape_attrs_.cone_v;
    op.has_shell_pct = copied_shape_attrs_.has_shell_pct;
    op.has_shell_v = copied_shape_attrs_.has_shell_v;
    op.shell_in_mm = copied_shape_attrs_.shell_in_mm;
    op.shell_pct = copied_shape_attrs_.shell_pct;
    op.shell_v = copied_shape_attrs_.shell_v;
    op.has_star_pct = copied_shape_attrs_.has_star_pct;
    op.star_pct = copied_shape_attrs_.star_pct;
    op.has_edge_chamfer = copied_shape_attrs_.has_edge_chamfer;
    op.edge_chamfer_in_mm = copied_shape_attrs_.edge_chamfer_in_mm;
    op.edge_chamfer_pct = copied_shape_attrs_.edge_chamfer_pct;
    op.has_top_w = copied_shape_attrs_.has_top_w;
    op.has_top_v = copied_shape_attrs_.has_top_v;
    op.top_w_pct = copied_shape_attrs_.top_w_pct;
    op.top_v_pct = copied_shape_attrs_.top_v_pct;
    op.has_curved = copied_shape_attrs_.has_curved;
    op.jt_curved = copied_shape_attrs_.jt_curved;
    op.has_power = copied_shape_attrs_.has_power;
    op.power = copied_shape_attrs_.power;
    op.has_n_sides = copied_shape_attrs_.has_n_sides;
    op.n_sides = copied_shape_attrs_.n_sides;
    op.has_half = copied_shape_attrs_.has_half;
    op.half_mask = copied_shape_attrs_.half_mask;
    op.has_m_flag = copied_shape_attrs_.has_m_flag;
    op.m_flag = copied_shape_attrs_.m_flag;
    op.has_lm = copied_shape_attrs_.has_lm;
    op.lm_mask = copied_shape_attrs_.lm_mask;
    op.rhombus_y_mid = copied_shape_attrs_.rhombus_y_mid;
    op.has_rgb = copied_shape_attrs_.has_rgb;
    op.rgb = copied_shape_attrs_.rgb;
    sync_document_to_engine("Paste Shape Attrs", true, false);
}

void StudioApp::reset_shape_attrs(doc::CsgOpNode& op) {
    op.op.clear();
    op.has_blend = false; op.blend = 0.0f; op.blend_style = 0u; op.blend_chamfer = false;
    op.has_bevel = false; op.bevel = 0.0f; op.bevel_in_mm = false; op.has_bevel_pct = false; op.bevel_pct = 0.0f;
    op.has_round_pct = false; op.round_pct = 0.0f; op.has_round_v = false; op.round_v = 0.0f; op.round_in_mm = false;
    op.has_hole_pct = false; op.hole_pct = 0.0f; op.has_hole_v = false; op.hole_v = 0.0f; op.hole_in_mm = false;
    op.has_cone_pct = false; op.cone_pct = 0.0f; op.has_cone_v = false; op.cone_v = 0.0f; op.cone_in_mm = false; op.cone_iso = false;
    op.has_shell_pct = false; op.shell_pct = 0.0f; op.has_shell_v = false; op.shell_v = 0.0f; op.shell_in_mm = false;
    op.has_star_pct = false; op.star_pct = 0.0f;
    op.has_edge_chamfer = false; op.edge_chamfer_pct = 0.0f; op.edge_chamfer_in_mm = false;
    op.has_top_w = false; op.top_w_pct = 0.0f; op.has_top_v = false; op.top_v_pct = 0.0f;
    op.has_curved = false; op.jt_curved = false;
    op.has_power = false; op.power = 2.0f;
    op.has_half = false; op.half_mask = 0u;
    op.has_lm = false; op.lm_mask = 0u;
    sync_document_to_engine("Reset Shape Attrs", true, false);
}

void StudioApp::micro_rotate_selected(int axis_idx, float deg, const std::string& label) {
    if (axis_idx < 0 || axis_idx > 2 || !sel_.object_id || std::abs(deg) < 1e-4f) return;
    std::array<float, 3> world_axis{0.0f, 0.0f, 0.0f};
    if (doc_.z_up_coords) {
        if (axis_idx == 0) world_axis = {1.0f, 0.0f, 0.0f};
        else if (axis_idx == 1) world_axis = {0.0f, 0.0f, -1.0f};
        else world_axis = {0.0f, 1.0f, 0.0f};
    } else {
        world_axis[axis_idx] = 1.0f;
    }
    const float rad = deg * 3.14159265358979323846f / 180.0f;
    if (apply_selection_world_rotation(doc_, sel_, world_axis, rad)) {
        sync_document_to_engine(label, true, false);
        char buf[64];
        const char* names[3] = {"X", "Y", "Z"};
        std::snprintf(buf, sizeof(buf), "Rotate %s %+.1f deg", names[axis_idx], deg);
        last_status_ = buf;
    }
}

void StudioApp::snap_selected_rotation_to_nearest_90() {
    auto snap_col = [](const float* c, int exclude_idx, int& out_idx) -> std::array<float, 3> {
        int best_i = 0;
        float best_v = -1.0f;
        for (int i = 0; i < 3; ++i) {
            if (i == exclude_idx) continue;
            const float av = std::abs(c[i]);
            if (av > best_v) {
                best_v = av;
                best_i = i;
            }
        }
        out_idx = best_i;
        std::array<float, 3> res{0.0f, 0.0f, 0.0f};
        res[best_i] = (c[best_i] >= 0.0f) ? 1.0f : -1.0f;
        return res;
    };
    auto snap_tr = [&](doc::TransformTrs& tr) {
        const float det =
            tr.r[0] * (tr.r[4] * tr.r[8] - tr.r[7] * tr.r[5]) -
            tr.r[3] * (tr.r[1] * tr.r[8] - tr.r[7] * tr.r[2]) +
            tr.r[6] * (tr.r[1] * tr.r[5] - tr.r[4] * tr.r[2]);
        const float handed = (det < 0.0f) ? -1.0f : 1.0f;
        int i0 = 0, i1 = 1;
        const auto c0 = snap_col(&tr.r[0], -1, i0);
        const auto c1 = snap_col(&tr.r[3], i0, i1);
        const std::array<float, 3> c2{
            handed * (c0[1] * c1[2] - c0[2] * c1[1]),
            handed * (c0[2] * c1[0] - c0[0] * c1[2]),
            handed * (c0[0] * c1[1] - c0[1] * c1[0]),
        };
        tr.r = {c0[0], c0[1], c0[2], c1[0], c1[1], c1[2], c2[0], c2[1], c2[2]};
    };

    const auto hierarchy = doc::resolve_object_hierarchy(doc_);
    bool any = false;
    if (sel_.shape_mode && sel_.op_id != 0u) {
        auto* obj = doc::find_object(doc_, sel_.object_id);
        const auto* rinfo = obj ? doc::find_resolved_object(hierarchy, obj->id) : nullptr;
        auto* grp = (obj && !obj->is_folder() && rinfo && !rinfo->eff_locked) ? doc::find_group_by_cid(doc_, obj->cid) : nullptr;
        if (!grp) return;
        const auto op_roots = doc::filter_op_selection_roots(
            *grp, !sel_.selected_op_ids.empty() ? sel_.selected_op_ids : std::vector<uint32_t>{sel_.op_id});
        auto walk_snap = [&](const auto& self_fn, doc::CsgOpNode& op) -> void {
            if (op.type == "group") {
                for (auto& ch : op.children) self_fn(self_fn, ch);
                return;
            }
            snap_tr(op.transform);
            any = true;
        };
        for (uint32_t oid : op_roots) {
            if (auto* op = doc::find_op_recursive(grp->ops, oid)) walk_snap(walk_snap, *op);
        }
    } else {
        const auto obj_roots = doc::filter_object_selection_roots(
            doc_, !sel_.selected_object_ids.empty() ? sel_.selected_object_ids : std::vector<uint32_t>{sel_.object_id});
        for (uint32_t oid : obj_roots) {
            auto* o = doc::find_object(doc_, oid);
            const auto* rinfo = doc::find_resolved_object(hierarchy, oid);
            if (!o || !rinfo || rinfo->eff_locked) continue;
            snap_tr(o->transform);
            o->has_r = true;
            any = true;
        }
    }
    if (!any) return;
    sync_document_to_engine("Snap Axis 90", true, false);
    last_status_ = "Snapped rotation to nearest 90 deg";
}

void StudioApp::flip_selected_axis(int axis_idx) {
    if (axis_idx < 0 || axis_idx > 2) return;
    const auto hierarchy = doc::resolve_object_hierarchy(doc_);
    bool any = false;
    auto flip_tr = [&](doc::TransformTrs& tr) {
        for (int c = 0; c < 3; ++c) tr.r[c * 3 + axis_idx] = -tr.r[c * 3 + axis_idx];
    };
    if (sel_.shape_mode && sel_.op_id != 0u) {
        auto* obj = doc::find_object(doc_, sel_.object_id);
        const auto* rinfo = obj ? doc::find_resolved_object(hierarchy, obj->id) : nullptr;
        auto* grp = (obj && !obj->is_folder() && rinfo && !rinfo->eff_locked) ? doc::find_group_by_cid(doc_, obj->cid) : nullptr;
        if (!grp) return;
        const auto op_roots = doc::filter_op_selection_roots(
            *grp, !sel_.selected_op_ids.empty() ? sel_.selected_op_ids : std::vector<uint32_t>{sel_.op_id});
        auto walk_flip = [&](const auto& self_fn, doc::CsgOpNode& op) -> void {
            if (op.type == "group") {
                for (auto& ch : op.children) self_fn(self_fn, ch);
                return;
            }
            flip_tr(op.transform);
            any = true;
        };
        for (uint32_t oid : op_roots) {
            if (auto* op = doc::find_op_recursive(grp->ops, oid)) walk_flip(walk_flip, *op);
        }
    } else {
        const auto obj_roots = doc::filter_object_selection_roots(
            doc_, !sel_.selected_object_ids.empty() ? sel_.selected_object_ids : std::vector<uint32_t>{sel_.object_id});
        for (uint32_t oid : obj_roots) {
            auto* o = doc::find_object(doc_, oid);
            const auto* rinfo = doc::find_resolved_object(hierarchy, oid);
            if (!o || !rinfo || rinfo->eff_locked) continue;
            flip_tr(o->transform);
            o->has_r = true;
            any = true;
        }
    }
    if (!any) return;
    const char* names[3] = {"Flip X", "Flip Y", "Flip Z"};
    sync_document_to_engine(names[axis_idx], true, false);
    last_status_ = names[axis_idx];
}

StudioApp::StudioApp(StudioHost& host)
    : host_(host),
      last_vp_resize_tp_(std::chrono::steady_clock::now()),
      export_state_(std::make_shared<ExportSharedState>()) {
    apply_magicacsg_style();
    render_env_.ground_axis = 1u; // Y-up studio floor matches StudioCamera & ViewportGrid
    ui_fov_deg_ = camera_.fov_y_deg();
    host_.set_pen_capture_predicate([this](float cx, float cy) -> bool {
        return pen_machine_.config().enabled &&
               last_vp_rect_.contains(cx, cy) &&
               !gizmo_.is_dragging() &&
               !pick_focus_armed_ &&
               !eyedropper_armed_ &&
               !ruler_active_;
    });
    kitbash_.initialize("assets/kitbash_user", ".work/kitbash_cache");
    build_default_probe_scene();
}

StudioApp::~StudioApp() {
    cancel_export_obj();
    if (export_thread_.joinable()) {
        export_thread_.join();
    }
}

bool StudioApp::start_async_export_obj(const std::filesystem::path& path, float spacing_mm) {
    if (path.empty()) return false;
    if (export_state_ && export_state_->running.load(std::memory_order_acquire)) {
        last_status_ = "Export already running";
        return false;
    }
    if (export_thread_.joinable()) {
        export_thread_.join();
    }

    const auto snap_res = host_.engine().snapshot_program();
    if (!snap_res.ok()) {
        last_status_ = "Export snapshot error: " + snap_res.error();
        return false;
    }

    auto st = export_state_;
    st->cancel_req.store(false, std::memory_order_release);
    st->completed.store(false, std::memory_order_release);
    st->fraction.store(0.0f, std::memory_order_release);
    st->vertices.store(0u, std::memory_order_release);
    st->triangles.store(0u, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(st->msg_mutex);
        st->stage = "starting";
        st->status_text.clear();
        st->target_path = path;
        st->ok = false;
        st->cancelled = false;
        st->stats = {};
    }
    last_export_done_ = false;
    st->running.store(true, std::memory_order_release);

    export_thread_ = std::jthread(
        [snap = std::move(snap_res.value()), path, spacing_mm, st]() mutable {
            sdf_engine::ExportObjOptions opts{};
            opts.spacing_mm = std::clamp(spacing_mm, 0.05f, 4.0f);
            opts.cancel = &st->cancel_req;
            opts.progress = [&st](const sdf_engine::ExportProgress& p) {
                st->fraction.store(p.fraction, std::memory_order_relaxed);
                st->vertices.store(p.vertices, std::memory_order_relaxed);
                st->triangles.store(p.triangles, std::memory_order_relaxed);
                std::lock_guard<std::mutex> lk(st->msg_mutex);
                st->stage = p.stage ? p.stage : "";
            };
            const auto res = sdf_engine::export_program_to_obj(
                snap.world_edits, snap.instructions, path.string(), opts, snap.contours);
            {
                std::lock_guard<std::mutex> lk(st->msg_mutex);
                if (res.ok()) {
                    st->stats = res.value();
                    st->cancelled = res.value().cancelled;
                    st->ok = !st->cancelled;
                    if (st->cancelled) {
                        st->status_text = "OBJ export cancelled";
                    } else {
                        char buf[192];
                        std::snprintf(buf, sizeof(buf), "OBJ exported: %llu tris (%.0f ms)",
                                      static_cast<unsigned long long>(st->stats.triangle_count),
                                      st->stats.total_wall_ms);
                        st->status_text = buf;
                    }
                } else {
                    st->ok = false;
                    st->status_text = "OBJ export failed: " + res.error();
                }
            }
            st->completed.store(true, std::memory_order_release);
            st->running.store(false, std::memory_order_release);
        });

    last_status_ = "Exporting OBJ: " + path.filename().string();
    return true;
}

void StudioApp::cancel_export_obj() {
    if (export_state_) {
        export_state_->cancel_req.store(true, std::memory_order_release);
    }
}

bool StudioApp::is_exporting_obj() const noexcept {
    return export_state_ && export_state_->running.load(std::memory_order_acquire);
}

bool StudioApp::has_completed_export_obj() const noexcept {
    return last_export_done_ || (export_state_ && export_state_->completed.load(std::memory_order_acquire));
}

sdf_engine::ExportObjStats StudioApp::last_export_stats() const {
    if (!export_state_) return {};
    std::lock_guard<std::mutex> lk(export_state_->msg_mutex);
    return export_state_->stats;
}

void StudioApp::poll_export_completion() {
    if (export_state_ && export_state_->completed.exchange(false, std::memory_order_acq_rel)) {
        last_export_done_ = true;
        std::lock_guard<std::mutex> lk(export_state_->msg_mutex);
        if (!export_state_->status_text.empty()) {
            last_status_ = export_state_->status_text;
        }
    }
}

void StudioApp::build_creature_from_template(rig::CreatureTemplate tmpl, std::string_view pose_preset) {
    rig::CreatureSpec spec = rig::make_creature_template(tmpl);
    if (!pose_preset.empty() && pose_preset != "rest") {
        rig::apply_pose_preset(spec, pose_preset);
    }
    rig::build_creature_into_document(doc_, spec);
    loaded_doc_name_ = "Rig: " + spec.name;
    current_doc_path_.clear();
    sel_ = {};
    if (!doc_.objects.empty()) {
        sel_.object_id = doc_.objects[0].id;
    }
    ensure_valid_selection();
    selected_bone_id_ = "chest";
    history_.reset(doc_, sel_);
    sync_document_to_engine("", false, true);
    host_.engine().flush();
    last_status_ = "Built creature: " + spec.name;
}

bool StudioApp::build_creature_from_text(std::string_view description) {
    std::vector<std::string> notes;
    rig::CreatureSpec spec = rig::spec_from_description(description, &notes);
    rig::build_creature_into_document(doc_, spec);
    loaded_doc_name_ = "Rig: " + spec.name;
    current_doc_path_.clear();
    sel_ = {};
    if (!doc_.objects.empty()) sel_.object_id = doc_.objects[0].id;
    ensure_valid_selection();
    selected_bone_id_ = "chest";
    sync_document_to_engine("Build Creature From Text", true, true);
    host_.engine().flush();
    last_status_ = "Generated creature (" + spec.name + ")";
    return true;
}

bool StudioApp::load_creature_rig_json(const std::filesystem::path& path, std::string* out_error) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        if (out_error) *out_error = "Failed to open rig file: " + path.string();
        last_status_ = "Rig open failed";
        return false;
    }
    std::ostringstream ss;
    ss << f.rdbuf();
    rig::CreatureSpec spec{};
    std::string err;
    if (!rig::parse_creature_json(ss.str(), &spec, &err)) {
        if (out_error) *out_error = err;
        last_status_ = "Rig parse error: " + err;
        return false;
    }
    rig::build_creature_into_document(doc_, spec);
    loaded_doc_name_ = "Rig: " + path.filename().string();
    sel_ = {};
    if (!doc_.objects.empty()) sel_.object_id = doc_.objects[0].id;
    ensure_valid_selection();
    selected_bone_id_ = "chest";
    history_.reset(doc_, sel_);
    sync_document_to_engine("", false, true);
    host_.engine().flush();
    last_status_ = "Loaded rig: " + path.filename().string();
    return true;
}

bool StudioApp::save_creature_rig_json(const std::filesystem::path& path, std::string* out_error) const {
    if (!doc_.has_rig) {
        if (out_error) *out_error = "Current document has no Creature Rig";
        return false;
    }
    std::filesystem::create_directories(path.parent_path());
    std::ofstream f(path, std::ios::binary);
    if (!f) {
        if (out_error) *out_error = "Failed to write rig file: " + path.string();
        return false;
    }
    const std::string json = rig::serialize_creature_json(doc_.rig);
    f.write(json.data(), static_cast<std::streamsize>(json.size()));
    return f.good();
}

bool StudioApp::set_creature_bone_pose(const std::string& bone_id, const rig::BonePose& pose, bool record_history) {
    if (!doc_.has_rig || bone_id.empty()) return false;
    doc_.rig.pose[bone_id] = pose;
    return sync_document_to_engine(record_history ? ("Pose " + bone_id) : "", record_history, false);
}

void StudioApp::build_default_probe_scene() {
    doc_ = doc::make_default_studio_document();
    loaded_doc_name_ = "Default Mech Probe";
    current_doc_path_.clear();
    sel_ = {};
    if (!doc_.objects.empty()) {
        sel_.object_id = doc_.objects[0].id;
        if (const auto* grp = doc::find_group_by_cid(doc_, doc_.objects[0].cid); grp && !grp->ops.empty()) {
            sel_.op_id = grp->ops[0].id;
        }
    }
    history_.reset(doc_, sel_);
    sync_document_to_engine("", false, true);
    host_.engine().flush();
}

void StudioApp::new_blank_document() {
    doc_ = doc::make_blank_studio_document();
    loaded_doc_name_ = "Untitled";
    current_doc_path_.clear();
    sel_ = {};
    collapsed_folder_ids_.clear();
    collapsed_stack_op_ids_.clear();
    obj_sel_anchor_id_ = 0u;
    op_sel_anchor_id_ = 0u;
    multi_delta_active_ = false;
    ensure_valid_selection();
    history_.reset(doc_, sel_);
    sync_document_to_engine("", false, true);
    last_status_ = "New document created";
}

bool StudioApp::load_document_file(const std::filesystem::path& path, std::string* out_error) {
    auto res = doc::load_document_file(path);
    if (!res.ok) {
        if (out_error) *out_error = res.error;
        last_status_ = "Load error: " + res.error;
        return false;
    }
    doc::SceneDocument prev_doc = doc_;
    doc::SelectionState prev_sel = sel_;

    doc_ = std::move(res.doc);
    sel_ = {};
    collapsed_folder_ids_.clear();
    collapsed_stack_op_ids_.clear();
    obj_sel_anchor_id_ = 0u;
    op_sel_anchor_id_ = 0u;
    multi_delta_active_ = false;
    ensure_valid_selection();

    std::string sync_err;
    if (!sync_document_to_engine("", false, true, &sync_err)) {
        doc_ = std::move(prev_doc);
        sel_ = prev_sel;
        if (out_error) *out_error = sync_err;
        last_status_ = "Sync error: " + sync_err;
        return false;
    }

    current_doc_path_ = path;
    loaded_doc_name_ = path.filename().string();
    history_.reset(doc_, sel_);
    last_status_ = "Loaded " + loaded_doc_name_;
    return true;
}

bool StudioApp::hot_reload_document_file(const std::filesystem::path& path,
                                         bool preserve_camera,
                                         bool preserve_selection,
                                         bool force_if_dirty,
                                         std::string* out_error,
                                         bool* out_dirty_conflict) {
    if (out_dirty_conflict) *out_dirty_conflict = false;
    if (!force_if_dirty && history_.is_dirty()) {
        if (out_dirty_conflict) *out_dirty_conflict = true;
        if (out_error) *out_error = "unsaved_local_edits";
        last_status_ = "External update waiting (unsaved local edits)";
        return false;
    }

    doc::CodecResult res{};
    for (int attempt = 0; attempt < 3; ++attempt) {
        res = doc::load_document_file(path);
        if (res.ok) break;
        if (attempt + 1 < 3) Sleep(15);
    }
    if (!res.ok) {
        if (out_error) *out_error = res.error;
        last_status_ = "Hot Reload load error: " + res.error;
        return false;
    }

    doc::SceneDocument prev_doc = doc_;
    doc::SelectionState prev_sel = sel_;
    const StudioCamera prev_cam = camera_;
    const std::filesystem::path prev_path = current_doc_path_;

    bool same_file = false;
    if (!prev_path.empty()) {
        std::error_code ec1, ec2;
        const auto c1 = std::filesystem::weakly_canonical(prev_path, ec1);
        const auto c2 = std::filesystem::weakly_canonical(path, ec2);
        same_file = (!ec1 && !ec2 && c1 == c2) || (prev_path == path);
    }

    doc_ = std::move(res.doc);
    if (!preserve_selection) sel_ = {};
    ensure_valid_selection();

    std::string sync_err;
    if (!sync_document_to_engine("", false, !preserve_camera, &sync_err)) {
        doc_ = std::move(prev_doc);
        sel_ = prev_sel;
        camera_ = prev_cam;
        if (out_error) *out_error = sync_err;
        last_status_ = "Hot Reload sync error: " + sync_err;
        return false;
    }

    current_doc_path_ = path;
    loaded_doc_name_ = path.filename().string();
    if (same_file) {
        history_.commit("Hot Reload (External)", doc_, sel_);
        history_.mark_saved(doc_);
    } else {
        history_.reset(doc_, sel_);
    }
    if (debug_view_ == sdf_engine::DebugView::PathRender) {
        reset_render_accumulation();
    }
    last_status_ = "Hot Reloaded " + loaded_doc_name_;
    return true;
}

bool StudioApp::save_document_file(const std::filesystem::path& path, bool as_sdfdoc, std::string* out_error) {
    std::string err;
    if (!doc::save_document_file(doc_, path, as_sdfdoc, &err)) {
        if (out_error) *out_error = err;
        last_status_ = "Save error: " + err;
        return false;
    }
    current_doc_path_ = path;
    loaded_doc_name_ = path.filename().string();
    history_.mark_saved(doc_);
    last_status_ = "Saved " + loaded_doc_name_;
    return true;
}

void StudioApp::trigger_path_modal(StudioPathAction act,
                                   const char* title,
                                   const std::string& default_path,
                                   uint32_t target_op_id) {
    ++os_dialog_blocked_count_;
    pending_path_action_ = act;
    pending_path_op_id_ = target_op_id;
    path_modal_title_ = title ? title : "Path Input";
    std::snprintf(path_modal_buf_, sizeof(path_modal_buf_), "%s", default_path.c_str());
    open_path_modal_pending_ = true;
    last_status_ = std::string("Path prompt opened (--no-dialogs): ") + path_modal_title_;
}

bool StudioApp::apply_path_modal_action(StudioPathAction act, const std::filesystem::path& p) {
    if (p.empty()) {
        last_status_ = "Empty file path ignored";
        return false;
    }
    switch (act) {
    case StudioPathAction::OpenDoc: {
        const bool ok = load_document_file(p);
        if (ok) refresh_project_browser();
        return ok;
    }
    case StudioPathAction::SaveDocSdf:
        return save_document_file(p, true);
    case StudioPathAction::SaveDocMcsg:
        return save_document_file(p, false);
    case StudioPathAction::ExportObj:
        return start_async_export_obj(p, export_spacing_mm_);
    case StudioPathAction::SavePng: {
        std::string serr;
        if (!save_render_png(p, &serr)) {
            last_status_ = "Save PNG failed: " + serr;
            return false;
        }
        return true;
    }
    case StudioPathAction::OpenHdr:
        return load_ibl_preset(3, p);
    case StudioPathAction::OpenRigJson:
        return load_creature_rig_json(p);
    case StudioPathAction::SaveRigJson:
        return save_creature_rig_json(p);
    case StudioPathAction::OpenRefImg: {
        auto& rp = overlay_cfg_.ref_planes[static_cast<size_t>(ref_plane_slot_)];
        uint32_t iw = 0u, ih = 0u;
        std::string rerr;
        if (host_.load_reference_plane_image(static_cast<uint32_t>(ref_plane_slot_), p, &iw, &ih, &rerr)) {
            rp.enabled = true;
            rp.source_name = p.filename().string();
            rp.half_h_mm = 30.0f;
            rp.half_w_mm = 30.0f * (static_cast<float>(iw) / static_cast<float>(std::max(1u, ih)));
            last_status_ = "Loaded Ref " + std::to_string(ref_plane_slot_ + 1) + ": " + rp.source_name;
            return true;
        }
        last_status_ = "Ref load error: " + rerr;
        return false;
    }
    case StudioPathAction::OpenFont: {
        auto* o = doc::find_object(doc_, sel_.object_id);
        auto* g = o ? doc::find_group_by_cid(doc_, o->cid) : nullptr;
        auto* op = g ? doc::find_op_recursive(g->ops, pending_path_op_id_ ? pending_path_op_id_ : sel_.op_id) : nullptr;
        if (!op) return false;
        set_op_extra(*op, "font_path", p.string());
        return sync_document_to_engine("Load Chr Font File", true, false);
    }
    case StudioPathAction::OpenSvg: {
        auto* o = doc::find_object(doc_, sel_.object_id);
        auto* g = o ? doc::find_group_by_cid(doc_, o->cid) : nullptr;
        auto* op = g ? doc::find_op_recursive(g->ops, pending_path_op_id_ ? pending_path_op_id_ : sel_.op_id) : nullptr;
        if (!op) return false;
        std::ifstream ifs(p, std::ios::binary);
        if (!ifs) {
            last_status_ = "SVG open failed: " + p.string();
            return false;
        }
        std::ostringstream ss;
        ss << ifs.rdbuf();
        const std::string ext = doc::extract_svg_path_spec_from_xml(ss.str());
        if (!ext.empty()) {
            set_op_extra(*op, "svg", ext);
            return sync_document_to_engine("Import SVG File", true, false);
        }
        return false;
    }
    case StudioPathAction::None:
        return false;
    }
    return false;
}

void StudioApp::recompute_focus_bounds() {
    if (compiled_doc_.has_bounds) {
        scene_focus_min_ = compiled_doc_.bounds_min;
        scene_focus_max_ = compiled_doc_.bounds_max;
    } else {
        scene_focus_min_ = {-30.0f, -18.0f, -32.0f};
        scene_focus_max_ = {30.0f, 28.0f, 32.0f};
    }
}

bool StudioApp::sync_document_to_engine(const std::string& history_label,
                                        bool record_history,
                                        bool refocus_camera,
                                        std::string* out_error) {
    const auto t0 = std::chrono::steady_clock::now();
    auto compiled = doc::compile_document(doc_);
    const auto sync = host_.engine().apply_compiled_scene(compiled.as_engine_input());
    const auto t1 = std::chrono::steady_clock::now();
    last_sync_ms_ = std::chrono::duration<double, std::milli>(t1 - t0).count();

    if (!sync.ok()) {
        if (out_error) *out_error = sync.error();
        last_status_ = "EngineSync error: " + sync.error();
        return false;
    }
    compiled_doc_ = std::move(compiled);
    ensure_valid_selection();
    recompute_focus_bounds();
    if (record_history) {
        history_.commit(history_label.empty() ? "Edit" : history_label, doc_, sel_);
    }
    if (refocus_camera) {
        camera_.focus_bounds(scene_focus_min_, scene_focus_max_);
    }
    camera_dirty_ = true;
    return true;
}

void StudioApp::sync_materials_only_to_engine() {
    bool need_edit_flag_sync = false;
    auto eps_diff = [](float a, float b) noexcept { return std::abs(a - b) > 1e-4f; };
    for (const auto& we : compiled_doc_.world_edits) {
        const auto em = sdf_engine::unpack_edit_material(we);
        if (!em.has_color && em.material_id < doc_.materials.size()) {
            const auto& md = doc_.materials[em.material_id];
            const bool pbr_changed =
                eps_diff(md.rough, em.rough) || eps_diff(md.metal, em.metal) ||
                eps_diff(md.emit, em.emit) || eps_diff(md.ior, em.ior);
            const bool pbr_non_default =
                md.shader_type != 0u || md.proc_mode != 0u || (md.flags & ~1u) != 0u ||
                std::abs(md.rough - 0.35f) > 1e-4f || md.metal > 1e-4f ||
                md.emit > 1e-4f || std::abs(md.ior - 1.5f) > 1e-4f ||
                md.albedo_override > 1e-4f;
            if ((pbr_changed && (em.has_pbr || em.affect_color)) || (pbr_non_default && !em.has_pbr)) {
                need_edit_flag_sync = true;
                break;
            }
        }
    }
    if (need_edit_flag_sync) {
        sync_document_to_engine("", false, false);
        return;
    }
    compiled_doc_.materials.clear();
    compiled_doc_.materials.reserve(doc_.materials.size());
    for (const auto& md : doc_.materials) {
        compiled_doc_.materials.push_back(material_def_to_desc(md));
    }
    host_.engine().set_materials(compiled_doc_.materials);
    camera_dirty_ = true;
}

void StudioApp::apply_material_preset(size_t mtl_idx, int preset_idx) {
    if (mtl_idx >= doc_.materials.size() || preset_idx < 0 || preset_idx >= 12) return;
    const auto& p = kMaterialPresets[static_cast<size_t>(preset_idx)];
    doc::MaterialDef& m = doc_.materials[mtl_idx];
    m.name = p.label;
    m.shader_type = p.shader_type;
    m.proc_mode = p.proc_mode;
    m.flags = p.flags;
    m.rough = p.rough;
    m.metal = p.metal;
    m.emit = p.emit;
    m.ior = p.ior;
    m.coat_weight = p.coat_w;
    m.coat_rough = p.coat_r;
    m.sss_radius = p.sss_r;
    m.proc_scale = p.proc_scale;
    m.proc_strength = p.proc_str;
    m.proc_detail = p.proc_det;
    m.bump_strength = p.bump;
    m.edge_wear = p.wear;
    m.cavity_strength = p.cav;
    m.sec_rough_delta = p.sec_rd;
    m.proc_warp = p.warp;
    m.albedo_override = p.alb_ov;
    m.albedo_rgb = p.alb;
    m.secondary_rgb = p.sec;
    m.tint_rgb = p.tint;
    if (debug_view_ == sdf_engine::DebugView::Clay) {
        set_debug_view(sdf_engine::DebugView::Shaded);
    }
    sync_materials_only_to_engine();
    history_.commit(std::string("Material Preset: ") + p.label, doc_, sel_);
    last_status_ = std::string("Material #") + std::to_string(mtl_idx) + " -> " + p.label;
}

namespace {

bool contains_case_insensitive_str(std::string_view hay, std::string_view needle) {
    if (needle.empty()) return true;
    auto lower_ch = [](unsigned char c) { return static_cast<unsigned char>(std::tolower(c)); };
    auto it = std::search(hay.begin(), hay.end(), needle.begin(), needle.end(),
                          [&](char a, char b) { return lower_ch(a) == lower_ch(b); });
    return it != hay.end();
}

struct VisibleObjRow {
    uint32_t id = 0u;
    int depth = 0;
    bool is_folder = false;
    bool has_children = false;
    bool eff_visible = true;
    bool eff_locked = false;
};

std::vector<VisibleObjRow> build_visible_object_rows(const doc::SceneDocument& doc,
                                                     const std::string& filter,
                                                     const std::unordered_set<uint32_t>& collapsed_folders) {
    const auto hierarchy = doc::resolve_object_hierarchy(doc);
    std::unordered_map<uint32_t, std::vector<size_t>> children_of;
    std::vector<size_t> top_roots;
    for (size_t i = 0; i < doc.objects.size(); ++i) {
        const uint32_t pid = doc.objects[i].parent_id;
        if (pid != 0u && doc::find_object(doc, pid) && doc::find_object(doc, pid)->is_folder()) {
            children_of[pid].push_back(i);
        } else {
            top_roots.push_back(i);
        }
    }

    auto row_matches = [&](size_t idx) -> bool {
        const auto& o = doc.objects[idx];
        const std::string disp = o.name.empty() ? ("Object_" + std::to_string(idx)) : o.name;
        return contains_case_insensitive_str(disp, filter);
    };
    std::unordered_set<uint32_t> subtree_has_match;
    if (!filter.empty()) {
        std::function<bool(size_t)> mark_match = [&](size_t idx) -> bool {
            bool m = row_matches(idx);
            const auto it = children_of.find(doc.objects[idx].id);
            if (it != children_of.end()) {
                for (size_t ci : it->second) {
                    if (mark_match(ci)) m = true;
                }
            }
            if (m) subtree_has_match.insert(doc.objects[idx].id);
            return m;
        };
        for (size_t ri : top_roots) (void)mark_match(ri);
    }

    std::vector<VisibleObjRow> rows;
    rows.reserve(doc.objects.size());
    std::unordered_set<uint32_t> visited;
    std::function<void(size_t, int)> walk = [&](size_t idx, int depth) {
        const auto& o = doc.objects[idx];
        if (!visited.insert(o.id).second) return;
        if (!filter.empty() && !subtree_has_match.contains(o.id)) return;
        const auto it = children_of.find(o.id);
        const bool has_ch = (it != children_of.end() && !it->second.empty());
        const auto* rinfo = (idx < hierarchy.size()) ? &hierarchy[idx] : nullptr;
        rows.push_back({
            o.id,
            depth,
            o.is_folder(),
            has_ch,
            rinfo ? rinfo->eff_visible : o.visible,
            rinfo ? rinfo->eff_locked : o.locked,
        });
        if (has_ch && (!collapsed_folders.contains(o.id) || !filter.empty())) {
            for (size_t ci : it->second) walk(ci, depth + 1);
        }
    };
    for (size_t ri : top_roots) walk(ri, 0);
    return rows;
}

std::vector<uint32_t> collect_visible_stack_op_ids(const std::vector<doc::CsgOpNode>& ops,
                                                   const std::unordered_set<uint32_t>& collapsed_ops) {
    std::vector<uint32_t> ids;
    std::function<void(const std::vector<doc::CsgOpNode>&)> walk = [&](const std::vector<doc::CsgOpNode>& list) {
        for (const auto& op : list) {
            ids.push_back(op.id);
            if (op.type == "group" && !collapsed_ops.contains(op.id)) {
                walk(op.children);
            }
        }
    };
    walk(ops);
    return ids;
}

uint32_t count_geometry_ops_in_subtree(const doc::CsgOpNode& node) noexcept {
    if (node.type != "group") return 1u;
    uint32_t c = 0u;
    for (const auto& ch : node.children) c += count_geometry_ops_in_subtree(ch);
    return c;
}

} // namespace

void StudioApp::ensure_valid_selection() noexcept {
    if (doc_.objects.empty()) {
        sel_.object_id = 0;
        sel_.selected_object_ids.clear();
        sel_.op_id = 0;
        sel_.selected_op_ids.clear();
        sel_.shape_mode = false;
        sel_.curve_point_idx = -1;
        return;
    }
    const auto* obj = doc::find_object(doc_, sel_.object_id);
    if (!obj) {
        uint32_t fallback_id = doc_.objects[0].id;
        for (const auto& cand : doc_.objects) {
            if (!cand.is_folder()) {
                fallback_id = cand.id;
                break;
            }
        }
        sel_.object_id = fallback_id;
        sel_.op_id = 0;
        sel_.selected_op_ids.clear();
    }
    doc::normalize_selection(doc_, sel_);

    obj = doc::find_object(doc_, sel_.object_id);
    if (!obj || obj->is_folder()) {
        sel_.op_id = 0;
        sel_.selected_op_ids.clear();
        sel_.shape_mode = false;
        sel_.curve_point_idx = -1;
        return;
    }

    const auto* grp = doc::find_group_by_cid(doc_, obj->cid);
    if (!grp || grp->ops.empty()) {
        sel_.op_id = 0;
        sel_.selected_op_ids.clear();
        sel_.curve_point_idx = -1;
        return;
    }
    if (sel_.op_id == 0 || !doc::find_op_recursive(grp->ops, sel_.op_id)) {
        sel_.op_id = grp->ops[0].id;
        sel_.selected_op_ids = {sel_.op_id};
        sel_.mirror_x_side = false;
        sel_.mirror_copy_mask = 0u;
        sel_.curve_point_idx = -1;
    } else if (const auto* op = doc::find_op_recursive(grp->ops, sel_.op_id)) {
        const uint8_t m = op->has_m_flag ? static_cast<uint8_t>(op->m_flag & 7) : 0u;
        sel_.mirror_copy_mask &= m;
        sel_.mirror_x_side = (sel_.mirror_copy_mask & 1u) != 0u;
        if (!sel_.shape_mode || sel_.selected_op_ids.size() > 1u || !doc::is_curve_op_type(op->type) ||
            sel_.curve_point_idx < 0 ||
            static_cast<size_t>(sel_.curve_point_idx) >= op->curve_points.size()) {
            sel_.curve_point_idx = -1;
        }
        if (!sel_.shape_mode || sel_.selected_op_ids.size() > 1u || op->type != "bpoly" ||
            sel_.bpoly_vert_idx < 0) {
            sel_.bpoly_vert_idx = -1;
        } else {
            const auto bverts = parse_bpoly_ui(*op);
            if (static_cast<size_t>(sel_.bpoly_vert_idx) >= bverts.size()) {
                sel_.bpoly_vert_idx = -1;
            }
        }
    }
    doc::normalize_selection(doc_, sel_);
}

void StudioApp::select_object(uint32_t object_id, uint32_t op_id) noexcept {
    sel_.object_id = object_id;
    sel_.selected_object_ids = (object_id != 0u) ? std::vector<uint32_t>{object_id} : std::vector<uint32_t>{};
    obj_sel_anchor_id_ = object_id;
    sel_.op_id = op_id;
    sel_.selected_op_ids = (op_id != 0u) ? std::vector<uint32_t>{op_id} : std::vector<uint32_t>{};
    op_sel_anchor_id_ = op_id;
    if (op_id == 0u) {
        sel_.shape_mode = false;
    }
    sel_.mirror_x_side = false;
    sel_.mirror_copy_mask = 0u;
    sel_.curve_point_idx = -1;
    sel_.bpoly_vert_idx = -1;
    sel_.tube_sub_mode = doc::CurveEditSubMode::Whole;
    sel_.loft_station_idx = -1;
    sel_.loft_vert_idx = -1;
    last_picked_array_index_ = 0u;
    curve_pt_snap_dragging_ = false;
    curve_pt_free_dragging_ = false;
    curve_pt_press_armed_ = false;
    curve_pt_drag_idx_ = -1;
    bpoly_vert_dragging_ = false;
    bpoly_fillet_dragging_ = false;
    bpoly_vert_press_armed_ = false;
    bpoly_fillet_press_armed_ = false;
    loft_vert_dragging_ = false;
    loft_vert_press_armed_ = false;
    loft_press_station_ = -1;
    loft_press_vert_ = -1;
    ensure_valid_selection();
    camera_dirty_ = true;
}

void StudioApp::select_object_multi(uint32_t object_id, bool shift, bool ctrl) noexcept {
    if (object_id == 0u || !doc::find_object(doc_, object_id)) return;
    if (!shift && !ctrl) {
        select_object(object_id, 0u);
        return;
    }
    sel_.shape_mode = false;
    sel_.op_id = 0u;
    sel_.selected_op_ids.clear();
    sel_.curve_point_idx = -1;
    sel_.mirror_x_side = false;
    sel_.mirror_copy_mask = 0u;
    last_picked_array_index_ = 0u;
    curve_pt_snap_dragging_ = false;
    curve_pt_drag_idx_ = -1;

    if (ctrl && !shift) {
        auto it = std::find(sel_.selected_object_ids.begin(), sel_.selected_object_ids.end(), object_id);
        if (it != sel_.selected_object_ids.end()) {
            if (sel_.selected_object_ids.size() > 1u) {
                sel_.selected_object_ids.erase(it);
                if (sel_.object_id == object_id) {
                    sel_.object_id = sel_.selected_object_ids.back();
                }
            }
        } else {
            sel_.selected_object_ids.push_back(object_id);
            sel_.object_id = object_id;
        }
        obj_sel_anchor_id_ = object_id;
    } else if (shift) {
        const auto rows = build_visible_object_rows(doc_, outliner_filter_, collapsed_folder_ids_);
        const uint32_t anchor = (obj_sel_anchor_id_ != 0u) ? obj_sel_anchor_id_ : sel_.object_id;
        int a_idx = -1, b_idx = -1;
        for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
            if (rows[static_cast<size_t>(i)].id == anchor) a_idx = i;
            if (rows[static_cast<size_t>(i)].id == object_id) b_idx = i;
        }
        if (a_idx >= 0 && b_idx >= 0) {
            const int lo = std::min(a_idx, b_idx);
            const int hi = std::max(a_idx, b_idx);
            if (!ctrl) sel_.selected_object_ids.clear();
            for (int i = lo; i <= hi; ++i) {
                const uint32_t rid = rows[static_cast<size_t>(i)].id;
                if (std::find(sel_.selected_object_ids.begin(), sel_.selected_object_ids.end(), rid) == sel_.selected_object_ids.end()) {
                    sel_.selected_object_ids.push_back(rid);
                }
            }
            sel_.object_id = object_id;
            if (obj_sel_anchor_id_ == 0u) obj_sel_anchor_id_ = anchor;
        } else {
            sel_.selected_object_ids = {object_id};
            sel_.object_id = object_id;
            obj_sel_anchor_id_ = object_id;
        }
    }
    ensure_valid_selection();
    gizmo_.reset_drag();
    camera_dirty_ = true;
}

void StudioApp::select_op_multi(uint32_t op_id, bool shift, bool ctrl) noexcept {
    const auto* obj = doc::find_object(doc_, sel_.object_id);
    const auto* grp = (obj && !obj->is_folder()) ? doc::find_group_by_cid(doc_, obj->cid) : nullptr;
    if (!grp || op_id == 0u || !doc::find_op_recursive(grp->ops, op_id)) return;

    sel_.shape_mode = true;
    sel_.mirror_x_side = false;
    sel_.mirror_copy_mask = 0u;
    sel_.curve_point_idx = -1;
    sel_.bpoly_vert_idx = -1;
    sel_.tube_sub_mode = doc::CurveEditSubMode::Whole;
    sel_.loft_station_idx = -1;
    sel_.loft_vert_idx = -1;

    if (!shift && !ctrl) {
        sel_.op_id = op_id;
        sel_.selected_op_ids = {op_id};
        op_sel_anchor_id_ = op_id;
    } else if (ctrl && !shift) {
        auto it = std::find(sel_.selected_op_ids.begin(), sel_.selected_op_ids.end(), op_id);
        if (it != sel_.selected_op_ids.end()) {
            if (sel_.selected_op_ids.size() > 1u) {
                sel_.selected_op_ids.erase(it);
                if (sel_.op_id == op_id) sel_.op_id = sel_.selected_op_ids.back();
            }
        } else {
            sel_.selected_op_ids.push_back(op_id);
            sel_.op_id = op_id;
        }
        op_sel_anchor_id_ = op_id;
    } else if (shift) {
        const auto vis_ops = collect_visible_stack_op_ids(grp->ops, collapsed_stack_op_ids_);
        const uint32_t anchor = (op_sel_anchor_id_ != 0u) ? op_sel_anchor_id_ : sel_.op_id;
        int a_idx = -1, b_idx = -1;
        for (int i = 0; i < static_cast<int>(vis_ops.size()); ++i) {
            if (vis_ops[static_cast<size_t>(i)] == anchor) a_idx = i;
            if (vis_ops[static_cast<size_t>(i)] == op_id) b_idx = i;
        }
        if (a_idx >= 0 && b_idx >= 0) {
            const int lo = std::min(a_idx, b_idx);
            const int hi = std::max(a_idx, b_idx);
            if (!ctrl) sel_.selected_op_ids.clear();
            for (int i = lo; i <= hi; ++i) {
                const uint32_t oid = vis_ops[static_cast<size_t>(i)];
                if (std::find(sel_.selected_op_ids.begin(), sel_.selected_op_ids.end(), oid) == sel_.selected_op_ids.end()) {
                    sel_.selected_op_ids.push_back(oid);
                }
            }
            sel_.op_id = op_id;
            if (op_sel_anchor_id_ == 0u) op_sel_anchor_id_ = anchor;
        } else {
            sel_.selected_op_ids = {op_id};
            sel_.op_id = op_id;
            op_sel_anchor_id_ = op_id;
        }
    }
    ensure_valid_selection();
    gizmo_.reset_drag();
}

void StudioApp::set_shape_mode(bool enabled) noexcept {
    focus_scope_ = FocusScope::Viewport;
    if (const auto* o = doc::find_object(doc_, sel_.object_id); o && o->is_folder()) {
        enabled = false;
    }
    if (sel_.shape_mode != enabled) {
        sel_.shape_mode = enabled;
        if (!sel_.shape_mode) {
            sel_.curve_point_idx = -1;
            sel_.bpoly_vert_idx = -1;
            sel_.tube_sub_mode = doc::CurveEditSubMode::Whole;
            sel_.loft_station_idx = -1;
            sel_.loft_vert_idx = -1;
            curve_pt_snap_dragging_ = false;
            curve_pt_free_dragging_ = false;
            curve_pt_press_armed_ = false;
            curve_pt_drag_idx_ = -1;
            bpoly_vert_dragging_ = false;
            bpoly_fillet_dragging_ = false;
            bpoly_vert_press_armed_ = false;
            bpoly_fillet_press_armed_ = false;
            loft_vert_dragging_ = false;
            loft_vert_press_armed_ = false;
            loft_press_station_ = -1;
            loft_press_vert_ = -1;
        }
        ensure_valid_selection();
        gizmo_.reset_drag();
        last_status_ = sel_.shape_mode ? "Mode: Shape (CSG Op)" : "Mode: World (Object)";
    }
}

void StudioApp::set_tube_sub_mode(doc::CurveEditSubMode mode) noexcept {
    sel_.tube_sub_mode = mode;
    curve_pt_snap_dragging_ = false;
    curve_pt_free_dragging_ = false;
    curve_pt_press_armed_ = false;
    curve_pt_drag_idx_ = -1;
    loft_vert_dragging_ = false;
    loft_vert_press_armed_ = false;
    loft_press_station_ = -1;
    loft_press_vert_ = -1;
    if (mode == doc::CurveEditSubMode::Whole) {
        sel_.curve_point_idx = -1;
        sel_.loft_station_idx = -1;
        sel_.loft_vert_idx = -1;
    } else if (mode == doc::CurveEditSubMode::Spine) {
        sel_.loft_station_idx = -1;
        sel_.loft_vert_idx = -1;
    } else if (mode == doc::CurveEditSubMode::Sections) {
        sel_.curve_point_idx = -1;
        if (auto* obj = doc::find_object(doc_, sel_.object_id); obj && !obj->is_folder()) {
            if (auto* grp = doc::find_group_by_cid(doc_, obj->cid)) {
                if (auto* op = doc::find_op_recursive(grp->ops, sel_.op_id);
                    op && doc::is_curve_op_type(op->type) && op->tube_struct_mode == doc::TubeStructMode::Loft) {
                    if (op->tube_loft_stations.size() < 2u) {
                        doc::ensure_default_loft_stations(*op);
                        sync_document_to_engine("Init Loft Stations", true, false);
                    }
                    if (sel_.loft_station_idx < 0 ||
                        static_cast<size_t>(sel_.loft_station_idx) >= op->tube_loft_stations.size()) {
                        sel_.loft_station_idx = op->tube_loft_stations.empty() ? -1 : 0;
                    }
                    sel_.loft_vert_idx = -1;
                }
            }
        }
    }
    camera_dirty_ = true;
}

void StudioApp::set_selected_loft_station(int32_t idx) noexcept {
    if (idx < 0) {
        sel_.loft_station_idx = -1;
        sel_.loft_vert_idx = -1;
        if (sel_.tube_sub_mode == doc::CurveEditSubMode::Sections) {
            sel_.tube_sub_mode = doc::CurveEditSubMode::Whole;
        }
        return;
    }
    sel_.tube_sub_mode = doc::CurveEditSubMode::Sections;
    sel_.curve_point_idx = -1;
    sel_.loft_station_idx = idx;
    sel_.loft_vert_idx = -1;
    ensure_valid_selection();
    camera_dirty_ = true;
}

void StudioApp::toggle_shape_mode() noexcept {
    set_shape_mode(!sel_.shape_mode);
}

const doc::PickMapping* StudioApp::pick_at_engine_pixel(uint32_t px, uint32_t py, bool shift, bool ctrl) {
    const auto hit = host_.engine().pick(px, py);
    if (!hit.ok() || hit.value().edit == 0u) {
        return nullptr;
    }
    const uint32_t pick_eid =
        ((sel_.shape_mode || eyedropper_armed_) && hit.value().replace_edit != 0u)
            ? hit.value().replace_edit
            : hit.value().edit;
    const auto* pm = compiled_doc_.find_pick(pick_eid);
    if (!pm) {
        pm = compiled_doc_.find_pick(hit.value().edit);
    }
    if (!pm) {
        return nullptr;
    }
    focus_scope_ = FocusScope::Viewport;
    last_picked_array_index_ = pm->array_index;
    last_picked_array_from_object_ = pm->array_from_object;
    if (shift || ctrl) {
        if (sel_.shape_mode && pm->object_id == sel_.object_id && pm->op_id != 0u) {
            select_op_multi(pm->op_id, shift, ctrl);
        } else {
            select_object_multi(pm->object_id, shift, ctrl);
        }
    } else {
        const bool target_changed = (sel_.object_id != pm->object_id) || (sel_.op_id != pm->op_id);
        sel_.object_id = pm->object_id;
        sel_.selected_object_ids = {pm->object_id};
        obj_sel_anchor_id_ = pm->object_id;
        sel_.op_id = pm->op_id;
        sel_.selected_op_ids = (pm->op_id != 0u) ? std::vector<uint32_t>{pm->op_id} : std::vector<uint32_t>{};
        op_sel_anchor_id_ = pm->op_id;
        if (target_changed) {
            sel_.curve_point_idx = -1;
            sel_.bpoly_vert_idx = -1;
        }
        sel_.mirror_copy_mask = pm->mirror_copy_mask;
        sel_.mirror_x_side = pm->mirror_x_copy;
        ensure_valid_selection();
    }
    if (pm->array_index > 0u) {
        last_status_ = std::string(sel_.shape_mode ? "Picked Shape Op [Array #" : "Picked Object [Array #") +
                       std::to_string(pm->array_index) + "]";
    } else {
        last_status_ = (sel_.selected_object_ids.size() > 1u)
            ? ("Selected " + std::to_string(sel_.selected_object_ids.size()) + " Objects")
            : (sel_.shape_mode ? "Picked Shape Op" : "Picked Object");
    }
    return pm;
}

const doc::PickMapping* StudioApp::pick_at_viewport_pos(float mouse_x, float mouse_y, bool shift, bool ctrl) {
    uint32_t px = 0, py = 0;
    const uint32_t ew = host_.engine().output_width();
    const uint32_t eh = host_.engine().output_height();
    if (!viewport_to_engine_pixel(last_vp_rect_, ew, eh, mouse_x, mouse_y, px, py)) {
        return nullptr;
    }
    return pick_at_engine_pixel(px, py, shift, ctrl);
}

bool StudioApp::make_selected_unique() {
    uint32_t new_cid = 0;
    if (!doc::make_object_unique(doc_, sel_.object_id, &new_cid)) {
        last_status_ = "Object already has a unique Group";
        return false;
    }
    ensure_valid_selection();
    if (sync_document_to_engine("Make Unique", true, false)) {
        last_status_ = "Made unique group cid=" + std::to_string(new_cid);
        return true;
    }
    return false;
}

bool StudioApp::is_shape_target() const noexcept {
    if (focus_scope_ == FocusScope::Objects) return false;
    if (focus_scope_ == FocusScope::Stack) return (sel_.op_id != 0u);
    return sel_.shape_mode && (sel_.op_id != 0u);
}

bool StudioApp::create_folder_from_selection(bool empty_only) {
    if (gizmo_.is_dragging() || history_.is_dragging()) {
        history_.commit_drag(doc_, sel_);
        gizmo_.reset_drag();
    }
    uint32_t fid = 0u;
    if (empty_only) {
        uint32_t parent_id = 0u;
        if (const auto* cur = doc::find_object(doc_, sel_.object_id)) {
            parent_id = cur->is_folder() ? cur->id : cur->parent_id;
        }
        fid = doc::add_folder_object(doc_, "", parent_id);
    } else {
        const auto roots = doc::filter_object_selection_roots(
            doc_, !sel_.selected_object_ids.empty() ? sel_.selected_object_ids : std::vector<uint32_t>{sel_.object_id});
        fid = doc::group_objects_into_folder(doc_, roots, "", true);
    }
    if (fid == 0u) return false;
    sel_.object_id = fid;
    sel_.selected_object_ids = {fid};
    obj_sel_anchor_id_ = fid;
    sel_.op_id = 0u;
    sel_.selected_op_ids.clear();
    sel_.shape_mode = false;
    focus_scope_ = FocusScope::Objects;
    ensure_valid_selection();
    if (sync_document_to_engine(empty_only ? "New Folder" : "Group into Folder", true, false)) {
        last_status_ = empty_only ? "Created folder" : "Grouped selection into folder";
        return true;
    }
    return false;
}

bool StudioApp::ungroup_selected_folder() {
    auto* obj = doc::find_object(doc_, sel_.object_id);
    if (!obj || !obj->is_folder()) return false;
    std::vector<uint32_t> lifted;
    if (!doc::ungroup_folder(doc_, obj->id, &lifted)) return false;
    sel_.selected_object_ids = lifted;
    sel_.object_id = lifted.empty() ? 0u : lifted.back();
    obj_sel_anchor_id_ = sel_.object_id;
    sel_.shape_mode = false;
    sel_.op_id = 0u;
    sel_.selected_op_ids.clear();
    ensure_valid_selection();
    if (sync_document_to_engine("Ungroup Folder", true, false)) {
        last_status_ = "Ungrouped folder";
        return true;
    }
    return false;
}

bool StudioApp::center_selected_folder_pivot() {
    auto* obj = doc::find_object(doc_, sel_.object_id);
    if (!obj || !obj->is_folder()) return false;
    const auto hierarchy = doc::resolve_object_hierarchy(doc_);
    std::array<double, 3> avg{0.0, 0.0, 0.0};
    size_t cnt = 0u;
    const auto sub = doc::collect_object_subtree_ids(doc_, obj->id);
    for (uint32_t sid : sub) {
        if (sid == obj->id) continue;
        const auto* child = doc::find_object(doc_, sid);
        const auto* rinfo = doc::find_resolved_object(hierarchy, sid);
        if (!child || child->is_folder() || !rinfo) continue;
        avg[0] += rinfo->world_trs.t[0];
        avg[1] += rinfo->world_trs.t[1];
        avg[2] += rinfo->world_trs.t[2];
        ++cnt;
    }
    if (cnt == 0u) return false;
    const auto* rfolder = doc::find_resolved_object(hierarchy, obj->id);
    doc::TransformTrs next_w = rfolder ? rfolder->world_trs : obj->transform;
    next_w.t = {
        static_cast<float>(avg[0] / double(cnt)),
        static_cast<float>(avg[1] / double(cnt)),
        static_cast<float>(avg[2] / double(cnt)),
    };
    if (!doc::move_folder_pivot_preserving_children(doc_, obj->id, next_w)) return false;
    if (sync_document_to_engine("Center Folder Pivot", true, false)) {
        last_status_ = "Centered folder pivot";
        return true;
    }
    return false;
}

bool StudioApp::group_selected_ops_in_stack(const std::string& mode, float blend_mm) {
    auto* obj = doc::find_object(doc_, sel_.object_id);
    auto* grp = (obj && !obj->is_folder()) ? doc::find_group_by_cid(doc_, obj->cid) : nullptr;
    if (!grp) return false;
    const auto roots = doc::filter_op_selection_roots(
        *grp, !sel_.selected_op_ids.empty() ? sel_.selected_op_ids : std::vector<uint32_t>{sel_.op_id});
    if (roots.empty()) return false;
    uint32_t gid = 0u;
    if (!doc::wrap_ops_in_csg_group(doc_, *grp, roots, "", mode, blend_mm, &gid)) {
        last_status_ = "Cannot wrap CSG group (sibling/depth limit 8)";
        return false;
    }
    sel_.op_id = gid;
    sel_.selected_op_ids = {gid};
    op_sel_anchor_id_ = gid;
    sel_.shape_mode = true;
    ensure_valid_selection();
    if (sync_document_to_engine(mode.empty() && blend_mm <= 1e-4f ? "Group Stack Folder" : "Wrap CSG Scope", true, false)) {
        last_status_ = (mode.empty() && blend_mm <= 1e-4f) ? "Created CSG Stack Folder" : "Wrapped CSG Scope";
        return true;
    }
    return false;
}

bool StudioApp::ungroup_selected_stack_group() {
    auto* obj = doc::find_object(doc_, sel_.object_id);
    auto* grp = (obj && !obj->is_folder()) ? doc::find_group_by_cid(doc_, obj->cid) : nullptr;
    if (!grp || sel_.op_id == 0u) return false;
    std::vector<uint32_t> lifted;
    if (!doc::ungroup_csg_group(*grp, sel_.op_id, &lifted)) return false;
    sel_.selected_op_ids = lifted;
    sel_.op_id = lifted.empty() ? 0u : lifted.back();
    op_sel_anchor_id_ = sel_.op_id;
    sel_.shape_mode = true;
    ensure_valid_selection();
    if (sync_document_to_engine("Ungroup CSG Stack", true, false)) {
        last_status_ = "Ungrouped CSG group";
        return true;
    }
    return false;
}

bool StudioApp::duplicate_selected_object() {
    if (gizmo_.is_dragging() || history_.is_dragging()) {
        history_.commit_drag(doc_, sel_);
        gizmo_.reset_drag();
    }
    const auto roots = doc::filter_object_selection_roots(
        doc_, !sel_.selected_object_ids.empty() ? sel_.selected_object_ids : std::vector<uint32_t>{sel_.object_id});
    if (roots.empty()) return false;
    std::vector<uint32_t> created;
    for (uint32_t rid : roots) {
        uint32_t new_id = 0u;
        if (doc::duplicate_object_instance(doc_, rid, &new_id)) {
            created.push_back(new_id);
        }
    }
    if (created.empty()) return false;
    sel_.selected_object_ids = created;
    sel_.object_id = created.back();
    obj_sel_anchor_id_ = sel_.object_id;
    sel_.shape_mode = false;
    sel_.op_id = 0u;
    sel_.selected_op_ids.clear();
    focus_scope_ = FocusScope::Objects;
    ensure_valid_selection();
    if (sync_document_to_engine(created.size() > 1u ? "Duplicate Selected" : "Duplicate Instance", true, false)) {
        last_status_ = created.size() > 1u
            ? ("Duplicated " + std::to_string(created.size()) + " items")
            : "Duplicated instance (shared cid)";
        return true;
    }
    return false;
}

bool StudioApp::duplicate_selected() {
    if (gizmo_.is_dragging() || history_.is_dragging()) {
        history_.commit_drag(doc_, sel_);
        gizmo_.reset_drag();
    }
    if (is_shape_target()) {
        auto* obj = doc::find_object(doc_, sel_.object_id);
        auto* grp = (obj && !obj->is_folder()) ? doc::find_group_by_cid(doc_, obj->cid) : nullptr;
        if (!grp) return false;
        const auto roots = doc::filter_op_selection_roots(
            *grp, !sel_.selected_op_ids.empty() ? sel_.selected_op_ids : std::vector<uint32_t>{sel_.op_id});
        std::vector<uint32_t> created;
        for (uint32_t oid : roots) {
            uint32_t new_op_id = 0u;
            if (doc::duplicate_op_in_group(doc_, *grp, oid, &new_op_id)) {
                if (auto* copied_op = doc::find_op_recursive(grp->ops, new_op_id)) {
                    copied_op->transform.t[0] += 4.0f;
                }
                created.push_back(new_op_id);
            }
        }
        if (!created.empty()) {
            sel_.selected_op_ids = created;
            sel_.op_id = created.back();
            op_sel_anchor_id_ = sel_.op_id;
            sel_.shape_mode = true;
            ensure_valid_selection();
            if (sync_document_to_engine("Duplicate CSG Op", true, false)) {
                last_status_ = created.size() > 1u ? ("Duplicated " + std::to_string(created.size()) + " ops") : "Duplicated CSG op";
                return true;
            }
        }
        return false;
    }
    return duplicate_selected_object();
}

bool StudioApp::copy_selected() {
    if (is_shape_target()) {
        const auto* obj = doc::find_object(doc_, sel_.object_id);
        const auto* grp = (obj && !obj->is_folder()) ? doc::find_group_by_cid(doc_, obj->cid) : nullptr;
        if (!grp) return false;
        const auto roots = doc::filter_op_selection_roots(
            *grp, !sel_.selected_op_ids.empty() ? sel_.selected_op_ids : std::vector<uint32_t>{sel_.op_id});
        if (clipboard_.copy_ops(doc_, sel_.object_id, roots, false)) {
            last_status_ = roots.size() > 1u ? ("Copied " + std::to_string(roots.size()) + " CSG ops") : "Copied CSG op to clipboard";
            return true;
        }
        return false;
    }
    const auto roots = doc::filter_object_selection_roots(
        doc_, !sel_.selected_object_ids.empty() ? sel_.selected_object_ids : std::vector<uint32_t>{sel_.object_id});
    if (clipboard_.copy_objects(doc_, roots, false)) {
        last_status_ = roots.size() > 1u ? ("Copied " + std::to_string(roots.size()) + " objects") : "Copied Object to clipboard";
        return true;
    }
    return false;
}

bool StudioApp::cut_selected() {
    if (gizmo_.is_dragging() || history_.is_dragging()) {
        history_.commit_drag(doc_, sel_);
        gizmo_.reset_drag();
    }
    if (is_shape_target()) {
        auto* obj = doc::find_object(doc_, sel_.object_id);
        auto* grp = (obj && !obj->is_folder()) ? doc::find_group_by_cid(doc_, obj->cid) : nullptr;
        if (!grp) return false;
        const auto roots = doc::filter_op_selection_roots(
            *grp, !sel_.selected_op_ids.empty() ? sel_.selected_op_ids : std::vector<uint32_t>{sel_.op_id});
        uint32_t remove_geom = 0u;
        for (uint32_t oid : roots) {
            if (const auto* op = doc::find_op_recursive(grp->ops, oid)) remove_geom += count_geometry_ops_in_subtree(*op);
        }
        const uint32_t total_geom = doc::count_geometry_ops_in_group(*grp);
        if (total_geom <= remove_geom) {
            clipboard_.copy_ops(doc_, sel_.object_id, roots, false);
            last_status_ = "Cannot cut all CSG ops in group (copied instead)";
            return false;
        }
        if (!clipboard_.copy_ops(doc_, sel_.object_id, roots, true)) return false;
        bool any = false;
        for (uint32_t oid : roots) {
            if (doc::delete_op_in_group(*grp, oid)) any = true;
        }
        if (any) {
            sel_.op_id = 0;
            sel_.selected_op_ids.clear();
            ensure_valid_selection();
            if (sync_document_to_engine("Cut CSG Op", true, false)) {
                last_status_ = "Cut CSG op to clipboard";
                return true;
            }
        }
        return false;
    }

    const auto roots = doc::filter_object_selection_roots(
        doc_, !sel_.selected_object_ids.empty() ? sel_.selected_object_ids : std::vector<uint32_t>{sel_.object_id});
    uint32_t remove_non_folders = 0u;
    for (uint32_t rid : roots) {
        for (uint32_t sid : doc::collect_object_subtree_ids(doc_, rid)) {
            if (const auto* so = doc::find_object(doc_, sid); so && !so->is_folder()) ++remove_non_folders;
        }
    }
    if (doc::count_non_folder_objects(doc_) <= remove_non_folders) {
        clipboard_.copy_objects(doc_, roots, false);
        last_status_ = "Cannot cut last scene object (copied instead)";
        return false;
    }
    if (!clipboard_.copy_objects(doc_, roots, true)) return false;
    bool any = false;
    for (uint32_t rid : roots) {
        if (doc::delete_object(doc_, rid)) any = true;
    }
    if (any) {
        sel_.object_id = 0;
        sel_.selected_object_ids.clear();
        sel_.op_id = 0;
        sel_.selected_op_ids.clear();
        sel_.shape_mode = false;
        ensure_valid_selection();
        if (sync_document_to_engine("Cut Object", true, false)) {
            last_status_ = "Cut Object to clipboard";
            return true;
        }
    }
    return false;
}

bool StudioApp::paste_clipboard(bool as_instance, bool preserve_local) {
    if (gizmo_.is_dragging() || history_.is_dragging()) {
        history_.commit_drag(doc_, sel_);
        gizmo_.reset_drag();
    }
    doc::SceneDocument next_doc = doc_;
    doc::SelectionState next_sel = sel_;
    std::string st;
    if (!clipboard_.paste_into(next_doc, next_sel, as_instance, preserve_local, &st)) {
        if (!st.empty()) last_status_ = st;
        return false;
    }
    doc::SceneDocument prev_doc = doc_;
    doc::SelectionState prev_sel = sel_;
    doc_ = std::move(next_doc);
    sel_ = next_sel;
    focus_scope_ = sel_.shape_mode ? FocusScope::Stack : FocusScope::Objects;
    if (!sync_document_to_engine(as_instance ? "Paste Instance" : "Paste", true, false)) {
        doc_ = std::move(prev_doc);
        sel_ = prev_sel;
        return false;
    }
    if (!st.empty()) last_status_ = st;
    return true;
}

bool StudioApp::delete_selected() {
    if (gizmo_.is_dragging() || history_.is_dragging()) {
        history_.commit_drag(doc_, sel_);
        gizmo_.reset_drag();
    }
    if (is_shape_target()) {
        if (auto* obj = doc::find_object(doc_, sel_.object_id); obj && !obj->is_folder()) {
            if (auto* grp = doc::find_group_by_cid(doc_, obj->cid)) {
                const auto roots = doc::filter_op_selection_roots(
                    *grp, !sel_.selected_op_ids.empty() ? sel_.selected_op_ids : std::vector<uint32_t>{sel_.op_id});
                uint32_t remove_geom = 0u;
                for (uint32_t oid : roots) {
                    if (const auto* op = doc::find_op_recursive(grp->ops, oid)) {
                        remove_geom += count_geometry_ops_in_subtree(*op);
                    }
                }
                const uint32_t total_geom = doc::count_geometry_ops_in_group(*grp);
                if (total_geom <= remove_geom) {
                    last_status_ = "Cannot delete all CSG ops in group";
                    return false;
                }
                bool any = false;
                for (uint32_t oid : roots) {
                    if (doc::delete_op_in_group(*grp, oid)) any = true;
                }
                if (any) {
                    sel_.op_id = 0;
                    sel_.selected_op_ids.clear();
                    ensure_valid_selection();
                    return sync_document_to_engine(roots.size() > 1u ? "Delete CSG Ops" : "Delete CSG Op", true, false);
                }
            }
        }
        return false;
    }
    const auto roots = doc::filter_object_selection_roots(
        doc_, !sel_.selected_object_ids.empty() ? sel_.selected_object_ids : std::vector<uint32_t>{sel_.object_id});
    if (roots.empty()) return false;
    uint32_t remove_non_folders = 0u;
    for (uint32_t rid : roots) {
        for (uint32_t sid : doc::collect_object_subtree_ids(doc_, rid)) {
            if (const auto* so = doc::find_object(doc_, sid); so && !so->is_folder()) ++remove_non_folders;
        }
    }
    if (doc::count_non_folder_objects(doc_) <= remove_non_folders) {
        last_status_ = "Cannot delete last scene object";
        return false;
    }
    bool any = false;
    for (uint32_t rid : roots) {
        if (doc::delete_object(doc_, rid)) any = true;
    }
    if (any) {
        sel_.object_id = 0;
        sel_.selected_object_ids.clear();
        sel_.op_id = 0;
        sel_.selected_op_ids.clear();
        sel_.shape_mode = false;
        ensure_valid_selection();
        return sync_document_to_engine(roots.size() > 1u ? "Delete Selected" : "Delete Object", true, false);
    }
    return false;
}

bool StudioApp::bake_selected_array(bool unique_groups) {
    if (gizmo_.is_dragging() || history_.is_dragging()) {
        history_.commit_drag(doc_, sel_);
        gizmo_.reset_drag();
    }
    if (is_shape_target()) {
        auto* obj = doc::find_object(doc_, sel_.object_id);
        auto* grp = obj ? doc::find_group_by_cid(doc_, obj->cid) : nullptr;
        std::vector<uint32_t> new_ids;
        if (grp && doc::bake_op_array(doc_, *grp, sel_.object_id, sel_.op_id, &new_ids)) {
            if (!new_ids.empty()) {
                sel_.op_id = new_ids.back();
                sel_.selected_op_ids = new_ids;
                op_sel_anchor_id_ = sel_.op_id;
            }
            ensure_valid_selection();
            if (sync_document_to_engine("Bake Op Array", true, false)) {
                last_status_ = "Baked CSG op array (" + std::to_string(new_ids.size()) + " nodes)";
                return true;
            }
        }
        return false;
    }
    std::vector<uint32_t> new_ids;
    if (doc::bake_object_array(doc_, sel_.object_id, unique_groups, &new_ids)) {
        if (!new_ids.empty()) {
            sel_.object_id = new_ids.back();
            sel_.selected_object_ids = new_ids;
            obj_sel_anchor_id_ = sel_.object_id;
        }
        ensure_valid_selection();
        if (sync_document_to_engine(unique_groups ? "Bake Array (Unique)" : "Bake Array (Instances)", true, false)) {
            last_status_ = "Baked Object array (" + std::to_string(new_ids.size()) + " objects)";
            return true;
        }
    }
    return false;
}

bool StudioApp::cut_tunnel_along_view(float radius_mm) {
    const uint32_t ew = std::max(1u, host_.engine().output_width());
    const uint32_t eh = std::max(1u, host_.engine().output_height());
    const auto cv = camera_.to_camera_view(ew, eh);

    uint32_t target_obj_id = sel_.object_id;
    std::array<double, 3> p_world{camera_.target()[0], camera_.target()[1], camera_.target()[2]};
    if (const auto hit = host_.engine().pick(ew / 2u, eh / 2u); hit.ok() && hit.value().edit != 0u) {
        if (const auto* pm = compiled_doc_.find_pick(hit.value().edit)) {
            target_obj_id = pm->object_id;
        }
        p_world = {hit.value().point.x, hit.value().point.y, hit.value().point.z};
    }

    const auto hierarchy = doc::resolve_object_hierarchy(doc_);
    doc::ObjectNode* obj = doc::find_object(doc_, target_obj_id);
    const auto* rinfo = obj ? doc::find_resolved_object(hierarchy, obj->id) : nullptr;
    if (!obj || obj->is_folder() || !rinfo || rinfo->eff_locked) {
        obj = doc::find_object(doc_, sel_.object_id);
        rinfo = obj ? doc::find_resolved_object(hierarchy, obj->id) : nullptr;
    }
    if (!obj || obj->is_folder() || !rinfo || rinfo->eff_locked) return false;
    auto* grp = doc::find_group_by_cid(doc_, obj->cid);
    if (!grp) return false;

    const doc::TransformTrs obj_wtr = rinfo->world_trs;

    auto norm3d = [](std::array<double, 3> v, std::array<double, 3> fb) {
        const double l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (l < 1e-9) return fb;
        return std::array<double, 3>{v[0] / l, v[1] / l, v[2] / l};
    };
    const auto fwd_w = norm3d({cv.forward[0], cv.forward[1], cv.forward[2]}, {0.0, 0.0, 1.0});
    std::array<double, 3> up_ref{cv.up[0], cv.up[1], cv.up[2]};
    const double ddot = up_ref[0] * fwd_w[0] + up_ref[1] * fwd_w[1] + up_ref[2] * fwd_w[2];
    if (std::abs(ddot) > 0.99) up_ref = {cv.right[0], cv.right[1], cv.right[2]};
    const std::array<double, 3> right_w = norm3d({
        up_ref[1] * fwd_w[2] - up_ref[2] * fwd_w[1],
        up_ref[2] * fwd_w[0] - up_ref[0] * fwd_w[2],
        up_ref[0] * fwd_w[1] - up_ref[1] * fwd_w[0],
    }, {1.0, 0.0, 0.0});
    const std::array<double, 3> up_w{
        fwd_w[1] * right_w[2] - fwd_w[2] * right_w[1],
        fwd_w[2] * right_w[0] - fwd_w[0] * right_w[2],
        fwd_w[0] * right_w[1] - fwd_w[1] * right_w[0],
    };

    // Convert Y-up world frame to document frame (Z-up if doc_.z_up_coords).
    auto to_doc_pt = [&](const std::array<double, 3>& w) -> std::array<double, 3> {
        return doc_.z_up_coords ? std::array<double, 3>{w[0], -w[2], w[1]} : w;
    };
    const auto p_doc = to_doc_pt(p_world);
    const std::array<std::array<double, 3>, 3> R_doc{{to_doc_pt(right_w), to_doc_pt(up_w), to_doc_pt(fwd_w)}};

    // Invert composed world transform of ObjectNode (handles both det=+1 and det=-1).
    const auto& or_ = obj_wtr.r;
    const double r00 = or_[0], r10 = or_[1], r20 = or_[2];
    const double r01 = or_[3], r11 = or_[4], r21 = or_[5];
    const double r02 = or_[6], r12 = or_[7], r22 = or_[8];
    const double c00 = r11 * r22 - r12 * r21;
    const double c01 = r12 * r20 - r10 * r22;
    const double c02 = r10 * r21 - r11 * r20;
    const double det = r00 * c00 + r01 * c01 + r02 * c02;
    if (std::abs(det) < 1e-9) return false;
    const double inv_det = 1.0 / det;
    const double inv[3][3]{
        {c00 * inv_det, (r02 * r21 - r01 * r22) * inv_det, (r01 * r12 - r02 * r11) * inv_det},
        {c01 * inv_det, (r00 * r22 - r02 * r20) * inv_det, (r02 * r10 - r00 * r12) * inv_det},
        {c02 * inv_det, (r01 * r20 - r00 * r21) * inv_det, (r00 * r11 - r01 * r10) * inv_det},
    };

    const double dx = p_doc[0] - double(obj_wtr.t[0]);
    const double dy = p_doc[1] - double(obj_wtr.t[1]);
    const double dz = p_doc[2] - double(obj_wtr.t[2]);
    const double sx = std::max(0.05, double(obj_wtr.s[0]));
    const double sy = std::max(0.05, double(obj_wtr.s[1]));
    const double sz = std::max(0.05, double(obj_wtr.s[2]));

    const float dx_m = scene_focus_max_[0] - scene_focus_min_[0];
    const float dy_m = scene_focus_max_[1] - scene_focus_min_[1];
    const float dz_m = scene_focus_max_[2] - scene_focus_min_[2];
    const float scene_diag = std::sqrt(dx_m * dx_m + dy_m * dy_m + dz_m * dz_m);
    const float tunnel_len = std::clamp(scene_diag * 2.4f, 64.0f, 600.0f);
    const float rad = std::clamp(radius_mm, 0.5f, 128.0f);

    const uint32_t new_id = doc::add_op_to_group(doc_, *grp, "cylinder", "sub");
    auto* op = doc::find_op_recursive(grp->ops, new_id);
    if (!op) return false;
    op->name = "TunnelCut";
    op->transform.t = {
        static_cast<float>((inv[0][0] * dx + inv[0][1] * dy + inv[0][2] * dz) / sx),
        static_cast<float>((inv[1][0] * dx + inv[1][1] * dy + inv[1][2] * dz) / sy),
        static_cast<float>((inv[2][0] * dx + inv[2][1] * dy + inv[2][2] * dz) / sz),
    };
    for (int c = 0; c < 3; ++c) {
        for (int r_i = 0; r_i < 3; ++r_i) {
            op->transform.r[size_t(c) * 3u + size_t(r_i)] = static_cast<float>(
                inv[r_i][0] * R_doc[c][0] + inv[r_i][1] * R_doc[c][1] + inv[r_i][2] * R_doc[c][2]);
        }
    }
    op->transform.s = {
        static_cast<float>(rad / sx),
        static_cast<float>(rad / sy),
        static_cast<float>((0.5 * double(tunnel_len)) / sz),
    };

    sel_.object_id = obj->id;
    sel_.selected_object_ids = {obj->id};
    obj_sel_anchor_id_ = obj->id;
    sel_.op_id = new_id;
    sel_.selected_op_ids = {new_id};
    op_sel_anchor_id_ = new_id;
    sel_.shape_mode = true;
    sel_.mirror_x_side = false;
    sel_.mirror_copy_mask = 0u;
    gizmo_.reset_drag();
    return sync_document_to_engine("View Tunnel Cut", true, false);
}

namespace {
bool compute_isolated_bounds(const doc::SceneDocument& doc,
                             uint32_t obj_id,
                             uint32_t op_id,
                             bool single_op_only,
                             std::array<float, 3>& out_min,
                             std::array<float, 3>& out_max) {
    const auto* obj = doc::find_object(doc, obj_id);
    if (!obj) return false;
    const auto hierarchy = doc::resolve_object_hierarchy(doc);

    doc::SceneDocument iso;
    iso.z_up_coords = doc.z_up_coords;
    iso.has_palette = doc.has_palette;
    iso.palette = doc.palette;
    iso.has_rig = doc.has_rig;
    iso.rig = doc.rig;

    if (obj->is_folder()) {
        iso.groups = doc.groups;
        const auto sub = doc::collect_object_subtree_ids(doc, obj->id);
        for (uint32_t sid : sub) {
            if (sid == obj->id) continue;
            const auto* child = doc::find_object(doc, sid);
            const auto* rinfo = doc::find_resolved_object(hierarchy, sid);
            if (!child || child->is_folder() || !rinfo) continue;
            auto copy = *child;
            copy.parent_id = 0u;
            copy.transform = rinfo->world_trs;
            copy.has_t = copy.has_r = copy.has_s = true;
            copy.visible = rinfo->eff_visible;
            iso.objects.push_back(std::move(copy));
        }
        if (!iso.objects.empty()) {
            bool any_vis = false;
            for (const auto& o : iso.objects) if (o.visible) { any_vis = true; break; }
            if (!any_vis) for (auto& o : iso.objects) o.visible = true;
        }
        if (iso.objects.empty()) return false;
    } else {
        const auto* rinfo = doc::find_resolved_object(hierarchy, obj->id);
        auto obj_copy = *obj;
        obj_copy.parent_id = 0u;
        if (rinfo) obj_copy.transform = rinfo->world_trs;
        obj_copy.has_t = obj_copy.has_r = obj_copy.has_s = true;
        obj_copy.visible = true;
        if (single_op_only && op_id != 0u) {
            if (const auto* grp = doc::find_group_by_cid(doc, obj->cid)) {
                if (const auto* found = doc::find_op_recursive(grp->ops, op_id)) {
                    doc::GroupDef g_iso = *grp;
                    g_iso.ops.clear();
                    doc::CsgOpNode op_copy = *found;
                    if (op_copy.mode == "sub" || op_copy.mode == "intersect" || op_copy.mode == "inset") {
                        op_copy.mode.clear();
                    }
                    g_iso.ops.push_back(std::move(op_copy));
                    iso.groups.push_back(std::move(g_iso));
                }
            }
        } else {
            iso.groups = doc.groups;
        }
        if (iso.groups.empty()) iso.groups = doc.groups;
        iso.objects.push_back(std::move(obj_copy));
    }
    const auto comp = doc::compile_document(iso);
    if (!comp.has_bounds) return false;
    out_min = comp.bounds_min;
    out_max = comp.bounds_max;
    return true;
}

bool compute_selection_world_bounds(const doc::SceneDocument& doc,
                                    const doc::SelectionState& sel,
                                    std::array<float, 3>& out_min,
                                    std::array<float, 3>& out_max) {
    bool has = false;
    auto accum = [&](const std::array<float, 3>& mn, const std::array<float, 3>& mx) {
        if (!has) {
            out_min = mn;
            out_max = mx;
            has = true;
        } else {
            for (int k = 0; k < 3; ++k) {
                out_min[k] = std::min(out_min[k], mn[k]);
                out_max[k] = std::max(out_max[k], mx[k]);
            }
        }
    };
    const auto* primary = doc::find_object(doc, sel.object_id);
    if (sel.shape_mode && primary && !primary->is_folder() &&
        (sel.op_id != 0u || !sel.selected_op_ids.empty())) {
        const auto* grp = doc::find_group_by_cid(doc, primary->cid);
        if (!grp) return false;
        const auto roots = doc::filter_op_selection_roots(
            *grp, !sel.selected_op_ids.empty() ? sel.selected_op_ids : std::vector<uint32_t>{sel.op_id});
        for (uint32_t oid : roots) {
            std::array<float, 3> mn{}, mx{};
            if (compute_isolated_bounds(doc, primary->id, oid, true, mn, mx)) accum(mn, mx);
        }
        return has;
    }
    const auto roots = doc::filter_object_selection_roots(
        doc, !sel.selected_object_ids.empty() ? sel.selected_object_ids : std::vector<uint32_t>{sel.object_id});
    for (uint32_t rid : roots) {
        std::array<float, 3> mn{}, mx{};
        if (compute_isolated_bounds(doc, rid, 0u, false, mn, mx)) accum(mn, mx);
    }
    return has;
}
} // namespace

bool StudioApp::drop_selected_to_floor() {
    doc::SelectionState obj_sel = sel_;
    obj_sel.shape_mode = false;
    obj_sel.op_id = 0u;
    obj_sel.selected_op_ids.clear();

    std::array<float, 3> bmin{}, bmax{};
    if (!compute_selection_world_bounds(doc_, obj_sel, bmin, bmax)) {
        last_status_ = "Drop to Floor: selection has empty bounds";
        return false;
    }

    if (!apply_selection_world_translation(doc_, obj_sel, {0.0f, -bmin[1], 0.0f})) {
        return false;
    }
    if (sync_document_to_engine("Drop to Floor", true, false)) {
        last_status_ = "Dropped selection to floor (Y=0)";
        return true;
    }
    return false;
}

bool StudioApp::place_primitive_at_surface_pixel(const std::string& prim,
                                                 const std::string& mode,
                                                 uint32_t px,
                                                 uint32_t py,
                                                 bool round_box,
                                                 bool cone) {
    const uint32_t ew = host_.engine().output_width();
    const uint32_t eh = host_.engine().output_height();
    if (ew == 0u || eh == 0u) return false;

    std::array<float, 3> hp{0.0f, 0.0f, 0.0f};
    std::array<float, 3> hn{0.0f, 1.0f, 0.0f};
    bool hit_surf = false;
    const auto hit_res = host_.engine().pick_surface_fast(px, py);
    if (hit_res.ok()) {
        hp = {hit_res.value().point.x, hit_res.value().point.y, hit_res.value().point.z};
        const auto& n = hit_res.value().normal;
        const float nl = std::hypot(n.x, std::hypot(n.y, n.z));
        if (nl > 1e-5f) hn = {n.x / nl, n.y / nl, n.z / nl};
        hit_surf = true;
    } else {
        const float mx = last_vp_rect_.w > 0.0f
            ? (last_vp_rect_.x + (static_cast<float>(px) + 0.5f) / static_cast<float>(ew) * last_vp_rect_.w)
            : 0.0f;
        const float my = last_vp_rect_.h > 0.0f
            ? (last_vp_rect_.y + (static_cast<float>(py) + 0.5f) / static_cast<float>(eh) * last_vp_rect_.h)
            : 0.0f;
        const auto cam_v = camera_.to_camera_view(ew, eh);
        const StudioRay ray = screen_ray(cam_v, last_vp_rect_, mx, my);
        if (std::abs(ray.d[1]) > 1e-4f) {
            const float t_g = -ray.o[1] / ray.d[1];
            if (t_g > 0.05f && t_g < 1000.0f) {
                hp = {ray.o[0] + ray.d[0] * t_g, 0.0f, ray.o[2] + ray.d[2] * t_g};
            }
        }
    }

    auto* cur_obj = doc::find_object(doc_, sel_.object_id);
    doc::GroupDef* cur_grp = cur_obj ? doc::find_group_by_cid(doc_, cur_obj->cid) : nullptr;
    uint32_t target_obj_id = sel_.object_id;
    uint32_t target_op_id = 0u;
    doc::CsgOpNode* new_op = nullptr;
    if (cur_grp && sel_.shape_mode) {
        target_op_id = doc::add_op_to_group(doc_, *cur_grp, prim, mode);
        new_op = doc::find_op_recursive(cur_grp->ops, target_op_id);
    } else {
        target_obj_id = doc::add_object_with_primitive(
            doc_, doc::make_unique_numbered_object_name(doc_, doc::default_object_prefix_for_primitive(prim)),
            prim, &target_op_id);
        if (auto* o = doc::find_object(doc_, target_obj_id)) {
            if (auto* g = doc::find_group_by_cid(doc_, o->cid)) {
                new_op = doc::find_op_recursive(g->ops, target_op_id);
                if (new_op && !mode.empty()) new_op->mode = mode;
            }
        }
    }
    if (!new_op) return false;
    if (round_box) {
        new_op->has_round_pct = true;
        new_op->round_pct = 0.35f;
        new_op->name = "RoundBox";
    } else if (cone) {
        new_op->has_cone_pct = true;
        new_op->cone_pct = 0.85f;
        new_op->name = "Cone";
    }
    const bool is_sub = (new_op->mode == "sub" || new_op->mode == "inset");
    sel_.object_id = target_obj_id;
    sel_.selected_object_ids = {target_obj_id};
    obj_sel_anchor_id_ = target_obj_id;
    sel_.op_id = target_op_id;
    sel_.selected_op_ids = {target_op_id};
    op_sel_anchor_id_ = target_op_id;
    sel_.shape_mode = true;
    sel_.mirror_x_side = false;
    sel_.mirror_copy_mask = 0u;
    sel_.curve_point_idx = -1;
    sel_.bpoly_vert_idx = -1;
    sel_.tube_sub_mode = doc::CurveEditSubMode::Whole;
    sel_.loft_station_idx = -1;
    sel_.loft_vert_idx = -1;

    const GizmoFrame frame0 = compute_selection_world_frame(doc_, sel_, GizmoSpace::Local);
    if (frame0.valid) {
        const int up_idx = doc_.z_up_coords ? 2 : 1;
        const std::array<float, 3> cur_up = frame0.axes_world[up_idx];
        const float dot_val = std::clamp(cur_up[0] * hn[0] + cur_up[1] * hn[1] + cur_up[2] * hn[2], -1.0f, 1.0f);
        if (dot_val < 0.99999f) {
            std::array<float, 3> axis{
                cur_up[1] * hn[2] - cur_up[2] * hn[1],
                cur_up[2] * hn[0] - cur_up[0] * hn[2],
                cur_up[0] * hn[1] - cur_up[1] * hn[0],
            };
            float alen = std::hypot(axis[0], std::hypot(axis[1], axis[2]));
            if (alen < 1e-5f) {
                axis = frame0.axes_world[0];
                alen = std::hypot(axis[0], std::hypot(axis[1], axis[2]));
            }
            if (alen > 1e-6f) {
                axis = {axis[0] / alen, axis[1] / alen, axis[2] / alen};
                apply_selection_world_rotation(doc_, sel_, axis, std::acos(dot_val));
            }
        }
    }
    float offset = hit_surf ? (is_sub ? -0.15f * new_op->transform.s[2] : 0.55f * new_op->transform.s[2])
                            : new_op->transform.s[2];
    const GizmoFrame frame1 = compute_selection_world_frame(doc_, sel_, GizmoSpace::Local);
    if (frame1.valid) {
        std::array<float, 3> bmin{}, bmax{};
        if (hit_surf && compute_isolated_bounds(doc_, target_obj_id, target_op_id, true, bmin, bmax)) {
            const float center_proj =
                0.5f * ((bmin[0] + bmax[0]) * hn[0] + (bmin[1] + bmax[1]) * hn[1] + (bmin[2] + bmax[2]) * hn[2]);
            float min_proj = 1e30f;
            float max_proj = -1e30f;
            for (int c = 0; c < 8; ++c) {
                const float x = (c & 1) ? bmax[0] : bmin[0];
                const float y = (c & 2) ? bmax[1] : bmin[1];
                const float z = (c & 4) ? bmax[2] : bmin[2];
                const float pr = x * hn[0] + y * hn[1] + z * hn[2];
                min_proj = std::min(min_proj, pr);
                max_proj = std::max(max_proj, pr);
            }
            const float pivot_proj = frame1.origin_world[0] * hn[0] + frame1.origin_world[1] * hn[1] + frame1.origin_world[2] * hn[2];
            const float half_span = 0.5f * std::max(0.1f, max_proj - min_proj);
            offset = is_sub ? (center_proj - pivot_proj - 0.35f * half_span) : (pivot_proj - min_proj);
            if (!is_sub && !(offset > 0.0f && offset < 4.0f * half_span)) {
                offset = half_span;
            }
        }
        const std::array<float, 3> tgt{
            hp[0] + hn[0] * offset,
            hp[1] + hn[1] * offset,
            hp[2] + hn[2] * offset,
        };
        apply_selection_world_translation(doc_, sel_, {
            tgt[0] - frame1.origin_world[0],
            tgt[1] - frame1.origin_world[1],
            tgt[2] - frame1.origin_world[2],
        });
    }
    gizmo_.reset_drag();
    if (sync_document_to_engine("Drop Primitive " + prim, true, false)) {
        last_status_ = std::string("Placed ") + prim + (hit_surf ? " along surface normal" : " on ground");
        return true;
    }
    return false;
}

bool StudioApp::place_primitive_at_viewport_pos(const std::string& prim,
                                                const std::string& mode,
                                                float mouse_x,
                                                float mouse_y,
                                                bool round_box,
                                                bool cone) {
    uint32_t px = 0u, py = 0u;
    const uint32_t ew = host_.engine().output_width();
    const uint32_t eh = host_.engine().output_height();
    if (!viewport_to_engine_pixel(last_vp_rect_, ew, eh, mouse_x, mouse_y, px, py)) {
        return false;
    }
    return place_primitive_at_surface_pixel(prim, mode, px, py, round_box, cone);
}

bool StudioApp::align_selected(int axis, int align_mode) {
    if (axis < 0 || axis > 2 || (sel_.object_id == 0u && sel_.selected_object_ids.empty())) return false;
    std::array<float, 3> bmin{}, bmax{};
    if (!compute_selection_world_bounds(doc_, sel_, bmin, bmax)) {
        return false;
    }
    float target_center = 0.0f;
    float target_base = 0.0f;
    if (align_ref_mode_ == 1 && align_target_obj_id_ != 0u && align_target_obj_id_ != sel_.object_id) {
        std::array<float, 3> tmin{}, tmax{};
        if (compute_isolated_bounds(doc_, align_target_obj_id_, 0u, false, tmin, tmax)) {
            target_center = 0.5f * (tmin[axis] + tmax[axis]);
            target_base = (axis == 1) ? tmax[axis] : tmin[axis];
        }
    }
    const float cur_val = (align_mode == 0) ? (0.5f * (bmin[axis] + bmax[axis])) : bmin[axis];
    const float tgt_val = (align_mode == 0) ? target_center : target_base;
    std::array<float, 3> delta{0.0f, 0.0f, 0.0f};
    delta[axis] = tgt_val - cur_val;
    if (!apply_selection_world_translation(doc_, sel_, delta)) return false;
    const char* ax_ch[3]{"X", "Y", "Z"};
    if (sync_document_to_engine(std::string(align_mode == 0 ? "Align Center " : "Align Edge ") + ax_ch[axis], true, false)) {
        last_status_ = std::string("Aligned along ") + ax_ch[axis];
        return true;
    }
    return false;
}

bool StudioApp::snap_object_to_floor_or_target() {
    doc::SelectionState obj_sel = sel_;
    obj_sel.shape_mode = false;
    obj_sel.op_id = 0u;
    obj_sel.selected_op_ids.clear();
    std::array<float, 3> smin{}, smax{};
    if (!compute_selection_world_bounds(doc_, obj_sel, smin, smax)) return false;

    const auto roots = doc::filter_object_selection_roots(
        doc_, !obj_sel.selected_object_ids.empty() ? obj_sel.selected_object_ids : std::vector<uint32_t>{obj_sel.object_id});
    std::unordered_set<uint32_t> self_ids;
    for (uint32_t rid : roots) {
        for (uint32_t sid : doc::collect_object_subtree_ids(doc_, rid)) self_ids.insert(sid);
    }

    const auto hierarchy = doc::resolve_object_hierarchy(doc_);
    float support_y = 0.0f;
    for (size_t i = 0; i < doc_.objects.size(); ++i) {
        const auto& other = doc_.objects[i];
        if (other.is_folder() || self_ids.contains(other.id)) continue;
        if (i < hierarchy.size() && !hierarchy[i].eff_visible) continue;
        std::array<float, 3> omin{}, omax{};
        if (!compute_isolated_bounds(doc_, other.id, 0u, false, omin, omax)) continue;
        const bool xz_overlap = (omax[0] >= smin[0] - 0.5f && omin[0] <= smax[0] + 0.5f &&
                                 omax[2] >= smin[2] - 0.5f && omin[2] <= smax[2] + 0.5f);
        if (xz_overlap && omax[1] <= smin[1] + 0.5f && omax[1] > support_y) {
            support_y = omax[1];
        }
    }
    if (!apply_selection_world_translation(doc_, obj_sel, {0.0f, support_y - smin[1], 0.0f})) {
        return false;
    }
    if (sync_document_to_engine("Snap Object", true, false)) {
        last_status_ = "Snapped selection onto support/floor";
        return true;
    }
    return false;
}

bool StudioApp::apply_ref_dimension(int axis, float target_mm) {
    if (axis < 0 || axis > 2 || target_mm <= 0.1f || sel_.object_id == 0u) return false;
    auto* obj = doc::find_object(doc_, sel_.object_id);
    if (!obj) return false;
    const bool single_op = sel_.shape_mode && (sel_.op_id != 0u);
    std::array<float, 3> bmin{}, bmax{};
    if (!compute_isolated_bounds(doc_, sel_.object_id, sel_.op_id, single_op, bmin, bmax)) {
        return false;
    }
    const float cur_dim = std::max(0.05f, bmax[axis] - bmin[axis]);
    const float ratio = std::clamp(target_mm / cur_dim, 0.01f, 100.0f);
    const std::array<float, 3> old_center{
        0.5f * (bmin[0] + bmax[0]),
        0.5f * (bmin[1] + bmax[1]),
        0.5f * (bmin[2] + bmax[2]),
    };

    if (single_op) {
        auto* grp = doc::find_group_by_cid(doc_, obj->cid);
        auto* op = grp ? doc::find_op_recursive(grp->ops, sel_.op_id) : nullptr;
        if (!op) return false;
        const std::array<float, 3> saved_t = op->transform.t;
        doc::bake_scale_op_tree(*op, ratio);
        op->transform.t = saved_t;
    } else {
        obj->has_s = true;
        for (int a = 0; a < 3; ++a) {
            obj->transform.s[a] = std::clamp(obj->transform.s[a] * ratio, 0.05f, 50.0f);
        }
    }
    if (!lock_origin_) {
        std::array<float, 3> nmin{}, nmax{};
        if (compute_isolated_bounds(doc_, sel_.object_id, sel_.op_id, single_op, nmin, nmax)) {
            const std::array<float, 3> new_center{
                0.5f * (nmin[0] + nmax[0]),
                0.5f * (nmin[1] + nmax[1]),
                0.5f * (nmin[2] + nmax[2]),
            };
            apply_selection_world_translation(doc_, sel_, {
                old_center[0] - new_center[0],
                old_center[1] - new_center[1],
                old_center[2] - new_center[2],
            });
        }
    }
    if (sync_document_to_engine("Ref-D Scale", true, false)) {
        last_status_ = "Applied Ref-D dimension";
        return true;
    }
    return false;
}

void StudioApp::set_ruler_active(bool active) noexcept {
    ruler_active_ = active;
    if (!active) {
        ruler_stage_ = 0u;
    } else {
        last_status_ = "3D Ruler active: click 2 points on surface or ground (M to exit)";
    }
}

bool StudioApp::pick_ruler_point_at_pixel(uint32_t px, uint32_t py) {
    const uint32_t ew = host_.engine().output_width();
    const uint32_t eh = host_.engine().output_height();
    std::array<float, 3> pt{0.0f, 0.0f, 0.0f};
    bool ok = false;

    const auto hp = host_.engine().pick_surface_fast(px, py);
    if (hp.ok()) {
        pt = {hp.value().point.x, hp.value().point.y, hp.value().point.z};
        ok = true;
    } else if (ew > 0u && eh > 0u && last_vp_rect_.w > 1.0f && last_vp_rect_.h > 1.0f) {
        const sdf_engine::CameraView cv = camera_.to_camera_view(ew, eh);
        const float mx = last_vp_rect_.x + (static_cast<float>(px) + 0.5f) / static_cast<float>(ew) * last_vp_rect_.w;
        const float my = last_vp_rect_.y + (static_cast<float>(py) + 0.5f) / static_cast<float>(eh) * last_vp_rect_.h;
        const StudioRay ray = screen_ray(cv, last_vp_rect_, mx, my);
        if (std::abs(ray.d[1]) > 1e-5f) {
            const float plane_y = camera_.target()[1];
            const float t = (plane_y - ray.o[1]) / ray.d[1];
            if (t > 0.05f && t < 5000.0f) {
                pt = {ray.o[0] + t * ray.d[0], ray.o[1] + t * ray.d[1], ray.o[2] + t * ray.d[2]};
                ok = true;
            }
        }
    }
    if (!ok) return false;

    if (ruler_stage_ == 0u || ruler_stage_ >= 2u) {
        ruler_p0_ = pt;
        ruler_p1_ = pt;
        ruler_stage_ = 1u;
        last_status_ = "Ruler point A locked — click point B";
    } else {
        ruler_p1_ = pt;
        ruler_stage_ = 2u;
        char buf[96]{};
        std::snprintf(buf, sizeof(buf), "Ruler: %.2f mm", ruler_distance_mm());
        last_status_ = buf;
    }
    return true;
}

bool StudioApp::pick_ruler_point_at_viewport_pos(float mx, float my) {
    uint32_t px = 0u, py = 0u;
    const uint32_t ew = host_.engine().output_width();
    const uint32_t eh = host_.engine().output_height();
    if (!viewport_to_engine_pixel(last_vp_rect_, ew, eh, mx, my, px, py)) {
        return false;
    }
    return pick_ruler_point_at_pixel(px, py);
}

float StudioApp::ruler_distance_mm() const noexcept {
    if (ruler_stage_ < 2u) return 0.0f;
    const float dx = ruler_p1_[0] - ruler_p0_[0];
    const float dy = ruler_p1_[1] - ruler_p0_[1];
    const float dz = ruler_p1_[2] - ruler_p0_[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

std::array<float, 3> StudioApp::ruler_delta_mm() const noexcept {
    if (ruler_stage_ < 2u) return {0.0f, 0.0f, 0.0f};
    return {
        std::abs(ruler_p1_[0] - ruler_p0_[0]),
        std::abs(ruler_p1_[1] - ruler_p0_[1]),
        std::abs(ruler_p1_[2] - ruler_p0_[2]),
    };
}

void StudioApp::snap_camera_to_view_cube(int view_id) {
    constexpr float kPi = 3.14159265358979323846f;
    float yaw = camera_.yaw_rad();
    float pitch = camera_.pitch_rad();
    switch (view_id) {
    case 0: yaw = 0.0f;            pitch = 0.0f;   last_status_ = "View: Front";  break;
    case 1: yaw = kPi;             pitch = 0.0f;   last_status_ = "View: Back";   break;
    case 2: yaw = -0.5f * kPi;     pitch = 0.0f;   last_status_ = "View: Left";   break;
    case 3: yaw =  0.5f * kPi;     pitch = 0.0f;   last_status_ = "View: Right";  break;
    case 4: pitch =  1.535f;                       last_status_ = "View: Top (Gimbal-Safe)";    break;
    case 5: pitch = -1.535f;                       last_status_ = "View: Bottom (Gimbal-Safe)"; break;
    default: yaw = 0.68f;          pitch = 0.42f;  last_status_ = "View: Isometric"; break;
    }
    camera_.set_pose(camera_.target(), yaw, pitch, camera_.distance_mm());
    camera_dirty_ = true;
}

void StudioApp::set_project_browser_open(bool open) noexcept {
    project_browser_open_ = open;
    if (open) {
        request_browser_tab_ = true;
        set_left_tab(LeftPanelTab::Browser);
        refresh_project_browser();
        last_status_ = "Opened Project Browser (.mcsg / .sdfdoc)";
    }
}

void StudioApp::set_profile_editor_open(bool open, int tab_idx) noexcept {
    profile_editor_open_ = open;
    if (tab_idx >= 0) profile_editor_tab_ = std::clamp(tab_idx, 0, 1);
}

void StudioApp::set_profile_grid_snap(bool enabled, float step) noexcept {
    prof_snap_grid_ = enabled;
    if (step > 0.005f) prof_grid_step_ = std::clamp(step, 0.02f, 1.0f);
}

void StudioApp::refresh_project_browser() {
    browser_entries_.clear();
    browser_sel_idx_ = -1;
    std::vector<std::filesystem::path> roots;
    std::error_code ec;
    auto push_root_unique = [&](const std::filesystem::path& p) {
        if (p.empty() || !std::filesystem::exists(p, ec) || !std::filesystem::is_directory(p, ec)) return;
        const std::filesystem::path can = std::filesystem::weakly_canonical(p, ec);
        const std::filesystem::path& key = can.empty() ? p.lexically_normal() : can;
        for (const auto& r : roots) {
            if (r == key) return;
        }
        roots.push_back(key);
    };

    std::vector<std::filesystem::path> bases;
    bases.push_back(std::filesystem::current_path(ec));
#ifdef _WIN32
    {
        wchar_t exe_buf[MAX_PATH]{};
        const DWORD len = GetModuleFileNameW(nullptr, exe_buf, MAX_PATH);
        if (len > 0u && len < MAX_PATH) {
            bases.push_back(std::filesystem::path(exe_buf).parent_path());
        }
    }
#endif
    for (const auto& base : bases) {
        std::filesystem::path cur = base;
        for (int depth = 0; depth < 6 && !cur.empty(); ++depth) {
            push_root_unique(cur / "Protoype/Magical/MagicaCSG-Demo/MagicaCSG-Demo/csg");
            push_root_unique(cur / "engine/bench/results");
            push_root_unique(cur / ".work/tmp");
            if (!cur.has_parent_path() || cur.parent_path() == cur) break;
            cur = cur.parent_path();
        }
    }
    if (!current_doc_path_.empty() && current_doc_path_.has_parent_path()) {
        push_root_unique(current_doc_path_.parent_path());
    }
    auto lower_ext = [](const std::filesystem::path& p) {
        std::string ext = p.extension().string();
        for (char& ch : ext) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        return ext;
    };
    for (const auto& r : roots) {
        if (!std::filesystem::exists(r, ec) || !std::filesystem::is_directory(r, ec)) continue;
        for (std::filesystem::recursive_directory_iterator it(r, std::filesystem::directory_options::skip_permission_denied, ec), end;
             it != end && browser_entries_.size() < 256u; it.increment(ec)) {
            if (it.depth() > 2) {
                it.disable_recursion_pending();
                continue;
            }
            if (!it->is_regular_file(ec)) continue;
            const std::string ext = lower_ext(it->path());
            if (ext != ".mcsg" && ext != ".sdfdoc") continue;
            const std::filesystem::path norm = it->path().lexically_normal();
            bool dup = false;
            for (const auto& existing : browser_entries_) {
                if (existing == norm) { dup = true; break; }
            }
            if (!dup) browser_entries_.push_back(norm);
        }
    }
    std::sort(browser_entries_.begin(), browser_entries_.end(),
              [](const std::filesystem::path& a, const std::filesystem::path& b) {
                  return a.filename().string() < b.filename().string();
              });
}

void StudioApp::draw_project_browser_tab() {
    project_browser_open_ = true;
    if (browser_entries_.empty()) {
        refresh_project_browser();
    }
    ImGui::TextColored(ImVec4(0.47f, 0.75f, 0.63f, 1.0f), "Project Browser (.mcsg / .sdfdoc)");
    if (ImGui::SmallButton("Refresh##pbr")) {
        refresh_project_browser();
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Browse File...##pbr")) {
        if (os_dialogs_disabled_) {
            trigger_path_modal(StudioPathAction::OpenDoc, "Open .sdfdoc / .mcsg", ".work/scene.sdfdoc");
        } else {
            std::filesystem::path p;
            if (open_file_dialog(host_.hwnd(), p, os_dialogs_disabled_, &os_dialog_blocked_count_, &last_status_)) {
                load_document_file(p);
                refresh_project_browser();
            }
        }
    }
    annotate_ui_item("Browse File", "Open .sdfdoc or .mcsg file path", "button");
    char fbuf[128]{};
    std::snprintf(fbuf, sizeof(fbuf), "%s", browser_filter_.c_str());
    if (ImGui::InputText("Filter##pbr", fbuf, sizeof(fbuf))) {
        browser_filter_ = fbuf;
    }

    auto ci_contains = [](const std::string& hay, const std::string& needle) {
        if (needle.empty()) return true;
        auto low = [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); };
        for (size_t i = 0; i + needle.size() <= hay.size(); ++i) {
            bool m = true;
            for (size_t j = 0; j < needle.size(); ++j) {
                if (low(hay[i + j]) != low(needle[j])) { m = false; break; }
            }
            if (m) return true;
        }
        return false;
    };

    const float list_h = std::max(140.0f, ImGui::GetContentRegionAvail().y - 34.0f);
    ImGui::BeginChild("##ProjectBrowserList", ImVec2(0.0f, list_h), true);
    int visible_count = 0;
    for (size_t i = 0; i < browser_entries_.size(); ++i) {
        const std::string fname = browser_entries_[i].filename().string();
        if (!ci_contains(fname, browser_filter_)) continue;
        ++visible_count;
        ImGui::PushID(static_cast<int>(i));
        const bool is_sel = (browser_sel_idx_ == static_cast<int>(i));
        if (ImGui::Selectable(fname.c_str(), is_sel, ImGuiSelectableFlags_AllowDoubleClick)) {
            browser_sel_idx_ = static_cast<int>(i);
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                load_document_file(browser_entries_[i]);
            }
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", browser_entries_[i].string().c_str());
        }
        ImGui::PopID();
    }
    if (visible_count == 0) {
        ImGui::TextDisabled("No matching .mcsg / .sdfdoc files.");
    }
    ImGui::EndChild();

    const bool has_sel = (browser_sel_idx_ >= 0 && static_cast<size_t>(browser_sel_idx_) < browser_entries_.size());
    ImGui::BeginDisabled(!has_sel);
    if (ImGui::Button("Open Selected", ImVec2(-1.0f, 0.0f)) && has_sel) {
        load_document_file(browser_entries_[static_cast<size_t>(browser_sel_idx_)]);
    }
    ImGui::EndDisabled();
}

bool StudioApp::pick_surface_excluding(const StudioRay& ray,
                                         uint32_t exclude_op_id,
                                         std::array<float, 3>& out_hit_world,
                                         std::array<float, 3>& out_normal_world) const noexcept {
    const float dl = std::sqrt(ray.d[0] * ray.d[0] + ray.d[1] * ray.d[1] + ray.d[2] * ray.d[2]);
    if (!(dl > 1e-7f) || compiled_doc_.world_edits.empty()) return false;
    const std::array<float, 3> rd{ray.d[0] / dl, ray.d[1] / dl, ray.d[2] / dl};

    std::vector<sdf_engine::Engine::EditID> excluded;
    if (exclude_op_id != 0u) {
        for (const auto& pm : compiled_doc_.pick_map) {
            if (pm.op_id == exclude_op_id) excluded.push_back(pm.gpu_edit_id);
        }
        std::sort(excluded.begin(), excluded.end());
        excluded.erase(std::unique(excluded.begin(), excluded.end()), excluded.end());
    }

    struct Cand {
        size_t idx = 0;
        float t0 = 0.0f;
        float t1 = 0.0f;
        sdf::Bounds3 b{};
    };
    std::vector<Cand> cands;
    cands.reserve(std::min<size_t>(compiled_doc_.world_edits.size(), 128u));
    float union_t_min = 1e9f;
    float union_t_max = -1e9f;
    bool has_union = false;

    for (size_t i = 0; i < compiled_doc_.world_edits.size(); ++i) {
        if (i < compiled_doc_.gpu_to_edit_id.size() && !excluded.empty()) {
            if (std::binary_search(excluded.begin(), excluded.end(), compiled_doc_.gpu_to_edit_id[i])) {
                continue;
            }
        }
        const auto& e = compiled_doc_.world_edits[i];
        sdf::Bounds3 b{};
        try {
            b = sdf::primitive_bounds(e.type, e.transform, e.params);
        } catch (...) {
            continue;
        }
        const float pad = std::max(0.25f, e.blend_radius_k) + 0.5f;
        for (int a = 0; a < 3; ++a) {
            b.lower[a] -= pad;
            b.upper[a] += pad;
        }
        float tmin = 0.0f;
        float tmax = 1200.0f;
        bool miss = false;
        for (int a = 0; a < 3; ++a) {
            if (std::abs(rd[a]) < 1e-7f) {
                if (ray.o[a] < b.lower[a] || ray.o[a] > b.upper[a]) {
                    miss = true;
                    break;
                }
            } else {
                const float inv_d = 1.0f / rd[a];
                float ta = (b.lower[a] - ray.o[a]) * inv_d;
                float tb = (b.upper[a] - ray.o[a]) * inv_d;
                if (ta > tb) std::swap(ta, tb);
                tmin = std::max(tmin, ta);
                tmax = std::min(tmax, tb);
                if (tmin > tmax) {
                    miss = true;
                    break;
                }
            }
        }
        if (miss || tmax <= 0.01f) continue;
        cands.push_back({i, tmin, tmax, b});
        if (e.op == sdf_engine::Operation::Union) {
            has_union = true;
            union_t_min = std::min(union_t_min, tmin);
            union_t_max = std::max(union_t_max, tmax);
        }
    }
    if (!has_union) return false;

    auto eval_at = [&](const std::array<float, 3>& p) noexcept -> float {
        float d = 1e6f;
        for (const auto& c : cands) {
            const auto& e = compiled_doc_.world_edits[c.idx];
            if (e.op != sdf_engine::Operation::Union && d >= 1e5f) continue;
            if (e.op == sdf_engine::Operation::Difference && d > 1.5f) continue;
            const float di =
                sdf::eval_primitive_world_edit(e.type, sdf::Vec3(p[0], p[1], p[2]), e.transform, e.params, e._pad[2]);
            if (e.op == sdf_engine::Operation::Union) {
                if (e.blend == sdf_engine::BlendMode::Smooth && e.blend_radius_k > 1e-4f) {
                    const float k = e.blend_radius_k;
                    const float h = std::max(k - std::abs(d - di), 0.0f) / k;
                    d = std::min(d, di) - h * h * k * 0.25f;
                } else {
                    d = std::min(d, di);
                }
            } else if (e.op == sdf_engine::Operation::Difference) {
                d = std::max(d, -di);
            } else if (e.op == sdf_engine::Operation::Intersect) {
                d = std::max(d, di);
            }
        }
        return d;
    };

    float t = union_t_min;
    float t_prev = t;
    for (int step = 0; step < 128 && t <= union_t_max; ++step) {
        const std::array<float, 3> p{ray.o[0] + rd[0] * t, ray.o[1] + rd[1] * t, ray.o[2] + rd[2] * t};
        const float d = eval_at(p);
        if (d <= 0.008f) {
            float lo = t_prev;
            float hi = t;
            for (int bi = 0; bi < 5; ++bi) {
                const float mid = 0.5f * (lo + hi);
                const std::array<float, 3> pm{ray.o[0] + rd[0] * mid, ray.o[1] + rd[1] * mid, ray.o[2] + rd[2] * mid};
                if (eval_at(pm) <= 0.0f) hi = mid;
                else lo = mid;
            }
            const float th = 0.5f * (lo + hi);
            out_hit_world = {ray.o[0] + rd[0] * th, ray.o[1] + rd[1] * th, ray.o[2] + rd[2] * th};
            constexpr float kEps = 0.02f;
            const float gx = eval_at({out_hit_world[0] + kEps, out_hit_world[1], out_hit_world[2]}) -
                             eval_at({out_hit_world[0] - kEps, out_hit_world[1], out_hit_world[2]});
            const float gy = eval_at({out_hit_world[0], out_hit_world[1] + kEps, out_hit_world[2]}) -
                             eval_at({out_hit_world[0], out_hit_world[1] - kEps, out_hit_world[2]});
            const float gz = eval_at({out_hit_world[0], out_hit_world[1], out_hit_world[2] + kEps}) -
                             eval_at({out_hit_world[0], out_hit_world[1], out_hit_world[2] - kEps});
            const float gl = std::sqrt(gx * gx + gy * gy + gz * gz);
            if (gl > 1e-6f) {
                out_normal_world = {gx / gl, gy / gl, gz / gl};
            } else {
                out_normal_world = {-rd[0], -rd[1], -rd[2]};
            }
            return true;
        }
        t_prev = t;
        float adv = std::max(0.05f, std::min(d * 0.85f, 4.0f));
        bool in_any = false;
        float next_t0 = union_t_max + 1.0f;
        for (const auto& c : cands) {
            if (compiled_doc_.world_edits[c.idx].op != sdf_engine::Operation::Union) continue;
            if (t >= c.t0 - 0.1f && t <= c.t1 + 0.1f) {
                in_any = true;
                break;
            }
            if (c.t0 > t) next_t0 = std::min(next_t0, c.t0);
        }
        if (!in_any) {
            if (next_t0 > union_t_max) break;
            adv = std::max(adv, next_t0 - t);
        }
        t += adv;
    }
    return false;
}

bool StudioApp::snap_selected_to_surface_at_pixel(uint32_t px, uint32_t py, bool record_history) {
    auto* obj = doc::find_object(doc_, sel_.object_id);
    if (!obj) return false;

    std::vector<sdf_engine::EditID> excluded;
    excluded.reserve(compiled_doc_.pick_map.size());
    const bool filter_single_op = sel_.shape_mode && (sel_.op_id != 0u);
    std::unordered_set<uint32_t> excl_obj_ids;
    if (filter_single_op) {
        excl_obj_ids.insert(sel_.object_id);
    } else {
        const auto roots = doc::filter_object_selection_roots(
            doc_, !sel_.selected_object_ids.empty() ? sel_.selected_object_ids : std::vector<uint32_t>{sel_.object_id});
        for (uint32_t rid : roots) {
            for (uint32_t sid : doc::collect_object_subtree_ids(doc_, rid)) excl_obj_ids.insert(sid);
        }
    }
    for (const auto& pm : compiled_doc_.pick_map) {
        if (!excl_obj_ids.contains(pm.object_id)) continue;
        if (!filter_single_op || pm.op_id == sel_.op_id) {
            excluded.push_back(pm.gpu_edit_id);
        }
    }

    const auto hit_res = host_.engine().pick_surface_excluding(px, py, excluded);
    if (!hit_res.ok()) {
        return false;
    }
    const auto& hit = hit_res.value();

    const GizmoFrame frame0 = compute_selection_world_frame(doc_, sel_, GizmoSpace::Local);
    if (!frame0.valid) return false;

    const std::array<float, 3> hn{hit.normal.x, hit.normal.y, hit.normal.z};
    const int up_idx = doc_.z_up_coords ? 2 : 1;
    const std::array<float, 3> cur_up = frame0.axes_world[up_idx];
    const float dot_val = std::clamp(cur_up[0] * hn[0] + cur_up[1] * hn[1] + cur_up[2] * hn[2], -1.0f, 1.0f);
    if (dot_val < 0.99999f) {
        std::array<float, 3> axis{
            cur_up[1] * hn[2] - cur_up[2] * hn[1],
            cur_up[2] * hn[0] - cur_up[0] * hn[2],
            cur_up[0] * hn[1] - cur_up[1] * hn[0],
        };
        float alen = std::hypot(axis[0], std::hypot(axis[1], axis[2]));
        if (alen < 1e-5f) {
            axis = frame0.axes_world[0];
            alen = std::hypot(axis[0], std::hypot(axis[1], axis[2]));
        }
        if (alen > 1e-6f) {
            axis = {axis[0] / alen, axis[1] / alen, axis[2] / alen};
            const float angle = std::acos(dot_val);
            apply_selection_world_rotation(doc_, sel_, axis, angle);
        }
    }

    const GizmoFrame frame1 = compute_selection_world_frame(doc_, sel_, GizmoSpace::Local);
    if (!frame1.valid) return false;

    const std::array<float, 3> target_pos{
        hit.point.x - hn[0] * snap_embed_mm_,
        hit.point.y - hn[1] * snap_embed_mm_,
        hit.point.z - hn[2] * snap_embed_mm_,
    };
    const std::array<float, 3> delta{
        target_pos[0] - frame1.origin_world[0],
        target_pos[1] - frame1.origin_world[1],
        target_pos[2] - frame1.origin_world[2],
    };
    apply_selection_world_translation(doc_, sel_, delta);
    if (sync_document_to_engine(record_history ? "Surface Snap" : "", record_history, false)) {
        last_status_ = "Snapped to surface";
        return true;
    }
    return false;
}

bool StudioApp::snap_selected_to_surface_at_viewport_pos(float mouse_x, float mouse_y, bool record_history) {
    uint32_t px = 0u, py = 0u;
    const uint32_t ew = host_.engine().output_width();
    const uint32_t eh = host_.engine().output_height();
    if (!viewport_to_engine_pixel(last_vp_rect_, ew, eh, mouse_x, mouse_y, px, py)) {
        return false;
    }
    return snap_selected_to_surface_at_pixel(px, py, record_history);
}

bool StudioApp::begin_alt_orbit_at_pixel(uint32_t px, uint32_t py) {
    const auto hit_res = host_.engine().pick_surface_fast(px, py);
    if (hit_res.ok()) {
        const auto& pt = hit_res.value().point;
        alt_orbit_pivot_ = {pt.x, pt.y, pt.z};
        alt_orbit_active_ = true;
        return true;
    }
    alt_orbit_active_ = false;
    return false;
}

bool StudioApp::set_object_res(uint32_t object_id, uint32_t new_res, bool record_history) {
    auto* obj = doc::find_object(doc_, object_id);
    if (!obj) return false;
    const uint32_t clamped = std::clamp(new_res, 16u, 128u);
    if (obj->res == clamped) return false;
    obj->res = clamped;
    camera_dirty_ = true;
    if (record_history) {
        history_.commit("Object Res", doc_, sel_);
    }
    last_status_ = "Object res=" + std::to_string(clamped) +
                   " (LOD scale " + std::to_string(effective_lod_scale()).substr(0, 4) + ")";
    return true;
}

bool StudioApp::undo() {
    doc::SceneDocument prev = doc_;
    doc::SelectionState prev_sel = sel_;
    if (!history_.undo(doc_, sel_)) {
        return false;
    }
    if (!sync_document_to_engine("", false, false)) {
        doc_ = std::move(prev);
        sel_ = prev_sel;
        return false;
    }
    gizmo_.reset_drag();
    last_status_ = "Undo";
    return true;
}

bool StudioApp::redo() {
    doc::SceneDocument prev = doc_;
    doc::SelectionState prev_sel = sel_;
    if (!history_.redo(doc_, sel_)) {
        return false;
    }
    if (!sync_document_to_engine("", false, false)) {
        doc_ = std::move(prev);
        sel_ = prev_sel;
        return false;
    }
    gizmo_.reset_drag();
    last_status_ = "Redo";
    return true;
}

void StudioApp::set_panel_widths(float left_w, float right_w) noexcept {
    left_panel_w_ = std::clamp(left_w, 120.0f, 640.0f);
    right_panel_w_ = std::clamp(right_w, 120.0f, 640.0f);
}

void StudioApp::set_debug_view(sdf_engine::DebugView view) noexcept {
    if (view == sdf_engine::DebugView::Clay || view == sdf_engine::DebugView::Shaded) {
        last_model_view_ = view;
    }
    if (view == sdf_engine::DebugView::PathRender) {
        workspace_ = StudioWorkspace::Render;
    } else if (workspace_ == StudioWorkspace::Render) {
        workspace_ = pen_machine_.config().enabled ? StudioWorkspace::Sculpt : StudioWorkspace::Model;
    }
    if (debug_view_ != view) {
        debug_view_ = view;
        host_.engine().set_debug_view(view);
        if (view == sdf_engine::DebugView::PathRender) {
            host_.engine().set_render_env(render_env_);
            render_env_dirty_ = false;
            oidn_last_attempted_spp_ = 0u;
        } else {
            pick_focus_armed_ = false;
        }
        camera_dirty_ = true;
    }
}

void StudioApp::set_workspace(StudioWorkspace ws) noexcept {
    workspace_ = ws;
    force_creature_header_open_ = (ws == StudioWorkspace::Rig);
    if (ws != StudioWorkspace::Sculpt && pen_machine_.is_capturing()) {
        const auto fin = pen_machine_.force_end(host_.engine(), doc_, history_, sel_);
        if (fin.committed) sync_document_to_engine("", false, false);
        mouse_sculpt_active_ = false;
    }
    if (ws == StudioWorkspace::Model) {
        pen_machine_.config().enabled = false;
        if (debug_view_ == sdf_engine::DebugView::PathRender) set_debug_view(last_model_view_);
        set_left_tab(LeftPanelTab::Scene);
        right_model_tab_ = RightModelTab::Shape;
        last_status_ = "Workspace: Model (F1)";
    } else if (ws == StudioWorkspace::Sculpt) {
        pen_machine_.config().enabled = true;
        if (debug_view_ == sdf_engine::DebugView::PathRender) set_debug_view(last_model_view_);
        set_left_tab(LeftPanelTab::Sculpt);
        right_model_tab_ = RightModelTab::Shape;
        last_status_ = "Workspace: Sculpt Pen ON (F2)";
    } else if (ws == StudioWorkspace::Rig) {
        pen_machine_.config().enabled = false;
        if (debug_view_ == sdf_engine::DebugView::PathRender) set_debug_view(last_model_view_);
        set_left_tab(LeftPanelTab::Rig);
        right_model_tab_ = RightModelTab::Transform;
        last_status_ = "Workspace: Creature & Rig (F3)";
    } else {
        pen_machine_.config().enabled = false;
        set_debug_view(sdf_engine::DebugView::PathRender);
        last_status_ = "Workspace: Render Studio (F4)";
    }
}

void StudioApp::set_render_env(const sdf_engine::RenderEnvDesc& env) {
    render_env_ = env;
    render_env_dirty_ = false;
    oidn_last_attempted_spp_ = 0u;
    host_.engine().set_render_env(render_env_);
    camera_dirty_ = true;
}

bool StudioApp::load_ibl_preset(int preset_idx, const std::filesystem::path& custom_path, std::string* out_error) {
    ibl_preset_idx_ = std::clamp(preset_idx, 0, 3);
    if (ibl_preset_idx_ == 0) {
        render_env_.env_mode = 0u;
        set_render_env(render_env_);
        last_status_ = "Sky + Sun environment enabled";
        return true;
    }
    const std::filesystem::path p = (ibl_preset_idx_ == 3) ? custom_path : find_ibl_preset_path(ibl_preset_idx_);
    if (p.empty() || !std::filesystem::exists(p)) {
        const std::string msg = "IBL HDR file not found";
        if (out_error) *out_error = msg;
        last_status_ = msg;
        return false;
    }
    std::string err;
    if (!host_.engine().load_ibl_hdr(p, &err)) {
        if (out_error) *out_error = err;
        last_status_ = "IBL load error: " + err;
        return false;
    }
    custom_ibl_path_ = p.filename().string();
    render_env_.env_mode = 1u;
    set_render_env(render_env_);
    last_status_ = "Loaded HDRI: " + custom_ibl_path_;
    return true;
}

bool StudioApp::save_render_png(const std::filesystem::path& path, std::string* out_error) {
    const uint32_t w = host_.engine().output_width();
    const uint32_t h = host_.engine().output_height();
    if (w == 0u || h == 0u) {
        if (out_error) *out_error = "No rendered image available";
        return false;
    }
    if (debug_view_ == sdf_engine::DebugView::PathRender &&
        render_env_.use_oidn != 0u &&
        !host_.engine().stats().oidn_applied &&
        host_.engine().path_sample_count() >= 1u &&
        host_.engine().oidn_available()) {
        std::string oerr;
        host_.engine().run_oidn_denoise(&oerr);
        oidn_last_attempted_spp_ = host_.engine().path_sample_count();
    }
    std::vector<uint8_t> rgba;
    host_.engine().readback_frame(&rgba);
    const bool ok = write_rgba_png_file(path, w, h, rgba, out_error);
    if (ok) {
        last_status_ = "Saved render PNG: " + path.filename().string();
    }
    return ok;
}

void StudioApp::reset_render_accumulation() {
    oidn_last_attempted_spp_ = 0u;
    host_.engine().reset_path_accumulation();
    camera_dirty_ = true;
}

void StudioApp::set_res_drives_lod(bool enabled) noexcept {
    if (res_drives_lod_ != enabled) {
        res_drives_lod_ = enabled;
        camera_dirty_ = true;
    }
}

void StudioApp::set_ssao_enabled(bool enabled) noexcept {
    if (enable_ssao_ != enabled) {
        enable_ssao_ = enabled;
        camera_dirty_ = true;
    }
}

void StudioApp::set_hq_shadows_enabled(bool enabled) noexcept {
    if (enable_hq_shadows_ != enabled) {
        enable_hq_shadows_ = enabled;
        camera_dirty_ = true;
    }
}

input::PenFinishResult StudioApp::process_pen_events(std::span<const input::PenPointerEvent> events,
                                                     bool ui_blocking) {
    std::string err;
    const auto res = pen_machine_.process_events(
        events, host_.engine(), camera_, last_vp_rect_, doc_, history_, sel_, ui_blocking, &err);
    if (pen_machine_.config().paint_only && !events.empty()) {
        camera_dirty_ = true;
    }
    if (res.committed) {
        sync_document_to_engine("", false, false, &err);
        last_status_ = pen_machine_.config().paint_only
            ? "Paint stroke committed"
            : ("Stroke committed (" + std::to_string(res.engine_segments) + " segs)");
    } else if (res.missed_surface) {
        last_status_ = res.was_paint_only
            ? "Paint stroke ignored: aim at SDF surface"
            : "Sculpt click ignored: aim at SDF surface (or enable Allow Air)";
    } else if (!err.empty()) {
        last_status_ = err;
    }
    return res;
}

float StudioApp::effective_lod_scale() const noexcept {
    float scale = camera_.lod_scale();
    if (res_drives_lod_) {
        if (const auto* obj = doc::find_object(doc_, sel_.object_id)) {
            const float factor = std::clamp(static_cast<float>(obj->res) / 56.0f, 0.45f, 2.25f);
            scale = std::clamp(scale * factor, 0.25f, 4.0f);
        }
    }
    if (gizmo_.is_dragging()) {
        scale = std::clamp(scale * 2.25f, 0.5f, 6.0f);
    }
    return scale;
}

void StudioApp::handle_viewport_fly(bool viewport_hovered) {
    const ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup)) return;
    const bool fly_active = (viewport_hovered && ImGui::IsMouseDown(ImGuiMouseButton_Right)) || freecam_enabled_;
    if (fly_active) {
        float fwd = 0.0f, right = 0.0f, up = 0.0f;
        if (ImGui::IsKeyDown(ImGuiKey_W)) fwd += 1.0f;
        if (ImGui::IsKeyDown(ImGuiKey_S)) fwd -= 1.0f;
        if (ImGui::IsKeyDown(ImGuiKey_D)) right += 1.0f;
        if (ImGui::IsKeyDown(ImGuiKey_A)) right -= 1.0f;
        if (ImGui::IsKeyDown(ImGuiKey_E)) up += 1.0f;
        if (ImGui::IsKeyDown(ImGuiKey_Q)) up -= 1.0f;
        if (fwd != 0.0f || right != 0.0f || up != 0.0f) {
            camera_.fly(fwd, right, up, std::max(0.001f, host_.last_delta_time_sec()), io.KeyShift);
            camera_dirty_ = true;
        }
    }
}

void StudioApp::handle_global_shortcuts(bool viewport_hovered) {
    const ImGuiIO& io = ImGui::GetIO();
    const ImGuiContext* im_ctx = ImGui::GetCurrentContext();
    const bool want_text = io.WantTextInput || (im_ctx && im_ctx->WantTextInputNextFrame > 0);
    if (want_text || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup)) return;
    if (pen_machine_.is_capturing() || mouse_sculpt_active_) return;

    const bool pure_ctrl = io.KeyCtrl && !io.KeyAlt && !io.KeySuper;

    if (pure_ctrl && ImGui::IsKeyPressed(ImGuiKey_Z, false)) {
        if (io.KeyShift) redo();
        else undo();
        return;
    }
    if (pure_ctrl && ImGui::IsKeyPressed(ImGuiKey_Y, false)) {
        redo();
        return;
    }
    if (pure_ctrl && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_C, false)) {
        copy_selected();
        return;
    }
    if (pure_ctrl && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_X, false)) {
        cut_selected();
        return;
    }
    if (pure_ctrl && ImGui::IsKeyPressed(ImGuiKey_V, false)) {
        paste_clipboard(/*as_instance=*/io.KeyShift, /*preserve_local=*/false);
        return;
    }
    if (pure_ctrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) {
        duplicate_selected();
        return;
    }
    if (pure_ctrl && ImGui::IsKeyPressed(ImGuiKey_G, false)) {
        if (io.KeyShift) {
            if (is_shape_target()) ungroup_selected_stack_group();
            else ungroup_selected_folder();
        } else {
            if (is_shape_target()) group_selected_ops_in_stack("", 0.0f);
            else create_folder_from_selection(false);
        }
        return;
    }
    if (pure_ctrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) {
        if (!current_doc_path_.empty()) {
            const bool is_sdf = (current_doc_path_.extension() != ".mcsg");
            save_document_file(current_doc_path_, is_sdf);
        } else if (os_dialogs_disabled_) {
            trigger_path_modal(StudioPathAction::SaveDocSdf, "Save .sdfdoc", ".work/untitled.sdfdoc");
        } else {
            std::filesystem::path p;
            if (save_file_dialog(host_.hwnd(), true, p, os_dialogs_disabled_, &os_dialog_blocked_count_, &last_status_)) {
                save_document_file(p, true);
            }
        }
        return;
    }
    if (pure_ctrl && ImGui::IsKeyPressed(ImGuiKey_O, false)) {
        set_project_browser_open(true);
        return;
    }
    if (pure_ctrl && ImGui::IsKeyPressed(ImGuiKey_K, false)) {
        set_kitbash_library_open(!kitbash_open_);
        return;
    }
    if (pure_ctrl && ImGui::IsKeyPressed(ImGuiKey_B, false)) {
        set_debug_view(sdf_engine::DebugView::Clay);
        return;
    }
    if (pure_ctrl && ImGui::IsKeyPressed(ImGuiKey_M, false)) {
        set_debug_view(sdf_engine::DebugView::Shaded);
        return;
    }
    if ((pure_ctrl && ImGui::IsKeyPressed(ImGuiKey_R, false)) ||
        (!io.KeyCtrl && !io.KeyAlt && !io.KeySuper && ImGui::IsKeyPressed(ImGuiKey_F9, false))) {
        set_debug_view(debug_view_ == sdf_engine::DebugView::PathRender ? last_model_view_ : sdf_engine::DebugView::PathRender);
        return;
    }
    if (pure_ctrl && ImGui::IsKeyPressed(ImGuiKey_U, false)) {
        set_debug_view(sdf_engine::DebugView::Normals);
        return;
    }
    if (pure_ctrl && ImGui::IsKeyPressed(ImGuiKey_W, false)) {
        set_debug_view(sdf_engine::DebugView::Bricks);
        return;
    }

    if (!io.KeyCtrl && !io.KeyAlt && !io.KeySuper) {
        if (ImGui::IsKeyPressed(ImGuiKey_F1, false)) { set_workspace(StudioWorkspace::Model); return; }
        if (ImGui::IsKeyPressed(ImGuiKey_F2, false)) {
            if (focus_scope_ == FocusScope::Objects && sel_.object_id != 0u && left_tab_ == LeftPanelTab::Scene) {
                if (const auto* o = doc::find_object(doc_, sel_.object_id)) {
                    renaming_obj_id_ = o->id;
                    renaming_obj_focus_pending_ = true;
                    std::snprintf(rename_obj_buf_, sizeof(rename_obj_buf_), "%s", o->name.c_str());
                }
            } else {
                set_workspace(StudioWorkspace::Sculpt);
            }
            return;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_F3, false)) { set_workspace(StudioWorkspace::Rig); return; }
        if (ImGui::IsKeyPressed(ImGuiKey_F4, false)) { set_workspace(StudioWorkspace::Render); return; }
    }

    if (!io.KeyCtrl && !io.KeyAlt && !io.KeySuper && ImGui::IsKeyPressed(ImGuiKey_Tab, false)) {
        toggle_shape_mode();
    }

    if (!io.KeyCtrl && !io.KeyAlt && !io.KeySuper && !ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
        const bool fly_keys_busy = freecam_enabled_;
        if (!fly_keys_busy) {
            if (ImGui::IsKeyPressed(ImGuiKey_Q, false)) gizmo_.set_tool(GizmoTool::Composite);
            if (ImGui::IsKeyPressed(ImGuiKey_W, false)) gizmo_.set_tool(GizmoTool::Translate);
            if (ImGui::IsKeyPressed(ImGuiKey_E, false)) gizmo_.set_tool(GizmoTool::Rotate);
            if (ImGui::IsKeyPressed(ImGuiKey_R, false)) gizmo_.set_tool(GizmoTool::Scale);
        }
        if (ImGui::IsKeyPressed(ImGuiKey_G, false)) gizmo_.set_space(GizmoSpace::World);
        if (ImGui::IsKeyPressed(ImGuiKey_X, false)) gizmo_.toggle_space();
        if (ImGui::IsKeyPressed(ImGuiKey_H, false)) gizmo_.set_space(GizmoSpace::Screen);
        if (ImGui::IsKeyPressed(ImGuiKey_N, false)) snap_selected_rotation_to_nearest_90();
        if (ImGui::IsKeyPressed(ImGuiKey_LeftBracket, true)) {
            auto& pc = pen_machine_.config();
            pc.max_radius_mm = std::clamp(pc.max_radius_mm * 0.85f, 0.25f, 24.0f);
            pc.min_radius_mm = std::min(pc.min_radius_mm, pc.max_radius_mm);
            char mbuf[64];
            std::snprintf(mbuf, sizeof(mbuf), "Brush Radius: %.2f mm ([ / ])", pc.max_radius_mm);
            last_status_ = mbuf;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_RightBracket, true)) {
            auto& pc = pen_machine_.config();
            pc.max_radius_mm = std::clamp(pc.max_radius_mm / 0.85f, 0.25f, 24.0f);
            char mbuf[64];
            std::snprintf(mbuf, sizeof(mbuf), "Brush Radius: %.2f mm ([ / ])", pc.max_radius_mm);
            last_status_ = mbuf;
        }

        if (sel_.shape_mode && sel_.op_id != 0) {
            const char* req_mode = nullptr;
            if (ImGui::IsKeyPressed(ImGuiKey_1)) req_mode = "";
            else if (ImGui::IsKeyPressed(ImGuiKey_2)) req_mode = "sub";
            else if (ImGui::IsKeyPressed(ImGuiKey_3)) req_mode = "intersect";
            else if (ImGui::IsKeyPressed(ImGuiKey_4)) req_mode = "inset";
            else if (ImGui::IsKeyPressed(ImGuiKey_5)) req_mode = "rep";
            if (req_mode != nullptr) {
                if (auto* obj = doc::find_object(doc_, sel_.object_id)) {
                    if (auto* grp = doc::find_group_by_cid(doc_, obj->cid)) {
                        if (auto* op = doc::find_op_recursive(grp->ops, sel_.op_id)) {
                            if (op->mode != req_mode) {
                                op->mode = req_mode;
                                sync_document_to_engine("CSG Mode", true, false);
                            }
                        }
                    }
                }
            }
        }

        if (ImGui::IsKeyPressed(ImGuiKey_9)) {
            micro_rotate_selected(0, io.KeyShift ? -5.0f : -15.0f, "Quick Rot X-");
        }
        if (ImGui::IsKeyPressed(ImGuiKey_0)) {
            micro_rotate_selected(0, io.KeyShift ? 5.0f : 15.0f, "Quick Rot X+");
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Minus)) {
            micro_rotate_selected(2, io.KeyShift ? -5.0f : -15.0f, "Quick Rot Z-");
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Equal)) {
            micro_rotate_selected(2, io.KeyShift ? 5.0f : 15.0f, "Quick Rot Z+");
        }

        // Directional nudge along document Z-up axes
        if (sel_.object_id != 0 || !sel_.selected_object_ids.empty()) {
            const float step = io.KeyShift ? 0.25f : 1.0f;
            std::array<float, 3> d_doc{0.0f, 0.0f, 0.0f};
            if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, true)) d_doc[0] -= step;
            if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, true)) d_doc[0] += step;
            if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, true)) d_doc[1] -= step;
            if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, true)) d_doc[1] += step;
            if (ImGui::IsKeyPressed(ImGuiKey_PageDown, true)) d_doc[2] -= step;
            if (ImGui::IsKeyPressed(ImGuiKey_PageUp, true)) d_doc[2] += step;
            if (d_doc[0] != 0.0f || d_doc[1] != 0.0f || d_doc[2] != 0.0f) {
                const std::array<float, 3> d_world = doc_.z_up_coords
                    ? std::array<float, 3>{d_doc[0], d_doc[2], -d_doc[1]}
                    : d_doc;
                history_.begin_drag("Nudge Move", doc_, sel_);
                if (apply_selection_world_translation(doc_, sel_, d_world)) {
                    sync_document_to_engine("", false, false);
                    history_.commit_drag(doc_, sel_);
                }
            }
        }
    }

    if (ImGui::IsKeyPressed(ImGuiKey_B) && !io.KeyCtrl) {
        pen_machine_.config().enabled = !pen_machine_.config().enabled;
        if (!pen_machine_.config().enabled && pen_machine_.is_capturing()) {
            const auto fin = pen_machine_.force_end(host_.engine(), doc_, history_, sel_);
            if (fin.committed) sync_document_to_engine("", false, false);
            mouse_sculpt_active_ = false;
        }
        last_status_ = pen_machine_.config().enabled ? "Sculpt Pen ON" : "Sculpt Pen OFF";
    }
    if (!io.KeyCtrl && !io.KeyAlt && !io.KeySuper && !ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
        if (ImGui::IsKeyPressed(ImGuiKey_Z, false)) {
            overlay_cfg_.show_wireframe = !overlay_cfg_.show_wireframe;
            last_status_ = overlay_cfg_.show_wireframe ? "Overlay: Wireframe ON (Z)" : "Overlay: Wireframe OFF";
        }
        if (ImGui::IsKeyPressed(ImGuiKey_M, false)) {
            set_ruler_active(!ruler_active_);
        }
        if (ruler_active_ && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            set_ruler_active(false);
        } else if (sel_.shape_mode && !gizmo_.is_dragging() &&
                   (sel_.curve_point_idx >= 0 || sel_.bpoly_vert_idx >= 0 ||
                    sel_.loft_station_idx >= 0 || sel_.loft_vert_idx >= 0 ||
                    sel_.tube_sub_mode != doc::CurveEditSubMode::Whole) &&
                   ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            if (sel_.loft_vert_idx >= 0) {
                sel_.loft_vert_idx = -1;
                loft_vert_dragging_ = false;
                loft_vert_press_armed_ = false;
                last_status_ = "Station Ring selected";
            } else {
                sel_.curve_point_idx = -1;
                sel_.bpoly_vert_idx = -1;
                sel_.loft_station_idx = -1;
                sel_.loft_vert_idx = -1;
                sel_.tube_sub_mode = doc::CurveEditSubMode::Whole;
                curve_pt_free_dragging_ = false;
                curve_pt_press_armed_ = false;
                curve_pt_snap_dragging_ = false;
                bpoly_vert_dragging_ = false;
                bpoly_fillet_dragging_ = false;
                bpoly_vert_press_armed_ = false;
                bpoly_fillet_press_armed_ = false;
                loft_vert_dragging_ = false;
                loft_vert_press_armed_ = false;
                last_status_ = "Returned to Whole Op gizmo";
            }
            return;
        }
    }

    if (viewport_hovered || focus_scope_ == FocusScope::Viewport) {
        if (ImGui::IsKeyPressed(ImGuiKey_F) || (!sel_.shape_mode && ImGui::IsKeyPressed(ImGuiKey_5))) {
            const GizmoFrame gf = compute_selection_world_frame(doc_, sel_, GizmoSpace::World);
            if (gf.valid && io.KeyShift) {
                camera_.focus_bounds(
                    {gf.origin_world[0] - 25.0f, gf.origin_world[1] - 25.0f, gf.origin_world[2] - 25.0f},
                    {gf.origin_world[0] + 25.0f, gf.origin_world[1] + 25.0f, gf.origin_world[2] + 25.0f});
            } else {
                camera_.focus_bounds(scene_focus_min_, scene_focus_max_);
            }
            camera_dirty_ = true;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_O) || ImGui::IsKeyPressed(ImGuiKey_Keypad5)) {
            camera_.toggle_ortho();
            camera_dirty_ = true;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Keypad1)) {
            snap_camera_to_view_cube(io.KeyCtrl ? 1 : 0);
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Keypad3)) {
            snap_camera_to_view_cube(io.KeyCtrl ? 2 : 3);
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Keypad7)) {
            snap_camera_to_view_cube(io.KeyCtrl ? 5 : 4);
        }
    }
    if ((viewport_hovered || focus_scope_ == FocusScope::Objects || focus_scope_ == FocusScope::Stack) &&
        !io.KeyCtrl && !io.KeyAlt && !io.KeySuper) {
        const bool del_pressed = ImGui::IsKeyPressed(ImGuiKey_Delete, false);
        const bool bs_pressed = ImGui::IsKeyPressed(ImGuiKey_Backspace, false);
        if ((del_pressed || bs_pressed) &&
            sel_.shape_mode && sel_.object_id != 0u && sel_.op_id != 0u &&
            (sel_.curve_point_idx >= 0 || sel_.bpoly_vert_idx >= 0 || sel_.loft_station_idx >= 0)) {
            if (auto* obj = doc::find_object(doc_, sel_.object_id)) {
                if (auto* grp = doc::find_group_by_cid(doc_, obj->cid)) {
                    if (auto* op = doc::find_op_recursive(grp->ops, sel_.op_id)) {
                        if (doc::is_curve_op_type(op->type) && op->tube_struct_mode == doc::TubeStructMode::Loft &&
                            sel_.loft_station_idx >= 0 &&
                            static_cast<size_t>(sel_.loft_station_idx) < op->tube_loft_stations.size()) {
                            auto& st = op->tube_loft_stations[static_cast<size_t>(sel_.loft_station_idx)];
                            if (sel_.loft_vert_idx >= 0) {
                                if (st.verts.size() > 3u && static_cast<size_t>(sel_.loft_vert_idx) < st.verts.size()) {
                                    st.verts.erase(st.verts.begin() + sel_.loft_vert_idx);
                                    sel_.loft_vert_idx = std::clamp(
                                        sel_.loft_vert_idx, 0, static_cast<int32_t>(st.verts.size()) - 1);
                                    sync_document_to_engine("Delete Loft Vertex", true, false);
                                } else {
                                    last_status_ = "Loft station needs at least 3 vertices";
                                }
                            } else {
                                if (op->tube_loft_stations.size() > 2u) {
                                    op->tube_loft_stations.erase(op->tube_loft_stations.begin() + sel_.loft_station_idx);
                                    sel_.loft_station_idx = std::clamp(
                                        sel_.loft_station_idx, 0, static_cast<int32_t>(op->tube_loft_stations.size()) - 1);
                                    sync_document_to_engine("Delete Loft Section", true, false);
                                } else {
                                    last_status_ = "Loft needs at least 2 stations";
                                }
                            }
                            return;
                        }
                        if (doc::is_curve_op_type(op->type) && sel_.curve_point_idx >= 0) {
                            if (op->curve_points.size() > 2u &&
                                static_cast<size_t>(sel_.curve_point_idx) < op->curve_points.size()) {
                                op->curve_points.erase(op->curve_points.begin() + sel_.curve_point_idx);
                                sel_.curve_point_idx = std::min(
                                    sel_.curve_point_idx,
                                    static_cast<int32_t>(op->curve_points.size()) - 1);
                                sync_document_to_engine("Delete Curve Point", true, false);
                            } else {
                                last_status_ = "Curve needs at least 2 control points";
                            }
                            return;
                        }
                        if (op->type == "bpoly" && sel_.bpoly_vert_idx >= 0) {
                            auto verts = parse_bpoly_ui(*op);
                            if (verts.size() > 3u && static_cast<size_t>(sel_.bpoly_vert_idx) < verts.size()) {
                                verts.erase(verts.begin() + sel_.bpoly_vert_idx);
                                sel_.bpoly_vert_idx = std::clamp(
                                    sel_.bpoly_vert_idx, 0, static_cast<int32_t>(verts.size()) - 1);
                                write_bpoly_ui(*op, verts);
                                sync_document_to_engine("Delete BPoly Vertex", true, false);
                            } else {
                                last_status_ = "BPoly needs at least 3 vertices";
                            }
                            return;
                        }
                    }
                }
            }
        }
        if (del_pressed) {
            delete_selected();
        }
    }
}

void StudioApp::draw_top_toolbar() {
    const ImTextureID atlas = host_.icon_atlas_texture_id();
    const float win_w = std::max(320.0f, ImGui::GetContentRegionAvail().x);
    const bool compact = (win_w < 1140.0f);
    top_chrome_h_ = 62.0f;

    const ImVec4 blue_act(0.227f, 0.494f, 0.941f, 1.0f);   // #3A7EF0
    const ImVec4 green_act(0.220f, 0.560f, 0.420f, 1.0f);
    const ImVec4 amber_act(0.851f, 0.498f, 0.141f, 1.0f);  // #D97F24 MODO Amber
    const ImVec4 slate_act(0.180f, 0.340f, 0.540f, 1.0f);

    ImGui::BeginChild("##TopChrome", ImVec2(0.0f, top_chrome_h_), false, ImGuiWindowFlags_NoScrollbar);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(2.5f, 2.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f, 2.0f));

    // ================= ROW 1: Document, History, MODO Workspaces, Shading & Floating Tools (28px) =================
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.078f, 0.086f, 0.110f, 1.0f)); // #14161C Level 0 Header
    ImGui::BeginChild("##TopBarRow1", ImVec2(0.0f, 28.0f), false, ImGuiWindowFlags_NoScrollbar);
    {
        ImGui::SetCursorPos(ImVec2(8.0f, 3.0f));
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(amber_act, "SDF " SDF_STUDIO_VERSION_LABEL);
        ImGui::SameLine(0.0f, 4.0f);
        if (!loaded_doc_name_.empty()) {
            const bool dirty = history_.is_dirty();
            const std::string doc_short = truncate_utf8(loaded_doc_name_, compact ? 18 : 38) + (dirty ? "*" : "");
            ImGui::TextColored(dirty ? ImVec4(0.95f, 0.78f, 0.36f, 1.0f) : ImVec4(0.60f, 0.64f, 0.72f, 1.0f),
                               "%s", doc_short.c_str());
            ImGui::SameLine(0.0f, 6.0f);
        }

        if (studio_icon_button(atlas, "##New", StudioIconId::NewDoc, ImVec2(22.0f, 22.0f), 14.0f, "New")) {
            if (history_.is_dirty()) {
                confirm_new_doc_open_ = true;
            } else {
                new_blank_document();
            }
        }
        annotate_ui_item("New Document", "Create a new blank document", "button");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("New Document");
        ImGui::SameLine();
        if (studio_icon_button(atlas, "##Open", StudioIconId::OpenDoc, ImVec2(22.0f, 22.0f), 14.0f, "Opn")) {
            if (os_dialogs_disabled_) {
                trigger_path_modal(StudioPathAction::OpenDoc, "Open .sdfdoc / .mcsg",
                                   current_doc_path_.empty() ? ".work/scene.sdfdoc" : current_doc_path_.string());
            } else {
                std::filesystem::path p;
                if (open_file_dialog(host_.hwnd(), p, os_dialogs_disabled_, &os_dialog_blocked_count_, &last_status_)) {
                    load_document_file(p);
                }
            }
        }
        annotate_ui_item("Open Document", "Open .sdfdoc or .mcsg scene file", "button");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Open .sdfdoc / .mcsg");
        ImGui::SameLine();
        if (studio_icon_button(atlas, "##Save", StudioIconId::SaveDoc, ImVec2(22.0f, 22.0f), 14.0f, "Sav")) {
            if (!current_doc_path_.empty()) {
                save_document_file(current_doc_path_, current_doc_path_.extension() != ".mcsg");
            } else if (os_dialogs_disabled_) {
                trigger_path_modal(StudioPathAction::SaveDocSdf, "Save .sdfdoc", ".work/untitled.sdfdoc");
            } else {
                std::filesystem::path p;
                if (save_file_dialog(host_.hwnd(), true, p, os_dialogs_disabled_, &os_dialog_blocked_count_, &last_status_)) {
                    save_document_file(p, true);
                }
            }
        }
        annotate_ui_item("Save Document", "Save .sdfdoc (Ctrl+S; saves in-place if path already set)", "button",
                         current_doc_path_.empty() ? nullptr : current_doc_path_.string().c_str());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Save .sdfdoc (Ctrl+S)");
        ImGui::SameLine();
        if (ImGui::Button(".mcsg", ImVec2(0.0f, 22.0f))) {
            if (os_dialogs_disabled_) {
                trigger_path_modal(StudioPathAction::SaveDocMcsg, "Export MagicaCSG .mcsg", ".work/export.mcsg");
            } else {
                std::filesystem::path p;
                if (save_file_dialog(host_.hwnd(), false, p, os_dialogs_disabled_, &os_dialog_blocked_count_, &last_status_)) {
                    save_document_file(p, false);
                }
            }
        }
        annotate_ui_item("Export .mcsg", "Export MagicaCSG .mcsg file", "button");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Export MagicaCSG .mcsg");
        ImGui::SameLine();
        if (is_exporting_obj()) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.75f, 0.25f, 0.22f, 1.0f));
            char cbuf[48];
            const float pct = 100.0f * export_state_->fraction.load(std::memory_order_relaxed);
            std::snprintf(cbuf, sizeof(cbuf), "Cancel %.0f%%", pct);
            if (ImGui::Button(cbuf, ImVec2(0.0f, 22.0f))) cancel_export_obj();
            annotate_ui_item("Cancel OBJ Export", "Cancel active Dual-Contouring OBJ export", "button", cbuf);
            ImGui::PopStyleColor();
        } else {
            if (studio_icon_button(atlas, "##ExportObj", StudioIconId::ExportObj, ImVec2(22.0f, 22.0f), 14.0f, "OBJ")) {
                if (os_dialogs_disabled_) {
                    trigger_path_modal(StudioPathAction::ExportObj, "Export Dual-Contouring .OBJ", ".work/export.obj");
                } else {
                    std::filesystem::path p;
                    if (save_obj_file_dialog(host_.hwnd(), p, os_dialogs_disabled_, &os_dialog_blocked_count_, &last_status_)) {
                        start_async_export_obj(p, export_spacing_mm_);
                    }
                }
            }
            annotate_ui_item("Export OBJ", "Export Dual-Contouring .OBJ mesh", "button");
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Export Dual-Contouring .OBJ");
        }

        ImGui::SameLine(0.0f, 8.0f);
        ImGui::BeginDisabled(!history_.can_undo());
        if (studio_icon_button(atlas, "##Undo", StudioIconId::Undo, ImVec2(22.0f, 22.0f), 14.0f, "Und")) undo();
        annotate_ui_item("Undo", "Undo last edit (Ctrl+Z)", "button");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Undo (Ctrl+Z)");
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!history_.can_redo());
        if (studio_icon_button(atlas, "##Redo", StudioIconId::Redo, ImVec2(22.0f, 22.0f), 14.0f, "Red")) redo();
        annotate_ui_item("Redo", "Redo last undone edit (Ctrl+Y)", "button");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Redo (Ctrl+Y / Ctrl+Shift+Z)");
        ImGui::EndDisabled();

        // Centered MODO Workspaces Switcher (Model | Sculpt | Rig | Render)
        const float ws_btn_w = compact ? 52.0f : 66.0f;
        const float ws_total_w = 4.0f * ws_btn_w + 9.0f;
        const float right_w = compact ? 168.0f : 284.0f;
        const float cur_x = ImGui::GetCursorPosX() + ImGui::GetItemRectSize().x + 8.0f;
        const float center_x = std::clamp(0.5f * (win_w - ws_total_w), cur_x, std::max(cur_x, win_w - right_w - ws_total_w - 8.0f));
        ImGui::SameLine();
        if (center_x > ImGui::GetCursorPosX()) ImGui::SetCursorPosX(center_x);

        const StudioWorkspace eff_ws = (debug_view_ == sdf_engine::DebugView::PathRender)
                                           ? StudioWorkspace::Render
                                           : workspace_;
        auto ws_pill = [&](const char* lbl, StudioWorkspace ws, const char* tip) {
            const bool act = (eff_ws == ws);
            if (act) ImGui::PushStyleColor(ImGuiCol_Button, (ws == StudioWorkspace::Render) ? blue_act : amber_act);
            else ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.145f, 0.160f, 0.198f, 1.0f));
            if (ImGui::Button(lbl, ImVec2(ws_btn_w, 22.0f))) set_workspace(ws);
            ImGui::PopStyleColor();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
        };
        ws_pill("Model", StudioWorkspace::Model, "Model Workspace (F1)"); ImGui::SameLine(0.0f, 2.0f);
        ws_pill("Sculpt", StudioWorkspace::Sculpt, "Sculpt Workspace - Pen ON (F2)"); ImGui::SameLine(0.0f, 2.0f);
        ws_pill("Rig", StudioWorkspace::Rig, "Rig & Creature Generator (F3)"); ImGui::SameLine(0.0f, 2.0f);
        ws_pill("Render", StudioWorkspace::Render, "Render Studio HDR Path Tracer (F4 / F9)");

        // Right cluster: Shading dropdown + ProfEd + Kitbash + Browser
        const float r_start = std::max(ImGui::GetCursorPosX() + 10.0f, win_w - right_w - 4.0f);
        ImGui::SameLine();
        if (r_start > ImGui::GetCursorPosX()) ImGui::SetCursorPosX(r_start);

        {
            const bool is_shd = (debug_view_ == sdf_engine::DebugView::Shaded);
            const char* sh_lbl = (debug_view_ == sdf_engine::DebugView::PathRender) ? "Path"
                               : (debug_view_ == sdf_engine::DebugView::Normals) ? "Norm"
                               : (debug_view_ == sdf_engine::DebugView::Bricks) ? "Brk"
                               : (debug_view_ == sdf_engine::DebugView::Levels) ? "LOD"
                               : (debug_view_ == sdf_engine::DebugView::Steps) ? "Step"
                               : (debug_view_ == sdf_engine::DebugView::FrameBricks) ? "FBrk"
                               : (is_shd ? "Shaded" : "Clay");
            if (studio_icon_button(atlas, "##TbShd", StudioIconId::ViewNormals,
                                   ImVec2(compact ? 48.0f : 64.0f, 22.0f), 13.0f, sh_lbl,
                                   is_shd, blue_act)) {
                set_debug_view(is_shd ? sdf_engine::DebugView::Clay : sdf_engine::DebugView::Shaded);
            }
            annotate_ui_item("Shading Toggle", "Quick toggle Clay / Shaded PBR", "button", sh_lbl);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Quick toggle Clay / Shaded PBR");
            ImGui::SameLine(0.0f, 1.0f);
            if (ImGui::Button("v##ShdPopBtn", ImVec2(18.0f, 22.0f))) {
                ImGui::OpenPopup("##ShadingViewsPopup");
            }
            annotate_ui_item("Shading & Diagnostics Menu", "All Viewport Shading & Diagnostic Modes", "button", sh_lbl);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("All Viewport Shading & Diagnostic Modes");
            if (ImGui::BeginPopup("##ShadingViewsPopup")) {
                ImGui::TextDisabled("Shading & Diagnostics");
                ImGui::Separator();
                const std::pair<const char*, sdf_engine::DebugView> vmodes[] = {
                    {"Clay (Matcap)", sdf_engine::DebugView::Clay},
                    {"Shaded PBR", sdf_engine::DebugView::Shaded},
                    {"Surface Normals", sdf_engine::DebugView::Normals},
                    {"Sparse Bricks", sdf_engine::DebugView::Bricks},
                    {"LOD Levels", sdf_engine::DebugView::Levels},
                    {"Raymarch Steps", sdf_engine::DebugView::Steps},
                    {"Frame Bricks Heat", sdf_engine::DebugView::FrameBricks},
                    {"Path Render HDR (F9)", sdf_engine::DebugView::PathRender},
                };
                for (const auto& vm : vmodes) {
                    if (ImGui::MenuItem(vm.first, nullptr, debug_view_ == vm.second)) set_debug_view(vm.second);
                }
                ImGui::Separator();
                bool ao = enable_ssao_;
                if (ImGui::MenuItem("Screen-Space AO", nullptr, &ao)) set_ssao_enabled(ao);
                bool hq = enable_hq_shadows_;
                if (ImGui::MenuItem("HQ Shadows (Shaded)", nullptr, &hq)) set_hq_shadows_enabled(hq);
                ImGui::MenuItem("Ground Grid", nullptr, &overlay_cfg_.show_grid);
                ImGui::MenuItem("Wireframe (Z)", "Z", &overlay_cfg_.show_wireframe);
                ImGui::EndPopup();
            }
        }
        ImGui::SameLine(0.0f, 4.0f);
        if (studio_icon_button(atlas, "##ProfEd", StudioIconId::PrimBPoly,
                               ImVec2(compact ? 24.0f : 62.0f, 22.0f), 14.0f, "ProfEd",
                               profile_editor_open_, amber_act)) {
            set_profile_editor_open(!profile_editor_open_);
        }
        annotate_ui_item("Tube Profile Editor", "Cross-Section & Segment Profile Editor (Snap Grid)",
                         profile_editor_open_ ? "toggle_active" : "toggle");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Cross-Section & Segment Profile Editor (Snap Grid)");
        ImGui::SameLine(0.0f, 3.0f);
        if (studio_icon_button(atlas, "##KitbashBtn", StudioIconId::KitbashLib,
                               ImVec2(compact ? 24.0f : 68.0f, 22.0f), 14.0f, "Kitbash",
                               kitbash_open_, amber_act)) {
            set_kitbash_library_open(!kitbash_open_);
        }
        annotate_ui_item("Kitbash Library", "Floating Kitbash Asset Library (Ctrl+K)",
                         kitbash_open_ ? "toggle_active" : "toggle");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Floating Kitbash Asset Library (Ctrl+K)");
        ImGui::SameLine(0.0f, 3.0f);
        if (studio_icon_button(atlas, "##DocsBrw", StudioIconId::BrowserDocs,
                               ImVec2(22.0f, 22.0f), 14.0f, "Brw",
                               left_tab_ == LeftPanelTab::Browser, green_act)) {
            set_project_browser_open(true);
        }
        annotate_ui_item("Project Browser", "Project Browser (.mcsg / .sdfdoc, Ctrl+O)", "button");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Project Browser (.mcsg / .sdfdoc, Ctrl+O)");
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();

    // ================= ROW 2: MODO Action Center + Tools + ConjureSDF CSG + Symmetry + Context (34px) =================
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.114f, 0.129f, 0.161f, 1.0f)); // #1D2129 Level 1 Bar
    ImGui::BeginChild("##TopBarRow2", ImVec2(0.0f, 34.0f), false, ImGuiWindowFlags_NoScrollbar);
    {
        ImGui::SetCursorPos(ImVec2(8.0f, 5.0f));
        const bool sh = sel_.shape_mode;
        ImGui::PushStyleColor(ImGuiCol_Button, sh ? amber_act : slate_act);
        if (ImGui::Button(sh ? "SHAPE (Tab)" : "WORLD (Tab)", ImVec2(compact ? 74.0f : 86.0f, 24.0f))) {
            toggle_shape_mode();
        }
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Toggle Object/World vs CSG Shape edit mode (Tab)");

        ImGui::SameLine(0.0f, 7.0f);
        auto tool_ibtn = [&](const char* id, StudioIconId ic, const char* tip, const char* fb, GizmoTool t) {
            const bool act = (gizmo_.tool() == t && !pen_machine_.config().enabled);
            if (studio_icon_button(atlas, id, ic, ImVec2(24.0f, 24.0f), 15.0f, fb, act, blue_act)) {
                gizmo_.set_tool(t);
                pen_machine_.config().enabled = false;
            }
            annotate_ui_item(tip, tip, act ? "toggle_active" : "button");
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
            ImGui::SameLine(0.0f, 2.0f);
        };
        tool_ibtn("##GzAll", StudioIconId::GizmoComposite, "Composite Gizmo (Q)", "All", GizmoTool::Composite);
        tool_ibtn("##GzMov", StudioIconId::GizmoMove, "Move Gizmo (W)", "Mov", GizmoTool::Translate);
        tool_ibtn("##GzRot", StudioIconId::GizmoRotate, "Rotate Gizmo (E)", "Rot", GizmoTool::Rotate);
        tool_ibtn("##GzScl", StudioIconId::GizmoScale, "Scale Gizmo (R)", "Scl", GizmoTool::Scale);

        {
            const bool sculpt_on = pen_machine_.config().enabled;
            if (studio_icon_button(atlas, "##PenBrush", StudioIconId::Brush,
                                   ImVec2(compact ? 24.0f : 52.0f, 24.0f), 15.0f, "Pen",
                                   sculpt_on, green_act)) {
                pen_machine_.config().enabled = !sculpt_on;
                if (!pen_machine_.config().enabled && pen_machine_.is_capturing()) {
                    const auto fin = pen_machine_.force_end(host_.engine(), doc_, history_, sel_);
                    if (fin.committed) sync_document_to_engine("", false, false);
                    mouse_sculpt_active_ = false;
                }
            }
            annotate_ui_item("Sculpt Pen (B)", "Toggle Sculpt / Paint Pen (B)", sculpt_on ? "toggle_active" : "toggle");
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Toggle Sculpt / Paint Pen (B)");
        }

        // Action Center (Coordinate Space)
        ImGui::SameLine(0.0f, 7.0f);
        auto sp_btn = [&](const char* lbl, GizmoSpace sp, const char* tip) {
            const bool act = (gizmo_.space() == sp);
            if (act) ImGui::PushStyleColor(ImGuiCol_Button, blue_act);
            if (ImGui::Button(lbl, ImVec2(32.0f, 24.0f))) gizmo_.set_space(sp);
            if (act) ImGui::PopStyleColor();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
            ImGui::SameLine(0.0f, 2.0f);
        };
        sp_btn("Wld", GizmoSpace::World, "World Action Axis (G)");
        sp_btn("Loc", GizmoSpace::Local, "Local Action Axis (X)");
        sp_btn("Scr", GizmoSpace::Screen, "Screen Action Axis (H)");
        {
            const bool is_ctr = (gizmo_.pivot_mode() == GizmoPivotMode::SelectionCenter);
            if (!is_ctr) ImGui::PushStyleColor(ImGuiCol_Button, amber_act);
            if (ImGui::Button(is_ctr ? "Ctr" : "Act", ImVec2(32.0f, 24.0f))) gizmo_.toggle_pivot_mode();
            if (!is_ctr) ImGui::PopStyleColor();
            annotate_ui_item("Gizmo Pivot Mode", "Toggle Selection Center vs Active Item pivot",
                             is_ctr ? "toggle" : "toggle_active", is_ctr ? "Center" : "Active");
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Multi-Select Pivot: Center (Ctr) vs Active Item (Act)");
            ImGui::SameLine(0.0f, 2.0f);
        }

        // Snapping & Utility Trio
        ImGui::SameLine(0.0f, 5.0f);
        bool sn = gizmo_.snap_enabled();
        if (sn) ImGui::PushStyleColor(ImGuiCol_Button, green_act);
        if (ImGui::Button("Snap", ImVec2(38.0f, 24.0f))) gizmo_.set_snap_enabled(!sn);
        if (sn) ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Grid / Angle Snap");
        ImGui::SameLine(0.0f, 2.0f);
        if (studio_icon_button(atlas, "##TbSurfSnap", StudioIconId::SurfaceSnap, ImVec2(24.0f, 24.0f), 15.0f, "Srf",
                               surface_snap_enabled_, green_act)) {
            surface_snap_enabled_ = !surface_snap_enabled_;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Surface Snap placement on drag");
        ImGui::SameLine(0.0f, 2.0f);
        if (studio_icon_button(atlas, "##DropFlr", StudioIconId::DropFloor, ImVec2(24.0f, 24.0f), 15.0f, "Flr")) {
            drop_selected_to_floor();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Drop selected onto Y=0 floor");

        // ConjureSDF 1-Click CSG Boolean & Blend Bar
        doc::ObjectNode* sel_obj = doc::find_object(doc_, sel_.object_id);
        doc::GroupDef* sel_grp = (sel_obj && !sel_obj->is_folder()) ? doc::find_group_by_cid(doc_, sel_obj->cid) : nullptr;
        doc::CsgOpNode* sel_op = (sel_.shape_mode && sel_grp) ? doc::find_op_recursive(sel_grp->ops, sel_.op_id) : nullptr;

        ImGui::SameLine(0.0f, 8.0f);
        {
            const char* modes_val[5]{"", "sub", "intersect", "inset", "rep"};
            const char* modes_tip[5]{
                "CSG Union (1)", "CSG Subtract (2)", "CSG Intersect (3)", "CSG Inset (4)", "CSG Replace (5)"
            };
            const StudioIconId modes_ic[5]{
                StudioIconId::CsgUnion, StudioIconId::CsgSubtract, StudioIconId::CsgIntersect,
                StudioIconId::CsgInset, StudioIconId::CsgReplace
            };
            for (int mi = 0; mi < 5; ++mi) {
                const auto info = csg_visual_info(modes_val[mi]);
                const bool act = sel_op
                    ? (mi == 0 ? (sel_op->mode.empty() || sel_op->mode == "union") : (sel_op->mode == modes_val[mi]))
                    : (mi == 0 ? (add_bool_mode_.empty() || add_bool_mode_ == "union") : (add_bool_mode_ == modes_val[mi]));
                char cid[24];
                std::snprintf(cid, sizeof(cid), "##TopCsg%d", mi);
                const ImVec4 ic_tint = act
                    ? ImVec4(1.0f, 1.0f, 1.0f, 1.0f)
                    : ImVec4(0.42f + 0.58f * info.color.x, 0.42f + 0.58f * info.color.y, 0.42f + 0.58f * info.color.z, 1.0f);
                if (studio_icon_button(atlas, cid, modes_ic[mi], ImVec2(24.0f, 24.0f), 14.0f, info.short_tag,
                                       act, info.color, ic_tint)) {
                    if (sel_op) {
                        sel_op->mode = modes_val[mi];
                        sync_document_to_engine("CSG Boolean Mode", true, false);
                    } else {
                        add_bool_mode_ = modes_val[mi];
                        last_status_ = std::string("Default Add Boolean: ") + info.full_name;
                    }
                }
                annotate_ui_item(modes_tip[mi], sel_op ? modes_tip[mi] : "Default Boolean for +Add",
                                 act ? "toggle_active" : "button", info.short_tag);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", sel_op ? modes_tip[mi] : "Default Boolean for +Add");
                ImGui::SameLine(0.0f, 2.0f);
            }
        }

        // Quick Blend Style Pills (active in SHAPE mode)
        if (!compact || sel_op) {
            ImGui::SameLine(0.0f, 4.0f);
            ImGui::BeginDisabled(sel_op == nullptr);
            const bool is_hard = (!sel_op || !sel_op->has_blend || sel_op->blend <= 1e-4f);
            auto bbtn = [&](const char* id, StudioIconId ic, const char* tip, bool act, uint8_t style_id, bool hard) {
                if (studio_icon_button(atlas, id, ic, ImVec2(23.0f, 24.0f), 14.0f, nullptr, act, blue_act)) {
                    if (sel_op) {
                        if (hard) {
                            sel_op->has_blend = false;
                            sel_op->blend = 0.0f;
                            sel_op->blend_style = 0u;
                            sel_op->blend_chamfer = false;
                        } else {
                            sel_op->has_blend = true;
                            if (sel_op->blend <= 1e-4f) sel_op->blend = 3.0f;
                            sel_op->blend_style = style_id;
                            sel_op->blend_chamfer = (style_id == 1u);
                        }
                        sync_document_to_engine("Quick Blend Mode", true, false);
                    }
                }
                annotate_ui_item(tip, tip, act ? "toggle_active" : "button");
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
                ImGui::SameLine(0.0f, 2.0f);
            };
            bbtn("##TopBHrd", StudioIconId::BlendNone, "Blend: Hard", is_hard, 0u, true);
            bbtn("##TopBSmt", StudioIconId::BlendSmooth, "Blend: Smooth", sel_op && !is_hard && sel_op->blend_style == 0u, 0u, false);
            bbtn("##TopBChm", StudioIconId::BlendChamfer, "Blend: Chamfer", sel_op && !is_hard && sel_op->blend_style == 1u, 1u, false);
            bbtn("##TopBInv", StudioIconId::BlendInverted, "Blend: Inverted", sel_op && !is_hard && sel_op->blend_style == 2u, 2u, false);
            ImGui::EndDisabled();
        }

        // Quick Axis Mirror X / Y / Z (works on active shape op or first op in selected object)
        {
            doc::CsgOpNode* m_op = sel_op;
            if (!m_op && sel_grp && !sel_grp->ops.empty()) m_op = &sel_grp->ops[0];
            ImGui::SameLine(0.0f, 6.0f);
            ImGui::BeginDisabled(m_op == nullptr);
            const ImVec4 ax_cols[3]{
                ImVec4(0.851f, 0.306f, 0.306f, 1.0f),
                ImVec4(0.220f, 0.659f, 0.424f, 1.0f),
                ImVec4(0.227f, 0.494f, 0.941f, 1.0f)
            };
            const char* ax_nms[3]{"X##TMx", "Y##TMy", "Z##TMz"};
            const char* ax_sem[3]{"Mirror X", "Mirror Y", "Mirror Z"};
            for (int a = 0; a < 3; ++a) {
                const int bit = (1 << a);
                const bool on = (m_op && m_op->has_m_flag && (m_op->m_flag & bit) != 0);
                if (on) ImGui::PushStyleColor(ImGuiCol_Button, ax_cols[a]);
                if (ImGui::Button(ax_nms[a], ImVec2(20.0f, 24.0f)) && m_op) {
                    const int nm = (m_op->has_m_flag ? (m_op->m_flag & 7) : 0) ^ bit;
                    m_op->m_flag = nm;
                    m_op->has_m_flag = (nm != 0);
                    sel_.mirror_copy_mask &= static_cast<uint8_t>(nm);
                    sel_.mirror_x_side = (sel_.mirror_copy_mask & 1u) != 0u;
                    sync_document_to_engine("Toggle Mirror Axis", true, false);
                }
                if (on) ImGui::PopStyleColor();
                annotate_ui_item(ax_sem[a], "Toggle Object Mirror Axis", on ? "toggle_active" : "toggle", on ? "ON" : "OFF");
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Toggle Object Mirror Axis %c", "XYZ"[a]);
                ImGui::SameLine(0.0f, 2.0f);
            }
            ImGui::EndDisabled();
        }

        // Right Adaptive Context Parameter (only if enough room)
        const float rem_w = win_w - ImGui::GetCursorPosX() - 10.0f;
        if (rem_w >= 115.0f) {
            ImGui::SameLine(0.0f, 8.0f);
            ImGui::SetNextItemWidth(std::min(120.0f, rem_w - 8.0f));
            if (pen_machine_.config().enabled) {
                ImGui::DragFloat("##TopPenR", &pen_machine_.config().max_radius_mm, 0.1f, 0.25f, 24.0f, "Brush R %.1f");
                char vbuf[24];
                std::snprintf(vbuf, sizeof(vbuf), "%.2f", pen_machine_.config().max_radius_mm);
                annotate_ui_item("Brush Radius", "Brush Radius ([ / ])", "drag_float", vbuf);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Brush Radius ([ / ])");
            } else if (debug_view_ == sdf_engine::DebugView::PathRender) {
                int spp = static_cast<int>(render_env_.target_spp);
                if (ImGui::DragInt("##TopSpp", &spp, 1.0f, 1, 512, "SPP %d")) {
                    render_env_.target_spp = static_cast<uint32_t>(std::clamp(spp, 1, 1024));
                    set_render_env(render_env_);
                }
                char vbuf[24];
                std::snprintf(vbuf, sizeof(vbuf), "%u", render_env_.target_spp);
                annotate_ui_item("Target SPP", "Path Render Target Samples Per Pixel", "drag_int", vbuf);
            } else if (sel_op) {
                if (ImGui::DragFloat("##TopBlendK", &sel_op->blend, 0.1f, 0.0f, 32.0f, "Blend k %.1f")) {
                    sel_op->has_blend = (sel_op->blend > 1e-4f);
                    camera_dirty_ = true;
                    sync_document_to_engine("", false, false);
                }
                char vbuf[24];
                std::snprintf(vbuf, sizeof(vbuf), "%.2f", sel_op->blend);
                annotate_ui_item("Shape Blend k (mm)", "Active CSG Shape Blend Radius (mm)", "drag_float", vbuf, nullptr, sel_.object_id, sel_op->id);
                if (ImGui::IsItemActivated()) history_.begin_drag("Blend k", doc_, sel_);
                if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
            }
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();

    ImGui::PopStyleVar(2);
    ImGui::EndChild();
}

namespace {
struct ObjDragState {
    uint32_t drag_id = 0u;
    uint32_t target_id = 0u;
    int placement = 1; // -1 before, 0 inside folder, +1 after
};
ObjDragState g_obj_dnd;

struct StackDragState {
    uint32_t drag_op_id = 0u;
    uint32_t drop_op_id = 0u;
    int placement = 1; // -1 before, 0 inside group, +1 after
};
StackDragState g_stack_dnd;
} // namespace

void StudioApp::draw_op_node_tree(doc::GroupDef& grp, doc::CsgOpNode& op, int depth, int* pending_act, int scope_depth) {
    const ImTextureID atlas = host_.icon_atlas_texture_id();
    const ImGuiIO& mio = ImGui::GetIO();
    ImGui::PushID(static_cast<int>(op.id));
    const float indent_px = float(depth) * 11.0f;
    if (indent_px > 0.0f) ImGui::Indent(indent_px);

    const bool is_group = (op.type == "group");
    const bool is_scope = doc::is_csg_scope_group(op);
    const bool collapsed = is_group && collapsed_stack_op_ids_.contains(op.id);
    const bool in_multi = sel_.shape_mode &&
        (std::find(sel_.selected_op_ids.begin(), sel_.selected_op_ids.end(), op.id) != sel_.selected_op_ids.end());
    const bool selected = sel_.shape_mode && ((sel_.op_id == op.id) || in_multi);
    const CsgVisualInfo csg = csg_visual_info(op.mode);
    const ImVec4 bar_col = (is_group && !is_scope) ? ImVec4(0.32f, 0.56f, 0.78f, 1.0f) : csg.color;
    const float row_h = 21.0f;
    const float avail_row_w = std::max(80.0f, ImGui::GetContentRegionAvail().x);

    const ImVec2 rp0 = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (selected) {
        dl->AddRectFilled(rp0, ImVec2(rp0.x + avail_row_w, rp0.y + row_h),
                          (sel_.op_id == op.id) ? IM_COL32(42, 68, 108, 165) : IM_COL32(34, 52, 84, 130), 2.0f);
    }
    dl->AddRectFilled(rp0, ImVec2(rp0.x + 3.0f, rp0.y + row_h), ImGui::ColorConvertFloat4ToU32(bar_col), 1.0f);

    ImGui::SetCursorScreenPos(ImVec2(rp0.x + 5.0f, rp0.y + 0.5f));
    float fold_w = 0.0f;
    if (is_group) {
        if (ImGui::SmallButton(collapsed ? ">##sfld" : "v##sfld")) {
            if (collapsed) collapsed_stack_op_ids_.erase(op.id);
            else collapsed_stack_op_ids_.insert(op.id);
        }
        fold_w = ImGui::GetItemRectSize().x + 2.0f;
        ImGui::SameLine(0.0f, 2.0f);
    }

    // 2) Clickable Folder / CSG Scope Pill
    const char* badge_fb = is_group ? (is_scope ? (op.mode == "sub" ? "SUB" : "SCP") : "FLD") : nullptr;
    if (studio_icon_button(atlas, "##csgp", csg.icon, ImVec2(20.0f, 20.0f), 13.0f, badge_fb, true, bar_col, ImVec4(1.0f, 1.0f, 1.0f, 1.0f))) {
        select_op_multi(op.id, false, false);
        focus_scope_ = FocusScope::Stack;
        ImGui::OpenPopup("##OpCsgQuickPop");
    }
    {
        char csg_sem[96];
        std::snprintf(csg_sem, sizeof(csg_sem), "%s (%s)",
                      is_group ? (is_scope ? "CSG Scope" : "Stack Folder") : csg.full_name,
                      op.name.empty() ? op.type.c_str() : op.name.c_str());
        annotate_ui_item(csg_sem, "Click badge for CSG Boolean / Folder Mode popup", "button",
                         is_group ? (is_scope ? "SCP" : "FLD") : csg.short_tag, nullptr, sel_.object_id, op.id);
    }
    if (ImGui::IsItemHovered()) {
        if (is_group) {
            ImGui::SetTooltip("%s | depth=%d/7\nClick to switch Pass-through Folder <-> CSG Scope",
                              is_scope ? (std::string("CSG Scope: ") + csg.full_name).c_str()
                                       : "Pass-through Folder (0 depth cost)",
                              scope_depth);
        } else {
            ImGui::SetTooltip("CSG Mode: %s (click to change)", csg.full_name);
        }
    }
    if (ImGui::BeginPopup("##OpCsgQuickPop")) {
        ImGui::TextDisabled("%s (%s)", op.name.empty() ? op.type.c_str() : op.name.c_str(),
                            is_group ? (is_scope ? "CSG Scope" : "Stack Folder") : op.type.c_str());
        ImGui::Separator();
        const char* mvals[5]{"", "sub", "intersect", "inset", "rep"};
        for (int mi = 0; mi < 5; ++mi) {
            const auto mi_info = csg_visual_info(mvals[mi]);
            const char* label = (is_group && mi == 0) ? "Folder / Union (0 depth if Hard)" : mi_info.full_name;
            const bool cur = (mi == 0 ? (op.mode.empty() || op.mode == "union") : (op.mode == mvals[mi]));
            const uint32_t max_sub_d = is_group ? doc::max_subtree_csg_scope_depth(op) : 0u;
            const bool block_scope = is_group && mi > 0 && !is_scope && (scope_depth + 1 + static_cast<int>(max_sub_d) > 7);
            ImGui::BeginDisabled(block_scope);
            ImGui::PushStyleColor(ImGuiCol_Text, mi_info.color);
            if (ImGui::MenuItem(label, nullptr, cur)) {
                op.mode = mvals[mi];
                if (is_group && mi == 0) {
                    op.has_blend = false;
                    op.blend = 0.0f;
                }
                sync_document_to_engine(is_group ? "Group Mode" : "CSG Boolean Mode", true, false);
            }
            ImGui::PopStyleColor();
            ImGui::EndDisabled();
        }
        ImGui::Separator();
        const bool hard = (!op.has_blend || op.blend <= 1e-4f);
        if (ImGui::MenuItem("Blend: Hard", nullptr, hard)) {
            op.has_blend = false; op.blend = 0.0f; op.blend_style = 0u; op.blend_chamfer = false;
            sync_document_to_engine("Blend Hard", true, false);
        }
        if (ImGui::MenuItem("Blend: Smooth", nullptr, !hard && op.blend_style == 0u)) {
            op.has_blend = true; if (op.blend <= 1e-4f) op.blend = 3.0f; op.blend_style = 0u; op.blend_chamfer = false;
            sync_document_to_engine("Blend Smooth", true, false);
        }
        if (ImGui::MenuItem("Blend: Chamfer", nullptr, !hard && op.blend_style == 1u)) {
            op.has_blend = true; if (op.blend <= 1e-4f) op.blend = 3.0f; op.blend_style = 1u; op.blend_chamfer = true;
            sync_document_to_engine("Blend Chamfer", true, false);
        }
        if (ImGui::MenuItem("Blend: Inverted", nullptr, !hard && op.blend_style == 2u)) {
            op.has_blend = true; if (op.blend <= 1e-4f) op.blend = 3.0f; op.blend_style = 2u; op.blend_chamfer = false;
            sync_document_to_engine("Blend Inverted", true, false);
        }
        ImGui::SetNextItemWidth(130.0f);
        if (ImGui::SliderFloat("k (mm)", &op.blend, 0.0f, 24.0f, "%.1f")) {
            op.has_blend = (op.blend > 1e-4f);
            sync_document_to_engine("", false, false);
        }
        if (ImGui::IsItemActivated()) history_.begin_drag("Blend k", doc_, sel_);
        if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
        ImGui::EndPopup();
    }

    // 3) Primitive type micro-icon
    ImGui::SameLine(0.0f, 3.0f);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 3.0f);
    studio_icon_badge(atlas, primitive_icon_for_type(op.type), 14.0f,
                      is_group ? ImVec4(0.95f, 0.80f, 0.45f, 1.0f) : ImVec4(0.84f, 0.88f, 0.94f, 1.0f));

    const bool show_right_pill = (avail_row_w >= 175.0f);
    const float pill_w = show_right_pill ? 52.0f : 0.0f;
    const float used_left = 5.0f + fold_w + 20.0f + 3.0f + (atlas != 0 ? 18.0f : 0.0f);
    const float name_w = std::max(44.0f, avail_row_w - used_left - (show_right_pill ? (pill_w + 4.0f) : 2.0f));

    const char* name_c = op.name.empty() ? op.type.c_str() : op.name.c_str();
    char mod_suffix[32] = "";
    {
        char* p = mod_suffix;
        char* end = mod_suffix + sizeof(mod_suffix);
        if (is_group) p += std::snprintf(p, size_t(end - p), is_scope ? " [S%d]" : " [F:%zu]", is_scope ? (scope_depth + 1) : op.children.size());
        if (op.has_m_flag && (op.m_flag & 7) != 0) p += std::snprintf(p, size_t(end - p), " M");
        if (op.has_array && op.array.is_active()) p += std::snprintf(p, size_t(end - p), " A");
        if (op.k_count > 1u || op.k_dihedral) p += std::snprintf(p, size_t(end - p), " K%u", op.k_count);
        if (op.slice_enabled) p += std::snprintf(p, size_t(end - p), " S");
    }
    char disp_lbl[160];
    std::snprintf(disp_lbl, sizeof(disp_lbl), "%s%s##oprow", name_c, mod_suffix);

    ImGui::SameLine(0.0f, 2.0f);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 1.0f);
    if (renaming_op_id_ == op.id) {
        ImGui::SetNextItemWidth(name_w);
        if (renaming_op_focus_pending_) {
            ImGui::SetKeyboardFocusHere();
            renaming_op_focus_pending_ = false;
        }
        if (ImGui::InputText("##OpRen", rename_op_buf_, sizeof(rename_op_buf_),
                             ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll)) {
            if (rename_op_buf_[0] != '\0') {
                op.name = rename_op_buf_;
                history_.commit("Rename Shape", doc_, sel_);
            }
            renaming_op_id_ = 0u;
        } else if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            renaming_op_id_ = 0u;
        }
        annotate_ui_item("Rename Shape Input", "Type shape name and press Enter", "text_input", rename_op_buf_, nullptr, sel_.object_id, op.id);
    } else {
        if (ImGui::Selectable(disp_lbl, selected, ImGuiSelectableFlags_AllowDoubleClick, ImVec2(name_w, 19.0f))) {
            select_op_multi(op.id, mio.KeyShift, mio.KeyCtrl);
            focus_scope_ = FocusScope::Stack;
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                renaming_op_id_ = op.id;
                renaming_op_focus_pending_ = true;
                std::snprintf(rename_op_buf_, sizeof(rename_op_buf_), "%s", op.name.c_str());
            }
        }
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
            if (!selected) select_op_multi(op.id, false, false);
            focus_scope_ = FocusScope::Stack;
        }
        annotate_ui_item(name_c, op.type.c_str(), selected ? "tree_item_selected" : "tree_item",
                         is_group ? (is_scope ? "CSG_SCOPE" : "FOLDER") : csg.short_tag, nullptr, sel_.object_id, op.id);
        if (sel_.op_id == op.id && last_scrolled_op_id_ != sel_.op_id) {
            ImGui::SetScrollHereY(0.5f);
            last_scrolled_op_id_ = sel_.op_id;
        }
        if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
            const uint32_t drag_id = op.id;
            ImGui::SetDragDropPayload("STUDIO_CSG_OP", &drag_id, sizeof(drag_id));
            ImGui::Text("[%s] %s (%s)", csg.short_tag, name_c, op.type.c_str());
            ImGui::EndDragDropSource();
        }
        if (ImGui::BeginDragDropTarget()) {
            const ImVec2 rmin = ImGui::GetItemRectMin();
            const ImVec2 rmax = ImGui::GetItemRectMax();
            const float rh = std::max(1.0f, rmax.y - rmin.y);
            const float frac = std::clamp((mio.MousePos.y - rmin.y) / rh, 0.0f, 1.0f);
            int place = 1;
            if (is_group) {
                if (frac < 0.28f) place = -1;
                else if (frac <= 0.72f) place = 0;
                else place = 1;
            } else {
                place = (frac < 0.50f) ? -1 : 1;
            }
            if (const ImGuiPayload* peek = ImGui::GetDragDropPayload();
                peek && peek->IsDataType("STUDIO_CSG_OP")) {
                if (place < 0) dl->AddLine(ImVec2(rp0.x, rmin.y), ImVec2(rp0.x + avail_row_w, rmin.y), IM_COL32(80, 210, 255, 255), 2.0f);
                else if (place == 0) dl->AddRect(rmin, rmax, IM_COL32(255, 195, 70, 255), 2.0f, 0, 2.0f);
                else dl->AddLine(ImVec2(rp0.x, rmax.y), ImVec2(rp0.x + avail_row_w, rmax.y), IM_COL32(80, 210, 255, 255), 2.0f);
            }
            if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload("STUDIO_CSG_OP")) {
                if (pl->Data && pl->DataSize == static_cast<int>(sizeof(uint32_t))) {
                    g_stack_dnd.drag_op_id = *static_cast<const uint32_t*>(pl->Data);
                    g_stack_dnd.drop_op_id = op.id;
                    g_stack_dnd.placement = place;
                }
            }
            ImGui::EndDragDropTarget();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s (%s) | %s\nShift/Ctrl-click multi-select | Drag Before/Inside(folder)/After",
                              name_c, op.type.c_str(), is_group ? (is_scope ? "CSG Scope" : "Stack Folder") : csg.full_name);
        }
        if (pending_act && ImGui::BeginPopupContextItem("op_ctx")) {
            const uint32_t total_geom = doc::count_geometry_ops_in_group(grp);
            const uint32_t sub_geom = count_geometry_ops_in_subtree(op);
            if (ImGui::MenuItem("Rename Shape")) *pending_act = 7;
            if (ImGui::MenuItem("New Stack Folder")) *pending_act = 10;
            if (ImGui::MenuItem("Group Selected (Folder)")) *pending_act = 11;
            if (ImGui::MenuItem("Wrap CSG Sub")) *pending_act = 8;
            if (is_group && ImGui::MenuItem("Ungroup (Ctrl+Shift+G)")) *pending_act = 12;
            if (ImGui::MenuItem("+ Child Box")) *pending_act = 9;
            ImGui::Separator();
            if (ImGui::MenuItem("Copy Shape (Ctrl+C)")) *pending_act = 1;
            if (ImGui::MenuItem("Cut Shape (Ctrl+X)", nullptr, false, total_geom > sub_geom)) *pending_act = 2;
            if (ImGui::MenuItem("Paste Shape (Ctrl+V)", nullptr, false, clipboard_.has_payload())) *pending_act = 3;
            if (ImGui::MenuItem("Paste Shape Local", nullptr, false, clipboard_.has_payload())) *pending_act = 4;
            if (ImGui::MenuItem("Duplicate Shape (Ctrl+D)")) *pending_act = 5;
            ImGui::Separator();
            if (ImGui::MenuItem("Delete Shape (Del)", nullptr, false, total_geom > sub_geom)) *pending_act = 6;
            ImGui::EndPopup();
        }
    }

    // 5) Right-aligned Fold / Blend k capsule
    if (show_right_pill) {
        ImGui::SameLine(0.0f, 4.0f);
        if (is_group && !is_scope) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.24f, 0.34f, 1.0f));
            if (ImGui::Button("FOLD##bk", ImVec2(pill_w, 19.0f))) {
                select_op_multi(op.id, false, false);
                ungroup_selected_stack_group();
            }
            ImGui::PopStyleColor();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Pass-through Folder (0 CSG depth)\nClick to Ungroup");
        } else {
            char bk_lbl[28];
            if (!op.has_blend || op.blend <= 1e-4f) {
                std::snprintf(bk_lbl, sizeof(bk_lbl), "Hrd##bk");
            } else {
                const char pfx = (op.blend_style == 1u) ? 'C' : (op.blend_style == 2u ? 'I' : 'S');
                std::snprintf(bk_lbl, sizeof(bk_lbl), "%c%.1f##bk", pfx, op.blend);
            }
            const bool is_b = op.has_blend && op.blend > 1e-4f;
            ImGui::PushStyleColor(ImGuiCol_Button, is_b ? ImVec4(0.18f, 0.28f, 0.42f, 1.0f) : ImVec4(0.13f, 0.14f, 0.17f, 1.0f));
            ImGui::Button(bk_lbl, ImVec2(pill_w, 19.0f));
            ImGui::PopStyleColor();
            if (ImGui::IsItemActivated()) {
                history_.begin_drag("Scrub Blend k", doc_, sel_);
            }
            if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f)) {
                const float dx = ImGui::GetIO().MouseDelta.x;
                if (std::abs(dx) > 0.0f) {
                    op.blend = std::clamp(op.blend + dx * 0.15f, 0.0f, 32.0f);
                    op.has_blend = (op.blend > 1e-4f);
                    camera_dirty_ = true;
                    sync_document_to_engine("", false, false);
                }
            } else if (ImGui::IsItemDeactivatedAfterEdit()) {
                history_.commit_drag(doc_, sel_);
            } else if (ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Left) &&
                       !ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f)) {
                if (op.has_blend && op.blend > 1e-4f) {
                    op.has_blend = false;
                    op.blend = 0.0f;
                } else {
                    op.has_blend = true;
                    op.blend = 3.0f;
                }
                sync_document_to_engine("Toggle Smooth Blend", true, false);
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Click: Hard <-> Smooth 3mm | Drag Left/Right: Scrub Blend k");
            }
            annotate_ui_item("Blend k Pill", "Click Hard <-> Smooth 3mm or drag horizontally", "button", bk_lbl, nullptr, sel_.object_id, op.id);
        }
    }

    if (indent_px > 0.0f) ImGui::Unindent(indent_px);
    ImGui::PopID();

    if (!collapsed) {
        const int next_scope_depth = scope_depth + (is_scope ? 1 : 0);
        for (auto& ch : op.children) {
            draw_op_node_tree(grp, ch, depth + 1, pending_act, next_scope_depth);
        }
    }
}

void StudioApp::draw_shared_target_stack(float child_h) {
    const ImTextureID atlas = host_.icon_atlas_texture_id();
    doc::ObjectNode* cur_obj = doc::find_object(doc_, sel_.object_id);
    if (cur_obj && cur_obj->is_folder()) {
        ImGui::TextDisabled("Folder selected (%s). Select a child object for CSG Stack.", cur_obj->name.c_str());
        return;
    }
    doc::GroupDef* grp = cur_obj ? doc::find_group_by_cid(doc_, cur_obj->cid) : nullptr;
    const uint32_t eff_cid_users = cur_obj ? doc::count_cid_users(doc_, cur_obj->cid) : 0u;

    if (!cur_obj || !grp) {
        ImGui::TextDisabled("No target object selected.");
        return;
    }

    ImGui::TextColored(ImVec4(0.47f, 0.78f, 0.65f, 1.0f), "CSG STACK (%zu)%s",
                       grp->ops.size(), eff_cid_users > 1u ? " SHARED" : "");
    if (left_tab_ != LeftPanelTab::Scene && doc_.objects.size() > 1u) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::BeginCombo("##TgtStackObj", cur_obj->name.c_str())) {
            for (const auto& o : doc_.objects) {
                if (o.is_folder()) continue;
                ImGui::PushID(static_cast<int>(o.id));
                if (ImGui::Selectable(o.name.c_str(), o.id == cur_obj->id)) {
                    select_object(o.id, 0);
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
    }

    if (sel_.op_id != 0) {
        if (studio_icon_button(atlas, "##OpUp", StudioIconId::MoveUp, ImVec2(20.0f, 19.0f), 12.0f, "Up")) {
            if (doc::move_op_in_group(*grp, sel_.op_id, -1)) sync_document_to_engine("Reorder CSG Op", true, false);
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Move Op Up");
        ImGui::SameLine(0.0f, 2.0f);
        if (studio_icon_button(atlas, "##OpDn", StudioIconId::MoveDown, ImVec2(20.0f, 19.0f), 12.0f, "Dn")) {
            if (doc::move_op_in_group(*grp, sel_.op_id, +1)) sync_document_to_engine("Reorder CSG Op", true, false);
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Move Op Down");
        ImGui::SameLine(0.0f, 2.0f);
        if (ImGui::SmallButton("+Fld##OpFld")) {
            const uint32_t fid = doc::add_csg_folder_to_group(doc_, *grp, sel_.op_id, "Folder");
            if (fid != 0u) {
                select_op_multi(fid, false, false);
                sync_document_to_engine("New Stack Folder", true, false);
            }
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("New Pass-through CSG Stack Folder");
        ImGui::SameLine(0.0f, 2.0f);
        if (ImGui::SmallButton("Grp##OpGrp")) {
            group_selected_ops_in_stack("", 0.0f);
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Group Selected Ops into Folder (Ctrl+G)");
        ImGui::SameLine(0.0f, 2.0f);
        if (studio_icon_button(atlas, "##OpDup", StudioIconId::Duplicate, ImVec2(20.0f, 19.0f), 12.0f, "Dup")) {
            focus_scope_ = FocusScope::Stack;
            sel_.shape_mode = true;
            duplicate_selected();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Duplicate Shape (Ctrl+D)");
        ImGui::SameLine(0.0f, 2.0f);
        if (studio_icon_button(atlas, "##OpCp", StudioIconId::CopyAttr, ImVec2(20.0f, 19.0f), 12.0f, "Cp")) {
            focus_scope_ = FocusScope::Stack;
            sel_.shape_mode = true;
            copy_selected();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Copy Shape (Ctrl+C)");
        ImGui::SameLine(0.0f, 2.0f);
        ImGui::BeginDisabled(!clipboard_.has_payload());
        if (studio_icon_button(atlas, "##OpPs", StudioIconId::PasteAttr, ImVec2(20.0f, 19.0f), 12.0f, "Ps")) {
            focus_scope_ = FocusScope::Stack;
            paste_clipboard(false, false);
        }
        ImGui::EndDisabled();
        ImGui::SameLine(0.0f, 2.0f);
        const uint32_t total_geom = doc::count_geometry_ops_in_group(*grp);
        const auto* active_op_ptr = doc::find_op_recursive(grp->ops, sel_.op_id);
        const bool can_del_op = (total_geom > 1u) || (active_op_ptr && active_op_ptr->type == "group" && count_geometry_ops_in_subtree(*active_op_ptr) == 0u);
        ImGui::BeginDisabled(!can_del_op);
        if (studio_icon_button(atlas, "##OpDel", StudioIconId::DeleteTrash, ImVec2(20.0f, 19.0f), 12.0f, "Del")) {
            focus_scope_ = FocusScope::Stack;
            sel_.shape_mode = true;
            delete_selected();
        }
        ImGui::EndDisabled();
        ImGui::SameLine(0.0f, 2.0f);
        if (ImGui::Button("...##OpMore", ImVec2(22.0f, 19.0f))) ImGui::OpenPopup("##OpMoreMenu");
        if (ImGui::BeginPopup("##OpMoreMenu")) {
            if (ImGui::MenuItem("Wrap CSG Sub")) group_selected_ops_in_stack("sub", 0.0f);
            if (ImGui::MenuItem("Wrap CSG Smooth Union (3mm)")) group_selected_ops_in_stack("", 3.0f);
            if (ImGui::MenuItem("Ungroup Folder/Scope (Ctrl+Shift+G)", nullptr, false,
                                active_op_ptr && active_op_ptr->type == "group")) {
                ungroup_selected_stack_group();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Cut Shape (Ctrl+X)")) {
                focus_scope_ = FocusScope::Stack;
                sel_.shape_mode = true;
                cut_selected();
            }
            if (ImGui::MenuItem("Paste Shape Local", nullptr, false, clipboard_.has_payload())) {
                focus_scope_ = FocusScope::Stack;
                paste_clipboard(false, true);
            }
            ImGui::EndPopup();
        }
    }

    grp = (cur_obj = doc::find_object(doc_, sel_.object_id)) ? doc::find_group_by_cid(doc_, cur_obj->cid) : nullptr;
    int pending_stack_act = 0;
    g_stack_dnd = {};
    ImGui::BeginChild("##CsgStackList", ImVec2(0.0f, child_h), true);
    if (grp) {
        const int base_scope = (doc::count_geometry_ops_in_group(*grp) > 1u) ? 1 : 0;
        for (auto& op : grp->ops) {
            draw_op_node_tree(*grp, op, 0, &pending_stack_act, base_scope);
        }
    }
    ImGui::EndChild();

    if (grp && g_stack_dnd.drag_op_id != 0u && g_stack_dnd.drop_op_id != 0u &&
        g_stack_dnd.drag_op_id != g_stack_dnd.drop_op_id) {
        if (doc::move_op_relative_tree(*grp, g_stack_dnd.drag_op_id, g_stack_dnd.drop_op_id, g_stack_dnd.placement)) {
            sync_document_to_engine("Reorder CSG Stack", true, false);
        } else {
            last_status_ = "Cannot move op inside itself or exceed CSG depth 8";
        }
    }
    if (pending_stack_act != 0 && grp) {
        focus_scope_ = FocusScope::Stack;
        sel_.shape_mode = true;
        if (pending_stack_act == 1) copy_selected();
        else if (pending_stack_act == 2) cut_selected();
        else if (pending_stack_act == 3) paste_clipboard(false, false);
        else if (pending_stack_act == 4) paste_clipboard(false, true);
        else if (pending_stack_act == 5) duplicate_selected();
        else if (pending_stack_act == 6) delete_selected();
        else if (pending_stack_act == 7 && sel_.op_id != 0u) {
            if (const auto* op_p = doc::find_op_recursive(grp->ops, sel_.op_id)) {
                renaming_op_id_ = op_p->id;
                renaming_op_focus_pending_ = true;
                std::snprintf(rename_op_buf_, sizeof(rename_op_buf_), "%s", op_p->name.c_str());
            }
        } else if (pending_stack_act == 8 && sel_.op_id != 0u) {
            group_selected_ops_in_stack("sub", 0.0f);
        } else if (pending_stack_act == 9 && sel_.op_id != 0u) {
            const uint32_t nid = add_child_box_to_op(doc_, grp->ops, sel_.op_id);
            if (nid != 0u) {
                select_op_multi(nid, false, false);
                sync_document_to_engine("Add Child Box", true, false);
            }
        } else if (pending_stack_act == 10) {
            const uint32_t fid = doc::add_csg_folder_to_group(doc_, *grp, sel_.op_id, "Folder");
            if (fid != 0u) {
                select_op_multi(fid, false, false);
                sync_document_to_engine("New Stack Folder", true, false);
            }
        } else if (pending_stack_act == 11) {
            group_selected_ops_in_stack("", 0.0f);
        } else if (pending_stack_act == 12) {
            ungroup_selected_stack_group();
        }
    }
}

void StudioApp::draw_outliner_panel(float body_h) {
    const ImTextureID atlas = host_.icon_atlas_texture_id();

    // Eager tab-sync so programmatic tests (set_left_tab / set_project_browser_open) apply immediately
    if (request_browser_tab_) {
        req_left_tab_target_ = LeftPanelTab::Browser;
        request_left_tab_ = true;
        request_browser_tab_ = false;
    }
    if (request_left_tab_) {
        left_tab_ = req_left_tab_target_;
        request_left_tab_ = false;
    }

    ImGui::BeginChild("##OutlinerPane", ImVec2(left_panel_w_, body_h), true, ImGuiWindowFlags_NoScrollbar);

    const bool use_vertical_rail = (left_panel_w_ >= 235.0f);
    const ImVec4 amber_act(0.851f, 0.498f, 0.141f, 1.0f);
    const ImVec4 blue_act(0.227f, 0.494f, 0.941f, 1.0f);
    const ImVec4 hdr_col(0.47f, 0.78f, 0.65f, 1.0f);

    struct RailTabDef {
        LeftPanelTab tab;
        StudioIconId icon;
        const char* short_lbl;
        const char* tip;
        const char* test_id;
    };
    const RailTabDef kRailTabs[6] = {
        {LeftPanelTab::Scene, StudioIconId::ViewBricks, "Scene", "Objects & CSG Stack (Scene)", "##Tab_Scene"},
        {LeftPanelTab::Create, StudioIconId::NewDoc, "+Add", "Primitives, Tubes & Contours (+Add)", "##Tab_Add"},
        {LeftPanelTab::Sculpt, StudioIconId::Brush, "Sclpt", "Sculpt Pen & SpaceNav 6DoF (Sculpt)", "##Tab_Sculpt"},
        {LeftPanelTab::Rig, StudioIconId::PrimBicapsule, "Rig", "Creature & Rig Generator (F3)", "##Tab_Rig"},
        {LeftPanelTab::View, StudioIconId::ViewModelClay, "View", "Shading, Overlays, Camera & Ref Planes (View)", "##Tab_View"},
        {LeftPanelTab::Browser, StudioIconId::BrowserDocs, "Files", "Project Browser (.mcsg / .sdfdoc)", "##Tab_Files"}
    };

    if (use_vertical_rail) {
        // Vertical Left MODO Tab-Rail (44px)
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.082f, 0.090f, 0.114f, 1.0f));
        ImGui::BeginChild("##LeftTabRail", ImVec2(44.0f, 0.0f), false, ImGuiWindowFlags_NoScrollbar);
        ImDrawList* rdl = ImGui::GetWindowDrawList();
        for (int ti = 0; ti < 6; ++ti) {
            const auto& rt = kRailTabs[ti];
            const bool act = (left_tab_ == rt.tab);
            ImGui::PushID(ti);
            const ImVec2 p0 = ImGui::GetCursorScreenPos();
            if (act) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.165f, 0.192f, 0.245f, 1.0f));
            } else {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.098f, 0.108f, 0.133f, 1.0f));
            }
            if (ImGui::Button(rt.test_id, ImVec2(36.0f, 34.0f))) {
                left_tab_ = rt.tab;
                if (rt.tab == LeftPanelTab::Browser) refresh_project_browser();
            }
            ImGui::PopStyleColor();
            annotate_ui_item(rt.short_lbl, rt.tip, act ? "tab_active" : "tab");
            const ImVec2 bmin = ImGui::GetItemRectMin();
            const ImVec2 bmax = ImGui::GetItemRectMax();
            if (act) {
                rdl->AddRectFilled(bmin, ImVec2(bmin.x + 3.0f, bmax.y), ImGui::ColorConvertFloat4ToU32(amber_act), 1.0f);
            }
            if (atlas != 0) {
                const IconUvRect uv = icon_uv_rect(rt.icon);
                const ImVec2 ic0(bmin.x + 11.0f, bmin.y + 3.0f);
                rdl->AddImage(ImTextureRef(atlas), ic0, ImVec2(ic0.x + 14.0f, ic0.y + 14.0f),
                              ImVec2(uv.u0, uv.v0), ImVec2(uv.u1, uv.v1),
                              act ? IM_COL32(255, 210, 145, 255) : IM_COL32(215, 222, 235, 255));
            }
            ImGui::PushFont(nullptr, 11.0f);
            const ImVec2 ts = ImGui::CalcTextSize(rt.short_lbl);
            rdl->AddText(ImVec2(bmin.x + std::max(1.0f, 0.5f * (36.0f - ts.x)), bmin.y + 18.0f),
                         act ? IM_COL32(255, 240, 215, 255) : IM_COL32(175, 184, 200, 255),
                         rt.short_lbl);
            ImGui::PopFont();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", rt.tip);
            ImGui::PopID();
        }

        // Bottom utility quick toggles on the vertical rail
        const float rem_y = ImGui::GetContentRegionAvail().y;
        if (rem_y > 88.0f) {
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + rem_y - 82.0f);
            if (studio_icon_button(atlas, "##RKit", StudioIconId::KitbashLib, ImVec2(36.0f, 24.0f), 15.0f, nullptr, kitbash_open_, amber_act)) {
                set_kitbash_library_open(!kitbash_open_);
            }
            annotate_ui_item("Kitbash Library", "Kitbash Library (Ctrl+K)", kitbash_open_ ? "toggle_active" : "toggle");
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Kitbash Library (Ctrl+K)");
            if (studio_icon_button(atlas, "##RProf", StudioIconId::PrimBPoly, ImVec2(36.0f, 24.0f), 15.0f, nullptr, profile_editor_open_, amber_act)) {
                set_profile_editor_open(!profile_editor_open_);
            }
            annotate_ui_item("Tube Profile Editor", "Tube Profile Editor", profile_editor_open_ ? "toggle_active" : "toggle");
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Tube Profile Editor");
            if (studio_icon_button(atlas, "##RRul", StudioIconId::Ruler3D, ImVec2(36.0f, 24.0f), 15.0f, nullptr, ruler_active_, blue_act)) {
                set_ruler_active(!ruler_active_);
            }
            annotate_ui_item("3D Distance Ruler", "3D Distance Ruler (M)", ruler_active_ ? "toggle_active" : "toggle");
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("3D Distance Ruler (M)");
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
        ImGui::SameLine(0.0f, 2.0f);
    } else {
        // Narrow fallback header bar so 180px/220px test layouts never squeeze content!
        const float avail_rw = std::max(100.0f, ImGui::GetContentRegionAvail().x);
        const float tw6 = std::max(20.0f, (avail_rw - 10.0f) / 6.0f);
        for (int ti = 0; ti < 6; ++ti) {
            if (ti > 0) ImGui::SameLine(0.0f, 2.0f);
            const bool act = (left_tab_ == kRailTabs[ti].tab);
            char rid[16];
            std::snprintf(rid, sizeof(rid), "##NRT%d", ti);
            if (studio_icon_button(atlas, rid, kRailTabs[ti].icon, ImVec2(tw6, 22.0f), 13.0f,
                                   kRailTabs[ti].short_lbl, act, amber_act)) {
                left_tab_ = kRailTabs[ti].tab;
                if (left_tab_ == LeftPanelTab::Browser) refresh_project_browser();
            }
            annotate_ui_item(kRailTabs[ti].short_lbl, kRailTabs[ti].tip, act ? "tab_active" : "tab");
        }
    }

    project_browser_open_ = (left_tab_ == LeftPanelTab::Browser);

    ImGui::BeginChild("##LeftTabContent", ImVec2(0.0f, 0.0f), false);
    if (ImGui::GetScrollX() != 0.0f) ImGui::SetScrollX(0.0f);
    doc::ObjectNode* mut_obj = doc::find_object(doc_, sel_.object_id);
    doc::GroupDef* grp = (mut_obj && !mut_obj->is_folder()) ? doc::find_group_by_cid(doc_, mut_obj->cid) : nullptr;
    const uint32_t cid_users = (mut_obj && !mut_obj->is_folder()) ? doc::count_cid_users(doc_, mut_obj->cid) : 0u;
    const float avail_w = std::max(110.0f, ImGui::GetContentRegionAvail().x);
    const float sp = ImGui::GetStyle().ItemSpacing.x;

    // Shared primitive spawner + Drag&Drop source (used in Scene Quick Add & +Add palette)
    auto spawn_pal_prim = [&](const char* btn_id, const char* lbl, StudioIconId ic, const char* prim,
                              const char* mode_ovr, bool round_box, bool cone, const char* tip,
                              const ImVec2& sz, const char* label_txt = nullptr,
                              bool act_hl = false, ImVec4 act_col = ImVec4(0.55f, 0.24f, 0.24f, 1.0f)) {
        const std::string eff_mode = mode_ovr ? std::string(mode_ovr) : add_bool_mode_;
        if (studio_icon_button(atlas, btn_id, ic, sz, 14.0f, label_txt, act_hl, act_col)) {
            const bool is_curve = doc::is_curve_op_type(prim);
            if (grp) {
                const uint32_t nid = doc::add_op_to_group(doc_, *grp, prim, eff_mode);
                if (auto* nop = doc::find_op_recursive(grp->ops, nid)) {
                    if (round_box) {
                        nop->has_round_pct = true;
                        nop->round_pct = 0.35f;
                        nop->name = "RoundBox";
                    } else if (cone) {
                        nop->has_cone_pct = true;
                        nop->cone_pct = 0.85f;
                        nop->name = "Cone";
                    }
                }
                sel_.op_id = nid;
                sel_.selected_op_ids = {nid};
                op_sel_anchor_id_ = nid;
                sel_.shape_mode = true;
                sel_.mirror_x_side = false;
                sel_.curve_point_idx = -1;
                sel_.bpoly_vert_idx = -1;
                sync_document_to_engine(std::string("Add ") + lbl, true, false);
            } else {
                uint32_t op_id = 0;
                const std::string uname = doc::make_unique_numbered_object_name(
                    doc_, doc::default_object_prefix_for_primitive(prim));
                const uint32_t new_oid = doc::add_object_with_primitive(doc_, uname, prim, &op_id);
                sel_.object_id = new_oid;
                sel_.selected_object_ids = {new_oid};
                obj_sel_anchor_id_ = new_oid;
                sel_.op_id = op_id;
                sel_.selected_op_ids = {op_id};
                op_sel_anchor_id_ = op_id;
                sel_.shape_mode = true;
                sel_.curve_point_idx = -1;
                sel_.bpoly_vert_idx = -1;
                sync_document_to_engine(std::string("Add ") + prim, true, false);
            }
            if (is_curve) {
                last_status_ = std::string("Added ") + lbl + ": drag points or open Profile Editor";
            }
        }
        annotate_ui_item(lbl, tip, "palette_button", prim);
        if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
            PaletteDropPayload pl{};
            std::snprintf(pl.prim, sizeof(pl.prim), "%s", prim);
            std::snprintf(pl.mode, sizeof(pl.mode), "%s", eff_mode.c_str());
            pl.round_box = round_box;
            pl.cone = cone;
            ImGui::SetDragDropPayload("STUDIO_PALETTE_PRIM", &pl, sizeof(pl));
            ImGui::Text("+%s -> Drop onto 3D surface", lbl);
            ImGui::EndDragDropSource();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n(Click to add or Drag onto 3D surface)", tip);
    };

    if (left_tab_ == LeftPanelTab::Scene) {
        // Collapsible Quick Add 2x6 Icon Strip (MagicaCSG instant modeling right inside Scene!)
        if (avail_w >= 170.0f) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.145f, 0.165f, 0.205f, 1.0f));
            const float hdr_bw = std::max(80.0f, avail_w - 42.0f);
            if (ImGui::Button(quick_add_open_ ? "v QUICK ADD" : "> QUICK ADD", ImVec2(hdr_bw, 19.0f))) {
                quick_add_open_ = !quick_add_open_;
            }
            ImGui::PopStyleColor();
            ImGui::SameLine(0.0f, 3.0f);
            const auto add_info = csg_visual_info(add_bool_mode_);
            ImGui::PushStyleColor(ImGuiCol_Button, add_info.color);
            if (ImGui::Button(add_bool_mode_ == "sub" ? "-Sub##qaM" : "+Uni##qaM", ImVec2(39.0f, 19.0f))) {
                add_bool_mode_ = (add_bool_mode_ == "sub") ? "" : "sub";
            }
            ImGui::PopStyleColor();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Quick Add Boolean: Union / Subtract");

            if (quick_add_open_) {
                const float qw6 = std::max(22.0f, (avail_w - 5.0f * 2.0f) / 6.0f);
                const ImVec2 qsz(qw6, 22.0f);
                spawn_pal_prim("##qaBox", "Box", StudioIconId::PrimBox, "cube", nullptr, false, false, "Box", qsz); ImGui::SameLine(0.0f, 2.0f);
                spawn_pal_prim("##qaSph", "Sphere", StudioIconId::PrimSphere, "sphere", nullptr, false, false, "Sphere", qsz); ImGui::SameLine(0.0f, 2.0f);
                spawn_pal_prim("##qaCyl", "Cylinder", StudioIconId::PrimCylinder, "cylinder", nullptr, false, false, "Cylinder", qsz); ImGui::SameLine(0.0f, 2.0f);
                spawn_pal_prim("##qaTor", "Torus", StudioIconId::PrimTorus, "torus", nullptr, false, false, "Torus", qsz); ImGui::SameLine(0.0f, 2.0f);
                spawn_pal_prim("##qaCap", "Capsule", StudioIconId::PrimCapsule, "capsule", nullptr, false, false, "Capsule", qsz); ImGui::SameLine(0.0f, 2.0f);
                spawn_pal_prim("##qaTub", "3D Tube", StudioIconId::PrimTube, "tube", nullptr, false, false, "3D Free/Bezier Tube", qsz);

                spawn_pal_prim("##qaCut", "-CutBox", StudioIconId::PrimSubBox, "cube", "sub", false, false, "Subtract Box Cutout", qsz, nullptr, true, ImVec4(0.65f, 0.22f, 0.22f, 1.0f)); ImGui::SameLine(0.0f, 2.0f);
                spawn_pal_prim("##qaRnd", "RoundBox", StudioIconId::PrimRoundBox, "cube", nullptr, true, false, "Rounded Box", qsz); ImGui::SameLine(0.0f, 2.0f);
                spawn_pal_prim("##qaPip", "Pipe", StudioIconId::PrimPipe, "pipe", nullptr, false, false, "Bend Pipe", qsz); ImGui::SameLine(0.0f, 2.0f);
                spawn_pal_prim("##qaGer", "Gear", StudioIconId::PrimGear, "gear", nullptr, false, false, "Parametric Gear", qsz); ImGui::SameLine(0.0f, 2.0f);
                if (studio_icon_button(atlas, "##qaTun", StudioIconId::PrimTunnelCut, qsz, 14.0f, nullptr, true, ImVec4(0.55f, 0.24f, 0.24f, 1.0f))) {
                    cut_tunnel_along_view(std::max(1.5f, pen_machine_.config().max_radius_mm));
                }
                annotate_ui_item("Tunnel Cut", "Tunnel Cut along Camera View", "button");
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Tunnel Cut along Camera View");
                ImGui::SameLine(0.0f, 2.0f);
                if (studio_icon_button(atlas, "##qaNewO", StudioIconId::NewDoc, qsz, 14.0f, nullptr)) {
                    uint32_t op_id = 0;
                    const uint32_t nid = doc::add_object_with_primitive(
                        doc_, doc::make_unique_numbered_object_name(doc_, "BoxObj"), "cube", &op_id);
                    select_object(nid, 0u);
                    sel_.op_id = op_id;
                    sel_.selected_op_ids = {op_id};
                    sync_document_to_engine("Add Box Object", true, false);
                }
                annotate_ui_item("+New Box Object", "Add new standalone Box object", "button");
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("+New Box Object");

                const ImVec2 qsz_s(qw6, 20.0f);
                spawn_pal_prim("##qaBPoly", "BPoly 2D", StudioIconId::PrimBPoly, "bpoly", nullptr, false, false, "BPoly Contour Shape", qsz_s); ImGui::SameLine(0.0f, 2.0f);
                spawn_pal_prim("##qaCir", "Circle 2D", StudioIconId::PrimCircle, "circle", nullptr, false, false, "2D Circle / Arc Contour", qsz_s); ImGui::SameLine(0.0f, 2.0f);
                spawn_pal_prim("##qaTri", "Triangle", StudioIconId::PrimTriangle, "triangle", nullptr, false, false, "Triangle Prism", qsz_s); ImGui::SameLine(0.0f, 2.0f);
                spawn_pal_prim("##qaPol", "Polygon", StudioIconId::PrimPolygon, "polygon", nullptr, false, false, "N-Gon Prism", qsz_s); ImGui::SameLine(0.0f, 2.0f);
                spawn_pal_prim("##qaChr", "3D Text", StudioIconId::PrimChr, "chr", nullptr, false, false, "3D Text Glyph", qsz_s); ImGui::SameLine(0.0f, 2.0f);
                spawn_pal_prim("##qaSvg", "SVG Path", StudioIconId::PrimSvg, "svg", nullptr, false, false, "SVG Vector Contour", qsz_s);
            }
            ImGui::Separator();
        }

        // Hierarchical OBJECTS Section
        const uint32_t leaf_total = doc::count_non_folder_objects(doc_);
        ImGui::TextColored(hdr_col, "OBJECTS (%zu | %u obj)", doc_.objects.size(), leaf_total);
        char filter_buf[128] = {};
        std::snprintf(filter_buf, sizeof(filter_buf), "%s", outliner_filter_.c_str());
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::InputTextWithHint("##Filter", "Search objects & folders...", filter_buf, sizeof(filter_buf))) {
            outliner_filter_ = filter_buf;
        }

        // Compact Object Action Bar + [...] overflow
        if (studio_icon_button(atlas, "##ScNewObj", StudioIconId::NewDoc, ImVec2(20.0f, 19.0f), 12.0f, "+Obj")) {
            uint32_t op_id = 0;
            const uint32_t nid = doc::add_object_with_primitive(
                doc_, doc::make_unique_numbered_object_name(doc_, "BoxObj"), "cube", &op_id);
            select_object(nid, 0u);
            sel_.op_id = op_id;
            sel_.selected_op_ids = {op_id};
            sync_document_to_engine("Add Box Object", true, false);
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("New Box Object");
        ImGui::SameLine(0.0f, 2.0f);
        if (ImGui::SmallButton("+Fld##ObjFld")) {
            create_folder_from_selection(true);
        }
        annotate_ui_item("+Folder", "Create new empty folder in Outliner", "button");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("New Folder");
        ImGui::SameLine(0.0f, 2.0f);
        if (ImGui::SmallButton("Grp##ObjGrp")) {
            create_folder_from_selection(false);
        }
        annotate_ui_item("Group Selected", "Group selected objects into Folder with centered pivot (Ctrl+G)", "button");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Group Selected into Folder (Ctrl+G)");
        ImGui::SameLine(0.0f, 2.0f);
        if (studio_icon_button(atlas, "##ObjDup", StudioIconId::Duplicate, ImVec2(20.0f, 19.0f), 12.0f, "Dup")) duplicate_selected_object();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Duplicate Instance (Ctrl+D)");
        ImGui::SameLine(0.0f, 2.0f);
        ImGui::BeginDisabled(cid_users <= 1u);
        if (ImGui::SmallButton("Uniq")) make_selected_unique();
        ImGui::EndDisabled();
        ImGui::SameLine(0.0f, 2.0f);
        if (studio_icon_button(atlas, "##ObjCp", StudioIconId::CopyAttr, ImVec2(20.0f, 19.0f), 12.0f, "Cp")) {
            focus_scope_ = FocusScope::Objects; copy_selected();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Copy Selected (Ctrl+C)");
        ImGui::SameLine(0.0f, 2.0f);
        ImGui::BeginDisabled(!clipboard_.has_payload());
        if (studio_icon_button(atlas, "##ObjPs", StudioIconId::PasteAttr, ImVec2(20.0f, 19.0f), 12.0f, "Ps")) {
            focus_scope_ = FocusScope::Objects; paste_clipboard(false, false);
        }
        ImGui::EndDisabled();
        ImGui::SameLine(0.0f, 2.0f);
        if (studio_icon_button(atlas, "##ObjDel", StudioIconId::DeleteTrash, ImVec2(20.0f, 19.0f), 12.0f, "Del")) {
            focus_scope_ = FocusScope::Objects; delete_selected();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Delete Selected (Del)");
        ImGui::SameLine(0.0f, 2.0f);
        if (ImGui::Button("...##ObjMore", ImVec2(22.0f, 19.0f))) ImGui::OpenPopup("##ObjMoreMenu");
        if (ImGui::BeginPopup("##ObjMoreMenu")) {
            if (ImGui::MenuItem("Rename Selected (F2)", nullptr, false, mut_obj != nullptr)) {
                renaming_obj_id_ = mut_obj->id;
                renaming_obj_focus_pending_ = true;
                std::snprintf(rename_obj_buf_, sizeof(rename_obj_buf_), "%s", mut_obj->name.c_str());
            }
            if (ImGui::MenuItem("New Folder")) create_folder_from_selection(true);
            if (ImGui::MenuItem("Group Selected into Folder (Ctrl+G)", nullptr, false, mut_obj != nullptr)) {
                create_folder_from_selection(false);
            }
            if (ImGui::MenuItem("Ungroup Folder (Ctrl+Shift+G)", nullptr, false, mut_obj && mut_obj->is_folder())) {
                ungroup_selected_folder();
            }
            if (ImGui::MenuItem("Center Folder Pivot", nullptr, false, mut_obj && mut_obj->is_folder())) {
                center_selected_folder_pivot();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Move Up", nullptr, false, mut_obj != nullptr)) {
                if (doc::move_object(doc_, mut_obj->id, -1)) sync_document_to_engine("Reorder Object", true, false);
            }
            if (ImGui::MenuItem("Move Down", nullptr, false, mut_obj != nullptr)) {
                if (doc::move_object(doc_, mut_obj->id, +1)) sync_document_to_engine("Reorder Object", true, false);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Cut Selected (Ctrl+X)")) { focus_scope_ = FocusScope::Objects; cut_selected(); }
            if (ImGui::MenuItem("Paste Instance (Ctrl+Shift+V)", nullptr, false, clipboard_.has_payload())) {
                focus_scope_ = FocusScope::Objects; paste_clipboard(true, false);
            }
            ImGui::EndPopup();
        }

        // Hierarchical 3-Column OBJECTS Table (Eye/Lock | Indented Tree + Collapse + D&D | Meta)
        int pending_obj_act = 0; // 1=Copy, 2=Cut, 3=Paste, 4=PasteInst, 5=Dup, 6=Uniq, 7=Del, 8=Rename, 9=NewFld, 10=GroupSel, 11=UngroupFld, 12=CenterPivot
        g_obj_dnd = {};
        const ImGuiIO& mio = ImGui::GetIO();
        const auto vis_rows = build_visible_object_rows(doc_, outliner_filter_, collapsed_folder_ids_);
        const float max_obj_h = std::max(100.0f, body_h * 0.56f);
        const float list_h = std::clamp(objects_list_h_, 72.0f, max_obj_h);
        if (ImGui::BeginTable("##ObjectsTbl", 3,
                              ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter,
                              ImVec2(0.0f, list_h))) {
            ImGui::TableSetupColumn("##VisLock", ImGuiTableColumnFlags_WidthFixed, 38.0f);
            ImGui::TableSetupColumn("##ObjName", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableSetupColumn("##ObjMeta", ImGuiTableColumnFlags_WidthFixed, (avail_w >= 180.0f) ? 46.0f : 0.0f);

            ImDrawList* tdl = ImGui::GetWindowDrawList();
            for (size_t ri = 0; ri < vis_rows.size(); ++ri) {
                const auto& row = vis_rows[ri];
                doc::ObjectNode* obj_ptr = doc::find_object(doc_, row.id);
                if (!obj_ptr) continue;
                auto& obj = *obj_ptr;
                const std::string disp_name = obj.name.empty() ? (obj.is_folder() ? "Folder" : ("Object_" + std::to_string(obj.id))) : obj.name;

                ImGui::PushID(static_cast<int>(obj.id));
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                const ImVec4 vis_tint = obj.visible
                    ? (row.eff_visible ? ImVec4(0.90f, 0.94f, 0.98f, 1.0f) : ImVec4(0.55f, 0.60f, 0.68f, 1.0f))
                    : ImVec4(0.42f, 0.45f, 0.50f, 1.0f);
                if (studio_icon_button(atlas, "##vis", obj.visible ? StudioIconId::EyeOpen : StudioIconId::EyeClosed,
                                       ImVec2(17.0f, 17.0f), 12.0f, obj.visible ? "V" : ".",
                                       false, ImVec4(), vis_tint)) {
                    obj.visible = !obj.visible;
                    sync_document_to_engine("Toggle Visible", true, false);
                }
                {
                    char vlbl[96];
                    std::snprintf(vlbl, sizeof(vlbl), "Visibility: %s", disp_name.c_str());
                    annotate_ui_item(vlbl, "Toggle object visibility", obj.visible ? "toggle_active" : "toggle", obj.visible ? "visible" : "hidden", nullptr, obj.id);
                }
                ImGui::SameLine(0.0f, 2.0f);
                const bool show_lock = obj.locked || row.eff_locked;
                if (studio_icon_button(atlas, "##lck", StudioIconId::LockClosed,
                                       ImVec2(17.0f, 17.0f), 11.0f, show_lock ? "L" : "-",
                                       obj.locked, ImVec4(0.68f, 0.35f, 0.18f, 1.0f),
                                       show_lock ? ImVec4(1.0f, 0.85f, 0.55f, 1.0f) : ImVec4(0.48f, 0.50f, 0.54f, 1.0f))) {
                    obj.locked = !obj.locked;
                    history_.commit("Toggle Lock", doc_, sel_);
                }
                {
                    char llbl[96];
                    std::snprintf(llbl, sizeof(llbl), "Lock: %s", disp_name.c_str());
                    annotate_ui_item(llbl, "Toggle object viewport pick lock", show_lock ? "toggle_active" : "toggle", show_lock ? "locked" : "unlocked", nullptr, obj.id);
                }

                ImGui::TableSetColumnIndex(1);
                const bool is_active = (sel_.object_id == obj.id);
                const bool is_multi = std::find(sel_.selected_object_ids.begin(), sel_.selected_object_ids.end(), obj.id) != sel_.selected_object_ids.end();
                const bool is_sel = is_active || is_multi;
                const uint32_t uses = obj.is_folder() ? 0u : doc::count_cid_users(doc_, obj.cid);

                const float indent_px = float(row.depth) * 10.0f;
                if (indent_px > 0.0f) ImGui::Indent(indent_px);

                if (obj.is_folder()) {
                    const bool collapsed = collapsed_folder_ids_.contains(obj.id);
                    if (ImGui::SmallButton(collapsed ? ">##fex" : "v##fex")) {
                        if (collapsed) collapsed_folder_ids_.erase(obj.id);
                        else collapsed_folder_ids_.insert(obj.id);
                    }
                    ImGui::SameLine(0.0f, 2.0f);
                    studio_icon_badge(atlas, StudioIconId::BrowserDocs, 13.0f, ImVec4(0.95f, 0.78f, 0.38f, 1.0f));
                    ImGui::SameLine(0.0f, 3.0f);
                }

                if (renaming_obj_id_ == obj.id) {
                    ImGui::SetNextItemWidth(-1.0f);
                    if (renaming_obj_focus_pending_) {
                        ImGui::SetKeyboardFocusHere();
                        renaming_obj_focus_pending_ = false;
                    }
                    if (ImGui::InputText("##ObjRen", rename_obj_buf_, sizeof(rename_obj_buf_),
                                         ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll)) {
                        if (rename_obj_buf_[0] != '\0') {
                            obj.name = rename_obj_buf_;
                            history_.commit("Rename Object", doc_, sel_);
                        }
                        renaming_obj_id_ = 0u;
                    } else if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                        renaming_obj_id_ = 0u;
                    }
                    annotate_ui_item("Rename Object Input", "Type name and press Enter", "text_input", rename_obj_buf_, nullptr, obj.id);
                } else {
                    std::string row_lbl = obj.is_folder() ? ("[F] " + disp_name) : disp_name;
                    row_lbl += "##orow";
                    if (ImGui::Selectable(row_lbl.c_str(), is_sel, ImGuiSelectableFlags_AllowDoubleClick)) {
                        select_object_multi(obj.id, mio.KeyShift, mio.KeyCtrl);
                        focus_scope_ = FocusScope::Objects;
                        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                            renaming_obj_id_ = obj.id;
                            renaming_obj_focus_pending_ = true;
                            std::snprintf(rename_obj_buf_, sizeof(rename_obj_buf_), "%s", obj.name.c_str());
                        }
                    }
                    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                        if (!is_sel) select_object_multi(obj.id, false, false);
                        focus_scope_ = FocusScope::Objects;
                    }
                    {
                        char oval[64];
                        if (obj.is_folder()) std::snprintf(oval, sizeof(oval), "folder parent=%u", obj.parent_id);
                        else std::snprintf(oval, sizeof(oval), "cid=%u x%u r%u", obj.cid, uses, obj.res);
                        annotate_ui_item(disp_name.c_str(),
                                         obj.is_folder() ? "Folder group in scene tree" : "Object in scene tree",
                                         is_sel ? "tree_item_selected" : "tree_item", oval, nullptr, obj.id);
                    }
                    if (is_active && last_scrolled_obj_id_ != obj.id) {
                        ImGui::SetScrollHereY(0.5f);
                        last_scrolled_obj_id_ = obj.id;
                    }
                    if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
                        const uint32_t drag_id = obj.id;
                        ImGui::SetDragDropPayload("STUDIO_OBJ_ID", &drag_id, sizeof(drag_id));
                        ImGui::Text("%s%s", obj.is_folder() ? "[Folder] " : "", disp_name.c_str());
                        ImGui::EndDragDropSource();
                    }
                    if (ImGui::BeginDragDropTarget()) {
                        const ImVec2 rmin = ImGui::GetItemRectMin();
                        const ImVec2 rmax = ImGui::GetItemRectMax();
                        const float rh = std::max(1.0f, rmax.y - rmin.y);
                        const float frac = std::clamp((mio.MousePos.y - rmin.y) / rh, 0.0f, 1.0f);
                        int place = 1;
                        if (obj.is_folder()) {
                            if (frac < 0.28f) place = -1;
                            else if (frac <= 0.72f) place = 0;
                            else place = 1;
                        } else {
                            place = (frac < 0.50f) ? -1 : 1;
                        }
                        if (const ImGuiPayload* peek = ImGui::GetDragDropPayload();
                            peek && peek->IsDataType("STUDIO_OBJ_ID")) {
                            if (place < 0) tdl->AddLine(ImVec2(rmin.x, rmin.y), ImVec2(rmax.x, rmin.y), IM_COL32(80, 210, 255, 255), 2.0f);
                            else if (place == 0) tdl->AddRect(rmin, rmax, IM_COL32(255, 195, 70, 255), 2.0f, 0, 2.0f);
                            else tdl->AddLine(ImVec2(rmin.x, rmax.y), ImVec2(rmax.x, rmax.y), IM_COL32(80, 210, 255, 255), 2.0f);
                        }
                        if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload("STUDIO_OBJ_ID")) {
                            if (pl->Data && pl->DataSize == static_cast<int>(sizeof(uint32_t))) {
                                g_obj_dnd.drag_id = *static_cast<const uint32_t*>(pl->Data);
                                g_obj_dnd.target_id = obj.id;
                                g_obj_dnd.placement = place;
                            }
                        }
                        ImGui::EndDragDropTarget();
                    }
                    if (ImGui::BeginPopupContextItem("obj_ctx")) {
                        if (ImGui::MenuItem("Rename (F2)")) pending_obj_act = 8;
                        if (ImGui::MenuItem("New Folder")) pending_obj_act = 9;
                        if (ImGui::MenuItem("Group Selected into Folder (Ctrl+G)")) pending_obj_act = 10;
                        if (obj.is_folder() && ImGui::MenuItem("Ungroup Folder (Ctrl+Shift+G)")) pending_obj_act = 11;
                        if (obj.is_folder() && ImGui::MenuItem("Center Folder Pivot")) pending_obj_act = 12;
                        ImGui::Separator();
                        if (ImGui::MenuItem("Copy Selected (Ctrl+C)")) pending_obj_act = 1;
                        if (ImGui::MenuItem("Cut Selected (Ctrl+X)")) pending_obj_act = 2;
                        if (ImGui::MenuItem("Paste Unique (Ctrl+V)", nullptr, false, clipboard_.has_payload())) pending_obj_act = 3;
                        if (ImGui::MenuItem("Paste Instance (Ctrl+Shift+V)", nullptr, false, clipboard_.has_payload())) pending_obj_act = 4;
                        if (ImGui::MenuItem("Duplicate (Ctrl+D)")) pending_obj_act = 5;
                        if (!obj.is_folder() && ImGui::MenuItem("Make Unique", nullptr, false, uses > 1u)) pending_obj_act = 6;
                        ImGui::Separator();
                        if (ImGui::MenuItem("Delete (Del)", nullptr, false, leaf_total > (obj.is_folder() ? 0u : 1u))) pending_obj_act = 7;
                        ImGui::EndPopup();
                    }
                    if (ImGui::IsItemHovered()) {
                        if (obj.is_folder()) {
                            ImGui::SetTooltip("Folder: %s (id=%u)\nPivot: (%.1f, %.1f, %.1f) | Shift/Ctrl multi-select | Drop inside to parent",
                                              disp_name.c_str(), obj.id, obj.transform.t[0], obj.transform.t[1], obj.transform.t[2]);
                        } else {
                            ImGui::SetTooltip("%s\nid=%u | cid=%u (users=%u) | Res=%u\nShift/Ctrl multi-select | Drag Before/Into folder/After",
                                              disp_name.c_str(), obj.id, obj.cid, uses, obj.res);
                        }
                    }
                }
                if (indent_px > 0.0f) ImGui::Unindent(indent_px);

                if (avail_w >= 180.0f) {
                    ImGui::TableSetColumnIndex(2);
                    if (obj.is_folder()) {
                        uint32_t ch_cnt = 0u;
                        for (const auto& cand : doc_.objects) {
                            if (cand.parent_id == obj.id) ++ch_cnt;
                        }
                        ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.38f, 1.0f), "F(%u)", ch_cnt);
                    } else if (uses > 1u) {
                        ImGui::TextColored(amber_act, "x%u r%u", uses, obj.res);
                    } else {
                        ImGui::TextDisabled("r%u", obj.res);
                    }
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }

        if (g_obj_dnd.drag_id != 0u && g_obj_dnd.target_id != 0u && g_obj_dnd.drag_id != g_obj_dnd.target_id) {
            std::vector<uint32_t> move_ids;
            const bool drag_in_sel = std::find(sel_.selected_object_ids.begin(), sel_.selected_object_ids.end(), g_obj_dnd.drag_id) != sel_.selected_object_ids.end();
            if (drag_in_sel && sel_.selected_object_ids.size() > 1u) {
                move_ids = doc::filter_object_selection_roots(doc_, sel_.selected_object_ids);
            } else {
                move_ids.push_back(g_obj_dnd.drag_id);
            }
            bool any_moved = false;
            if (g_obj_dnd.placement > 0) std::reverse(move_ids.begin(), move_ids.end());
            for (uint32_t mid : move_ids) {
                if (doc::reorder_object_relative(doc_, mid, g_obj_dnd.target_id, g_obj_dnd.placement, true)) {
                    any_moved = true;
                }
            }
            if (any_moved) {
                ensure_valid_selection();
                sync_document_to_engine("Reorder / Reparent Object", true, false);
            } else {
                last_status_ = "Invalid folder drop (cycle prevented)";
            }
        }

        if (pending_obj_act != 0) {
            focus_scope_ = FocusScope::Objects;
            if (pending_obj_act == 1) copy_selected();
            else if (pending_obj_act == 2) cut_selected();
            else if (pending_obj_act == 3) paste_clipboard(false, false);
            else if (pending_obj_act == 4) paste_clipboard(true, false);
            else if (pending_obj_act == 5) duplicate_selected_object();
            else if (pending_obj_act == 6) make_selected_unique();
            else if (pending_obj_act == 7) delete_selected();
            else if (pending_obj_act == 8 && mut_obj) {
                renaming_obj_id_ = mut_obj->id;
                renaming_obj_focus_pending_ = true;
                std::snprintf(rename_obj_buf_, sizeof(rename_obj_buf_), "%s", mut_obj->name.c_str());
            } else if (pending_obj_act == 9) create_folder_from_selection(true);
            else if (pending_obj_act == 10) create_folder_from_selection(false);
            else if (pending_obj_act == 11) ungroup_selected_folder();
            else if (pending_obj_act == 12) center_selected_folder_pivot();
        }

        ImGui::InvisibleButton("##ObjStackSplit", ImVec2(-1.0f, 7.0f));
        if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
        if (ImGui::IsItemActive()) {
            objects_list_h_ = std::clamp(objects_list_h_ + ImGui::GetIO().MouseDelta.y, 72.0f, std::max(110.0f, body_h * 0.56f));
        }
        {
            const ImVec2 s0 = ImGui::GetItemRectMin();
            const ImVec2 s1 = ImGui::GetItemRectMax();
            const float cy = 0.5f * (s0.y + s1.y);
            const ImU32 line_col = (ImGui::IsItemHovered() || ImGui::IsItemActive())
                ? IM_COL32(217, 127, 36, 230) : IM_COL32(72, 80, 96, 175);
            ImGui::GetWindowDrawList()->AddLine(ImVec2(s0.x + 2.0f, cy), ImVec2(s1.x - 2.0f, cy), line_col, 2.0f);
            ImGui::GetWindowDrawList()->AddRectFilled(
                ImVec2(0.5f * (s0.x + s1.x) - 16.0f, cy - 1.5f),
                ImVec2(0.5f * (s0.x + s1.x) + 16.0f, cy + 1.5f),
                line_col, 1.0f);
        }
        draw_shared_target_stack(0.0f);
    } else if (left_tab_ == LeftPanelTab::Create) {
        // Dual-Pane +Add: Top Palette (~60%) + Bottom Live Target Stack (~40% when pinned)
        const float top_h = (pin_stack_in_tabs_ && body_h >= 460.0f) ? (body_h * 0.60f) : 0.0f;
        ImGui::BeginChild("##AddPaletteTop", ImVec2(0.0f, top_h), false);
        const float paw = std::max(100.0f, ImGui::GetContentRegionAvail().x);
        const int cols = (paw >= 190.0f) ? 2 : 1;
        const float bw = (paw - float(cols - 1) * sp) / float(cols);
        const float btn_h = 22.0f;

        // 1-Click Default CSG Add Mode Selector + Pin Stack toggle
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(ImVec4(0.62f, 0.78f, 0.96f, 1.0f), "Add:");
        ImGui::SameLine(0.0f, 3.0f);
        auto ab_btn = [&](const char* lbl, const char* mval, bool empty_m) {
            const auto info = csg_visual_info(mval);
            const bool act = empty_m ? (add_bool_mode_.empty() || add_bool_mode_ == "union") : (add_bool_mode_ == mval);
            if (act) ImGui::PushStyleColor(ImGuiCol_Button, info.color);
            if (ImGui::SmallButton(lbl)) add_bool_mode_ = mval;
            if (act) ImGui::PopStyleColor();
            ImGui::SameLine(0.0f, 2.0f);
        };
        ab_btn("+Uni##am", "", true);
        ab_btn("-Sub##am", "sub", false);
        ab_btn("&Int##am", "intersect", false);
        ImGui::Checkbox("Stack", &pin_stack_in_tabs_);
        ImGui::Separator();

        struct PalEntry {
            const char* id;
            const char* lbl;
            StudioIconId ic;
            const char* prim;
            const char* mode_ovr;
            bool round_box;
            bool cone;
            const char* tip;
        };
        const PalEntry solids[] = {
            {"##apBox", "Box", StudioIconId::PrimBox, "cube", nullptr, false, false, "Cube / Box"},
            {"##apSph", "Sphere", StudioIconId::PrimSphere, "sphere", nullptr, false, false, "Sphere / Superellipsoid"},
            {"##apCyl", "Cylinder", StudioIconId::PrimCylinder, "cylinder", nullptr, false, false, "Cylinder"},
            {"##apTor", "Torus", StudioIconId::PrimTorus, "torus", nullptr, false, false, "Torus Ring"},
            {"##apCap", "Capsule", StudioIconId::PrimCapsule, "capsule", nullptr, false, false, "Capsule"},
            {"##apCone", "Cone", StudioIconId::PrimCone, "cylinder", nullptr, false, true, "Frustum / Cone"},
            {"##apRnd", "RoundBox", StudioIconId::PrimRoundBox, "cube", nullptr, true, false, "Rounded Box"},
            {"##apCoin", "Coin", StudioIconId::PrimCoin, "coin", nullptr, false, false, "Beveled Coin Disc"},
            {"##apPill", "Pill", StudioIconId::PrimPill, "stretched_cylinder", nullptr, false, false, "Pill / Slot"},
            {"##apBcp", "Bicapsule", StudioIconId::PrimBicapsule, "bicapsule", nullptr, false, false, "Bicapsule"},
            {"##apRCn", "RoundCone", StudioIconId::PrimRoundCone, "round_cone", nullptr, false, false, "Round Cone"},
            {"##apShpC", "SharpCone", StudioIconId::PrimCone, "cone", nullptr, false, false, "Sharp Cone"},
            {"##apGear", "ParamGear", StudioIconId::PrimGear, "gear", nullptr, false, false, "Parametric Spur / Helical / Ring / Rack Gear"},
            {"##apCut", "-SubBox", StudioIconId::PrimSubBox, "cube", "sub", false, false, "Subtractive Box Cutout"},
        };
        const PalEntry contours[] = {
            {"##apTube", "3D Tube", StudioIconId::PrimTube, "tube", nullptr, false, false, "3D Free / Bezier Tube"},
            {"##apPipe", "BendPipe", StudioIconId::PrimPipe, "pipe", nullptr, false, false, "Polyline Bend Pipe"},
            {"##apRhmb", "Rhombus", StudioIconId::PrimRhombus, "rhombus", nullptr, false, false, "Diamond / Curved Kite"},
            {"##apBPoly", "BPoly 2D", StudioIconId::PrimBPoly, "bpoly", nullptr, false, false, "Multi-Contour Polygon + v_r"},
            {"##apChr", "3D Text", StudioIconId::PrimChr, "chr", nullptr, false, false, "3D Font Text / Glyph"},
            {"##apSvg", "SVG Path", StudioIconId::PrimSvg, "svg", nullptr, false, false, "SVG Path / Holes"},
            {"##apCirc", "Circle 2D", StudioIconId::PrimCircle, "circle", nullptr, false, false, "2D Circle / Sector"},
            {"##apTri", "Triangle", StudioIconId::PrimTriangle, "triangle", nullptr, false, false, "Wedge / Triangle"},
            {"##apPoly", "Polygon", StudioIconId::PrimPolygon, "polygon", nullptr, false, false, "Regular N-Gon / Star"},
            {"##apHex", "HexPrism", StudioIconId::PrimHexPrism, "hex_prism", nullptr, false, false, "Hexagonal Prism"},
            {"##apLnk", "Link", StudioIconId::PrimLink, "link", nullptr, false, false, "Stadium Link"},
        };

        auto draw_pal_grid = [&](const PalEntry* items, int count) {
            for (int i = 0; i < count; ++i) {
                if ((i % cols) != 0) ImGui::SameLine(0.0f, sp);
                const bool is_sub = (items[i].mode_ovr && std::string(items[i].mode_ovr) == "sub");
                spawn_pal_prim(items[i].id, items[i].lbl, items[i].ic, items[i].prim,
                               items[i].mode_ovr, items[i].round_box, items[i].cone,
                               items[i].tip, ImVec2(bw, btn_h), items[i].lbl,
                               is_sub, ImVec4(0.65f, 0.22f, 0.22f, 1.0f));
            }
        };

        ImGui::TextColored(ImVec4(0.62f, 0.78f, 0.96f, 1.0f), "Solids & Mechanical");
        draw_pal_grid(solids, static_cast<int>(std::size(solids)));

        ImGui::Spacing();
        ImGui::TextColored(ImVec4(0.96f, 0.74f, 0.34f, 1.0f), "Tubes & 2D/3D Contours");
        draw_pal_grid(contours, static_cast<int>(std::size(contours)));

        // Fixed 2-col Utility Row (eliminates old 5th-column Snap overflow bug!)
        ImGui::Spacing();
        ImGui::TextColored(hdr_col, "Actions");
        if (studio_icon_button(atlas, "##TunCut", StudioIconId::PrimTunnelCut, ImVec2(bw, btn_h), 14.0f, "TunCut",
                               true, ImVec4(0.55f, 0.24f, 0.24f, 1.0f))) {
            cut_tunnel_along_view(std::max(1.5f, pen_machine_.config().max_radius_mm));
        }
        if (cols > 1) ImGui::SameLine(0.0f, sp);
        if (studio_icon_button(atlas, "##AddArray", StudioIconId::PrimArray, ImVec2(bw, btn_h), 14.0f, "Array",
                               mut_obj && mut_obj->has_array, ImVec4(0.24f, 0.54f, 0.42f, 1.0f))) {
            if (mut_obj) {
                mut_obj->has_array = true;
                if (mut_obj->array.mode == doc::ArrayMode::None) mut_obj->array.mode = doc::ArrayMode::Grid3D;
                sync_document_to_engine("Enable Array", true, false);
            }
        }
        if (studio_icon_button(atlas, "##AddNewObj", StudioIconId::NewDoc, ImVec2(bw, btn_h), 14.0f, "+Obj")) {
            uint32_t op_id = 0;
            const uint32_t nid = doc::add_object_with_primitive(
                doc_, doc::make_unique_numbered_object_name(doc_, "BoxObj"), "cube", &op_id);
            select_object(nid, 0u);
            sel_.op_id = op_id;
            sel_.selected_op_ids = {op_id};
            sync_document_to_engine("Add Box Object", true, false);
        }
        if (cols > 1) ImGui::SameLine(0.0f, sp);
        if (studio_icon_button(atlas, "##SnapObjPal", StudioIconId::DropFloor, ImVec2(bw, btn_h), 14.0f, "SnapFloor")) {
            snap_object_to_floor_or_target();
        }

        ImGui::Separator();
        ImGui::TextColored(ImVec4(0.96f, 0.74f, 0.34f, 1.0f), "Quick Tube Presets");
        auto spawn_tube_preset = [&](const char* lbl, int preset_id) {
            if (ImGui::Button(lbl, ImVec2(bw, 21.0f))) {
                uint32_t nid = 0;
                if (grp) {
                    nid = doc::add_op_to_group(doc_, *grp, "tube", add_bool_mode_);
                } else {
                    sel_.object_id = doc::add_object_with_primitive(
                        doc_, doc::make_unique_numbered_object_name(doc_, "TubeObj"), "tube", &nid);
                    sel_.selected_object_ids = {sel_.object_id};
                    obj_sel_anchor_id_ = sel_.object_id;
                    grp = doc::find_group_by_cid(doc_, doc::find_object(doc_, sel_.object_id)->cid);
                }
                if (grp) {
                    if (auto* nop = doc::find_op_recursive(grp->ops, nid)) {
                        doc::apply_tube_preset(*nop, preset_id);
                        nop->name = lbl;
                    }
                }
                sel_.op_id = nid;
                sel_.selected_op_ids = {nid};
                op_sel_anchor_id_ = nid;
                if (sel_.selected_object_ids.empty() && sel_.object_id != 0u) sel_.selected_object_ids = {sel_.object_id};
                sel_.shape_mode = true;
                sel_.curve_point_idx = -1;
                sel_.bpoly_vert_idx = -1;
                sync_document_to_engine(std::string("Add ") + lbl, true, false);
            }
        };
        const std::pair<const char*, int> tp_items[] = {
            {"Bellows", 1}, {"HollowSq", 3}, {"RailTie", 4}, {"Spring", 6},
            {"Wire7x", 8}, {"Cable12", 9}, {"WireRope7x7", 10}, {"Plumbing", 11}
        };
        for (int ti = 0; ti < static_cast<int>(std::size(tp_items)); ++ti) {
            if ((ti % cols) != 0) ImGui::SameLine(0.0f, sp);
            spawn_tube_preset(tp_items[ti].first, tp_items[ti].second);
        }
        if (ImGui::Button("ProfEd (Grid)...", ImVec2(-1.0f, 22.0f))) {
            set_profile_editor_open(true, 0);
        }
        ImGui::EndChild();

        if (pin_stack_in_tabs_ && body_h >= 460.0f) {
            ImGui::Separator();
            draw_shared_target_stack(0.0f);
        }
    } else if (left_tab_ == LeftPanelTab::Rig) {
        const float top_rh = (pin_stack_in_tabs_ && body_h >= 460.0f) ? (body_h * 0.62f) : 0.0f;
        ImGui::BeginChild("##RigWorkspaceTop", ImVec2(0.0f, top_rh), false);
        const float raw = std::max(100.0f, ImGui::GetContentRegionAvail().x);
        const int rcols = (raw >= 190.0f) ? 2 : 1;
        const float rbw = (raw - float(rcols - 1) * sp) / float(rcols);
        ImGui::TextColored(hdr_col, "Creature & Rig Generator");
        ImGui::SameLine();
        ImGui::Checkbox("Stack##RigPin", &pin_stack_in_tabs_);
        ImGui::Separator();
        {
            static const char* tmpl_names[] = {"MechGibbon", "Human", "Quadruped", "Spider", "Octopus", "Snake"};
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::Combo("##Tmpl", &creature_tmpl_idx_, tmpl_names, 6);
            if (ImGui::Button("Build Creature", ImVec2(-1.0f, 0.0f))) {
                build_creature_from_template(static_cast<rig::CreatureTemplate>(std::clamp(creature_tmpl_idx_, 0, 5)));
            }
            char prompt_buf[192] = {};
            std::snprintf(prompt_buf, sizeof(prompt_buf), "%s", creature_prompt_.c_str());
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::InputTextWithHint("##RigPrompt", "mech gibbon, long arms...", prompt_buf, sizeof(prompt_buf))) {
                creature_prompt_ = prompt_buf;
            }
            if (ImGui::Button("Build from Prompt", ImVec2(-1.0f, 0.0f))) {
                build_creature_from_text(creature_prompt_);
            }
            if (ImGui::Button("Load Rig .json", ImVec2(rbw, 0.0f))) {
                if (os_dialogs_disabled_) {
                    trigger_path_modal(StudioPathAction::OpenRigJson, "Load Creature Rig .json", ".work/creature.json");
                } else {
                    std::filesystem::path jp;
                    if (open_json_file_dialog(host_.hwnd(), jp, os_dialogs_disabled_, &os_dialog_blocked_count_, &last_status_)) {
                        load_creature_rig_json(jp);
                    }
                }
            }
            if (rcols > 1) ImGui::SameLine(0.0f, sp);
            if (ImGui::Button("Save Rig .json", ImVec2(rbw, 0.0f))) {
                if (os_dialogs_disabled_) {
                    trigger_path_modal(StudioPathAction::SaveRigJson, "Save Creature Rig .json", ".work/creature.json");
                } else {
                    std::filesystem::path jp;
                    if (save_json_file_dialog(host_.hwnd(), jp, os_dialogs_disabled_, &os_dialog_blocked_count_, &last_status_)) {
                        save_creature_rig_json(jp);
                    }
                }
            }
            if (doc_.has_rig) {
                ImGui::Separator();
                if (ImGui::SmallButton("Rest")) { rig::apply_pose_preset(doc_.rig, "rest"); sync_document_to_engine("Pose Rest", true, false); }
                ImGui::SameLine();
                if (ImGui::SmallButton("Gibbon")) { rig::apply_pose_preset(doc_.rig, "gibbon"); sync_document_to_engine("Pose Gibbon", true, false); }
                ImGui::SameLine();
                if (ImGui::SmallButton("Reach")) { rig::apply_pose_preset(doc_.rig, "reach"); sync_document_to_engine("Pose Reach", true, false); }
                ImGui::SameLine();
                if (ImGui::SmallButton("Sym L->R")) {
                    rig::symmetrize_spec(doc_.rig, 'L');
                    rig::build_creature_into_document(doc_, doc_.rig);
                    sync_document_to_engine("Symmetrize Rig", true, false);
                }
                if (ImGui::SmallButton("H+10%")) { rig::apply_proportion(doc_.rig, "height", 1.1f); rig::build_creature_into_document(doc_, doc_.rig); sync_document_to_engine("Scale Creature", true, false); }
                ImGui::SameLine();
                if (ImGui::SmallButton("T+10%")) { rig::apply_proportion(doc_.rig, "thick", 1.1f); rig::build_creature_into_document(doc_, doc_.rig); sync_document_to_engine("Thicken Creature", true, false); }
                ImGui::SameLine();
                if (ImGui::SmallButton("Arms+15%")) { rig::apply_proportion(doc_.rig, "arms", 1.15f); rig::build_creature_into_document(doc_, doc_.rig); sync_document_to_engine("Stretch Arms", true, false); }

                const rig::CreatureNode* sel_node = nullptr;
                for (const auto& bn : doc_.rig.nodes) {
                    if (bn.id == selected_bone_id_) { sel_node = &bn; break; }
                }
                if (!sel_node && !doc_.rig.nodes.empty()) {
                    sel_node = &doc_.rig.nodes[0];
                    selected_bone_id_ = sel_node->id;
                }
                ImGui::SetNextItemWidth(-1.0f);
                if (ImGui::BeginCombo("##Bone", selected_bone_id_.c_str())) {
                    for (const auto& bn : doc_.rig.nodes) {
                        if (bn.parent.empty()) continue;
                        if (ImGui::Selectable(bn.id.c_str(), bn.id == selected_bone_id_)) selected_bone_id_ = bn.id;
                    }
                    ImGui::EndCombo();
                }
                if (sel_node && !sel_node->parent.empty()) {
                    rig::BonePose bp = doc_.rig.pose.contains(sel_node->id)
                        ? doc_.rig.pose.at(sel_node->id)
                        : rig::BonePose{{1.0f, 0.0f, 0.0f}, 0.0f};
                    int axis_idx = (std::abs(bp.axis[1]) > 0.7f) ? 1 : ((std::abs(bp.axis[2]) > 0.7f) ? 2 : 0);
                    if (ImGui::RadioButton("X##bn", axis_idx == 0)) { bp.axis = {1, 0, 0}; doc_.rig.pose[sel_node->id] = bp; sync_document_to_engine("Pose Axis X", true, false); }
                    ImGui::SameLine();
                    if (ImGui::RadioButton("Y##bn", axis_idx == 1)) { bp.axis = {0, 1, 0}; doc_.rig.pose[sel_node->id] = bp; sync_document_to_engine("Pose Axis Y", true, false); }
                    ImGui::SameLine();
                    if (ImGui::RadioButton("Z##bn", axis_idx == 2)) { bp.axis = {0, 0, 1}; doc_.rig.pose[sel_node->id] = bp; sync_document_to_engine("Pose Axis Z", true, false); }
                    const float lo = (sel_node->joint == rig::CreatureJoint::Hinge) ? sel_node->hinge_min : -sel_node->limit;
                    const float hi = (sel_node->joint == rig::CreatureJoint::Hinge) ? sel_node->hinge_max : sel_node->limit;
                    ImGui::SetNextItemWidth(-1.0f);
                    if (ImGui::SliderFloat("##Angle", &bp.degrees, lo, hi, "%.1f deg")) {
                        doc_.rig.pose[sel_node->id] = bp;
                        sync_document_to_engine("", false, false);
                    }
                    if (ImGui::IsItemActivated()) history_.begin_drag("Pose Bone " + sel_node->id, doc_, sel_);
                    if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
                }
            } else {
                ImGui::Spacing();
                ImGui::TextDisabled("Generate a rigged creature template or prompt above to pose bones.");
            }
        }
        ImGui::EndChild();

        if (pin_stack_in_tabs_ && body_h >= 460.0f) {
            ImGui::Separator();
            draw_shared_target_stack(0.0f);
        }
    } else if (left_tab_ == LeftPanelTab::Sculpt) {
        const float top_sh = (pin_stack_in_tabs_ && body_h >= 500.0f) ? (body_h * 0.62f) : 0.0f;
        ImGui::BeginChild("##SculptTopPane", ImVec2(0.0f, top_sh), false);
        auto& pc = pen_machine_.config();
        if (ImGui::Checkbox("Pen Active (B)", &pc.enabled)) {
            if (!pc.enabled && pen_machine_.is_capturing()) {
                const auto fin = pen_machine_.force_end(host_.engine(), doc_, history_, sel_);
                if (fin.committed) sync_document_to_engine("", false, false);
                mouse_sculpt_active_ = false;
            }
        }
        ImGui::SameLine();
        ImGui::Checkbox("Stack##sclp", &pin_stack_in_tabs_);

        if (ImGui::RadioButton("Sculpt Add", !pc.paint_only && !pc.default_subtract)) {
            pc.paint_only = false; pc.default_subtract = false;
        }
        ImGui::SameLine();
        if (ImGui::RadioButton("Sub", !pc.paint_only && pc.default_subtract)) {
            pc.paint_only = false; pc.default_subtract = true;
        }
        ImGui::SameLine();
        if (ImGui::RadioButton("Spray Paint", pc.paint_only)) {
            pc.paint_only = true; pc.default_subtract = false;
        }
        if (begin_prop_table("##SculptParamsTbl")) {
            prop_row_label("Min R (mm)");
            ImGui::SliderFloat("##scMinR", &pc.min_radius_mm, 0.1f, 8.0f, "%.2f");
            prop_row_label("Max R ([ ])");
            ImGui::SliderFloat("##scMaxR", &pc.max_radius_mm, pc.min_radius_mm, 24.0f, "%.2f");
            if (pc.paint_only) {
                prop_row_label("Opacity");
                ImGui::SliderFloat("##scOp", &pc.paint_opacity, 0.05f, 1.0f, "%.2f");
                prop_row_label("Softness");
                ImGui::SliderFloat("##scSoft", &pc.paint_softness, 0.02f, 1.0f, "%.2f");
                prop_row_label("PBR Paint");
                ImGui::Checkbox("Affect PBR", &pc.paint_affect_pbr);
                if (pc.paint_affect_pbr) {
                    prop_row_label("Rough");
                    ImGui::SliderFloat("##scRgh", &pc.paint_rough, 0.04f, 1.0f, "%.2f");
                    prop_row_label("Metal");
                    ImGui::SliderFloat("##scMet", &pc.paint_metal, 0.0f, 1.0f, "%.2f");
                }
            } else {
                prop_row_label("Blend k (mm)");
                ImGui::SliderFloat("##scBlk", &pc.blend_k_mm, 0.0f, 8.0f, "%.2f");
            }
            if (pc.use_brush_color || pc.paint_only) {
                prop_row_label("Brush RGB");
                float bcol[3]{pc.brush_rgb[0] / 255.0f, pc.brush_rgb[1] / 255.0f, pc.brush_rgb[2] / 255.0f};
                if (ImGui::ColorEdit3("##scRgb", bcol)) {
                    pc.brush_rgb = {
                        static_cast<uint8_t>(std::clamp(std::lround(bcol[0] * 255.0f), 0L, 255L)),
                        static_cast<uint8_t>(std::clamp(std::lround(bcol[1] * 255.0f), 0L, 255L)),
                        static_cast<uint8_t>(std::clamp(std::lround(bcol[2] * 255.0f), 0L, 255L)),
                    };
                }
            }
            ImGui::EndTable();
        }
        if (pc.paint_only) {
            ImGui::TextDisabled("Paint Stamps: %u (Surface Hit Only)", host_.engine().paint_stamp_count());
        } else {
            ImGui::Checkbox("Plane Lock", &pc.lock_hit_plane); ImGui::SameLine();
            ImGui::Checkbox("Brush Color", &pc.use_brush_color);
            ImGui::Checkbox("Allow Air##scAir", &pc.allow_air_sculpt);
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Allow sculpting strokes in empty air (single mid-air clicks without drag still ignored)");
            }
        }
        auto& sc = host_.space_nav().config();
        ImGui::Separator();
        ImGui::TextColored(hdr_col, "SpaceNav 6DoF HID");
        ImGui::Checkbox("SpaceNav Active", &sc.enabled);
        if (begin_prop_table("##SpaceNavTbl")) {
            prop_row_label("Deadzone");
            ImGui::SliderFloat("##snDz", &sc.deadzone, 0.01f, 0.25f, "%.2f");
            prop_row_label("Trans Spd");
            ImGui::SliderFloat("##snTs", &sc.trans_speed, 0.1f, 4.0f, "%.2f");
            prop_row_label("Rot Spd");
            ImGui::SliderFloat("##snRs", &sc.rot_speed, 0.2f, 5.0f, "%.2f");
            ImGui::EndTable();
        }
        ImGui::TextDisabled("HID Reg: %s | Pkts: %llu",
                            host_.space_nav().registered() ? "Yes" : "No",
                            static_cast<unsigned long long>(host_.space_nav().packets_received()));
        ImGui::EndChild();
        if (pin_stack_in_tabs_ && body_h >= 500.0f) {
            ImGui::Separator();
            draw_shared_target_stack(0.0f);
        }
    } else if (left_tab_ == LeftPanelTab::View) {
        const float vb3 = std::max(34.0f, (avail_w - 2.0f * sp) / 3.0f);
        ImGui::TextColored(hdr_col, "Display Mode");
        const std::array<std::pair<const char*, sdf_engine::DebugView>, 8> views{{
            {"Clay", sdf_engine::DebugView::Clay},
            {"Shaded", sdf_engine::DebugView::Shaded},
            {"Normals", sdf_engine::DebugView::Normals},
            {"Bricks", sdf_engine::DebugView::Bricks},
            {"LOD", sdf_engine::DebugView::Levels},
            {"Steps", sdf_engine::DebugView::Steps},
            {"FrameBrk", sdf_engine::DebugView::FrameBricks},
            {"PathHdr", sdf_engine::DebugView::PathRender},
        }};
        for (size_t vi = 0; vi < views.size(); ++vi) {
            const bool act = (debug_view_ == views[vi].second);
            if (act) ImGui::PushStyleColor(ImGuiCol_Button, blue_act);
            if (ImGui::Button(views[vi].first, ImVec2(vb3, 21.0f))) set_debug_view(views[vi].second);
            if (act) ImGui::PopStyleColor();
            if ((vi % 3u) != 2u && vi + 1u < views.size()) ImGui::SameLine(0.0f, sp);
        }
        ImGui::Separator();
        ImGui::TextColored(hdr_col, "Overlays & Snapping");
        ImGui::Checkbox("Grid (Y=0)", &overlay_cfg_.show_grid); ImGui::SameLine();
        ImGui::Checkbox("Wire (Z)", &overlay_cfg_.show_wireframe);
        ImGui::Checkbox("Mir Planes", &overlay_cfg_.show_mirror_planes); ImGui::SameLine();
        ImGui::Checkbox("Bounds", &show_bounds_outline_);
        bool r_ui = ruler_active_;
        if (ImGui::Checkbox("3D Ruler (M)", &r_ui)) set_ruler_active(r_ui);
        ImGui::SameLine();
        ImGui::Checkbox("Surf Snap", &surface_snap_enabled_);
        if (begin_prop_table("##ViewOvTbl")) {
            prop_row_label("Grid Minor");
            ImGui::SliderFloat("##vwGm", &overlay_cfg_.grid_minor_mm, 1.0f, 50.0f, "%.1f mm");
            prop_row_label("Grid Major");
            ImGui::SliderFloat("##vwGM", &overlay_cfg_.grid_major_mm, 10.0f, 500.0f, "%.0f mm");
            prop_row_label("Snap Embed");
            ImGui::SliderFloat("##vwSe", &snap_embed_mm_, -20.0f, 20.0f, "%.1f mm");
            ImGui::EndTable();
        }

        ImGui::Separator();
        ImGui::TextColored(hdr_col, "Shading & Lighting");
        bool ao_ui = enable_ssao_;
        if (ImGui::Checkbox("Screen-Space AO", &ao_ui)) set_ssao_enabled(ao_ui);
        if (begin_prop_table("##ViewAoTbl")) {
            prop_row_label("AO Radius");
            ImGui::SliderFloat("##vwAoR", &ssao_radius_mm_, 1.0f, 30.0f, "%.1f mm");
            prop_row_label("AO Strength");
            ImGui::SliderFloat("##vwAoS", &ssao_strength_, 0.0f, 1.0f, "%.2f");
            if (ImGui::IsItemEdited()) camera_dirty_ = true;
            ImGui::EndTable();
        }
        bool shd_ui = enable_hq_shadows_;
        if (ImGui::Checkbox("HQ Shadows (Shaded)", &shd_ui)) set_hq_shadows_enabled(shd_ui);
        ImGui::Checkbox("Continuous Render", &continuous_render_);

        ImGui::Separator();
        ImGui::TextColored(hdr_col, "Camera & Views");
        ui_fov_deg_ = camera_.fov_y_deg();
        if (begin_prop_table("##ViewCamTbl")) {
            prop_row_label("FOV (deg)");
            if (ImGui::SliderFloat("##vwFov", &ui_fov_deg_, 15.0f, 90.0f, "%.1f")) {
                camera_.set_fov_deg(ui_fov_deg_);
                camera_dirty_ = true;
            }
            prop_row_label("Base LOD");
            float ls = camera_.lod_scale();
            if (ImGui::SliderFloat("##vwLod", &ls, 0.35f, 2.5f, "%.2fx")) {
                camera_.set_lod_scale(ls);
                camera_dirty_ = true;
            }
            ImGui::EndTable();
        }
        if (ImGui::Button(camera_.is_ortho() ? "Ortho (O)" : "Persp (O)", ImVec2(vb3, 21.0f))) {
            camera_.toggle_ortho();
            camera_dirty_ = true;
        }
        ImGui::SameLine(0.0f, sp);
        if (ImGui::Button("Focus (F)", ImVec2(vb3, 21.0f))) {
            camera_.focus_bounds(scene_focus_min_, scene_focus_max_);
            camera_dirty_ = true;
        }
        ImGui::SameLine(0.0f, sp);
        if (freecam_enabled_) ImGui::PushStyleColor(ImGuiCol_Button, amber_act);
        if (ImGui::Button("FreeCam", ImVec2(vb3, 21.0f))) freecam_enabled_ = !freecam_enabled_;
        if (freecam_enabled_) ImGui::PopStyleColor();

        ImGui::Separator();
        ImGui::TextColored(hdr_col, "Reference Planes");
        ref_plane_slot_ = std::clamp(ref_plane_slot_, 0, 2);
        for (int si = 0; si < 3; ++si) {
            char lbl[16];
            std::snprintf(lbl, sizeof(lbl), "R%d", si + 1);
            if (si > 0) ImGui::SameLine(0.0f, 4.0f);
            const bool act = (ref_plane_slot_ == si);
            if (act) ImGui::PushStyleColor(ImGuiCol_Button, blue_act);
            if (ImGui::Button(lbl)) ref_plane_slot_ = si;
            if (act) ImGui::PopStyleColor();
        }
        auto& rp = overlay_cfg_.ref_planes[static_cast<size_t>(ref_plane_slot_)];
        ImGui::SameLine();
        ImGui::Checkbox("On##rfon", &rp.enabled);
        if (ImGui::Button("Load Img...")) {
            if (os_dialogs_disabled_) {
                trigger_path_modal(StudioPathAction::OpenRefImg, "Load Reference Image", "Protoype/Robot_Test/");
            } else {
                std::filesystem::path img_path;
                if (open_image_file_dialog(host_.hwnd(), img_path, os_dialogs_disabled_, &os_dialog_blocked_count_, &last_status_)) {
                    uint32_t iw = 0u, ih = 0u;
                    std::string rerr;
                    if (host_.load_reference_plane_image(static_cast<uint32_t>(ref_plane_slot_), img_path, &iw, &ih, &rerr)) {
                        rp.enabled = true;
                        rp.source_name = img_path.filename().string();
                        rp.half_h_mm = 30.0f;
                        rp.half_w_mm = 30.0f * (static_cast<float>(iw) / static_cast<float>(std::max(1u, ih)));
                        last_status_ = "Loaded Ref " + std::to_string(ref_plane_slot_ + 1) + ": " + rp.source_name;
                    } else {
                        last_status_ = "Ref load error: " + rerr;
                    }
                }
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Clr##rfclr")) { rp.enabled = false; rp.source_name.clear(); }
        if (ImGui::Button("Front##rf")) { rp.right_world = {1,0,0}; rp.up_world = {0,1,0}; rp.center_world = {0, rp.half_h_mm, -45}; }
        ImGui::SameLine(0.0f, 3.0f);
        if (ImGui::Button("Side##rf")) { rp.right_world = {0,0,1}; rp.up_world = {0,1,0}; rp.center_world = {-45, rp.half_h_mm, 0}; }
        ImGui::SameLine(0.0f, 3.0f);
        if (ImGui::Button("Top##rf")) { rp.right_world = {1,0,0}; rp.up_world = {0,0,1}; rp.center_world = {0, 0.05f, 0}; }
        ImGui::DragFloat3("Center##rf", rp.center_world.data(), 0.5f);
        ImGui::DragFloat("Half-W##rf", &rp.half_w_mm, 0.5f, 1.0f, 1000.0f, "%.1f");
        ImGui::DragFloat("Half-H##rf", &rp.half_h_mm, 0.5f, 1.0f, 1000.0f, "%.1f");
        ImGui::SliderFloat("Front A##rf", &rp.front_alpha, 0.0f, 1.0f, "%.2f");
        ImGui::SliderFloat("Back A##rf", &rp.back_alpha, 0.0f, 1.0f, "%.2f");
    } else {
        draw_project_browser_tab();
    }

    ImGui::EndChild();
    ImGui::EndChild();
}

void StudioApp::draw_live_transform_fields(doc::TransformTrs& tr,
                                           bool is_object,
                                           const char* id_prefix,
                                           const std::string& drag_label,
                                           bool* out_mark_t,
                                           bool* out_mark_r,
                                           bool* out_mark_s,
                                           uint32_t owner_object_id,
                                           uint32_t owner_op_id) {
    ImGui::PushID(id_prefix);
    bool any_live_edit = false;

    auto handle_widget_drag = [&](bool changed, bool* flag) {
        if (ImGui::IsItemActivated()) {
            history_.begin_drag(drag_label, doc_, sel_);
        }
        if (changed) {
            if (flag) *flag = true;
            any_live_edit = true;
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            history_.commit_drag(doc_, sel_);
        }
    };

    const ImVec4 ax_cols[3]{
        ImVec4(0.851f, 0.306f, 0.306f, 1.0f), // X Red
        ImVec4(0.220f, 0.659f, 0.424f, 1.0f), // Y Green
        ImVec4(0.227f, 0.494f, 0.941f, 1.0f)  // Z Blue
    };
    const char* ax_ch[3]{"X", "Y", "Z"};
    auto draw_xyz_row = [&](const char* uid, const char* row_lbl, float* v3, float spd, float vmin, float vmax, const char* fmt, bool* flag, bool show_zero_btn) -> int {
        ImGui::TextColored(ImVec4(0.69f, 0.72f, 0.78f, 1.0f), "%s", row_lbl);
        if (show_zero_btn) {
            ImGui::SameLine();
            if (ImGui::SmallButton("0##rstPos")) {
                history_.begin_drag("Reset Position (0,0,0)", doc_, sel_);
                v3[0] = 0.0f;
                v3[1] = 0.0f;
                v3[2] = 0.0f;
                if (flag) *flag = true;
                sync_document_to_engine("", false, false);
                history_.commit_drag(doc_, sel_);
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Reset local Pos = (0, 0, 0)");
        }
        const float aw = std::max(96.0f, ImGui::GetContentRegionAvail().x);
        const float cw = std::max(28.0f, (aw - 6.0f) / 3.0f);
        int edited_axis = -1;
        for (int a = 0; a < 3; ++a) {
            if (a > 0) ImGui::SameLine(0.0f, 3.0f);
            ImGui::PushID(a);
            const ImVec2 p0 = ImGui::GetCursorScreenPos();
            ImGui::SetNextItemWidth(cw);
            char lbl[24];
            std::snprintf(lbl, sizeof(lbl), "##%s", uid);
            const bool chg = ImGui::DragFloat(lbl, &v3[a], spd, vmin, vmax, fmt);
            const ImVec2 p1 = ImGui::GetItemRectMax();
            ImGui::GetWindowDrawList()->AddRectFilled(
                ImVec2(p0.x, p0.y + 1.0f), ImVec2(p0.x + 3.5f, p1.y - 1.0f),
                ImGui::ColorConvertFloat4ToU32(ax_cols[a]), 1.0f);
            if (chg) edited_axis = a;
            handle_widget_drag(chg, flag);
            {
                char sem_lbl[96];
                char sem_val[32];
                std::snprintf(sem_lbl, sizeof(sem_lbl), "%s %s %s", drag_label.c_str(), row_lbl, ax_ch[a]);
                std::snprintf(sem_val, sizeof(sem_val), fmt, v3[a]);
                annotate_ui_item(sem_lbl, "Drag or double-click to type exact value", "drag_float", sem_val, nullptr,
                                 owner_object_id, owner_op_id);
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s %s", row_lbl, ax_ch[a]);
            ImGui::PopID();
        }
        return edited_axis;
    };

    draw_xyz_row("trPos", "Pos (mm)", tr.t.data(), 0.25f, -2000.0f, 2000.0f, "%.2f", out_mark_t, true);

    std::array<float, 3> deg = basis_to_euler_deg(tr.r);
    const float rdet =
        tr.r[0] * (tr.r[4] * tr.r[8] - tr.r[5] * tr.r[7]) -
        tr.r[3] * (tr.r[1] * tr.r[8] - tr.r[2] * tr.r[7]) +
        tr.r[6] * (tr.r[1] * tr.r[5] - tr.r[2] * tr.r[4]);
    const bool keep_mirror = (rdet < 0.0f);
    if (draw_xyz_row("trRot", keep_mirror ? "Rot (deg) [Mir det<0]" : "Rot (deg)", deg.data(), 0.5f, -180.0f, 180.0f, "%.1f", out_mark_r, false) >= 0) {
        tr.r = euler_deg_to_basis(deg, keep_mirror);
    }

    const std::array<float, 3> prev_s = tr.s;
    const float s_min = is_object ? 0.05f : 0.1f;
    const float s_max = is_object ? 50.0f : 1000.0f;
    bool force_obj_uni = false;
    if (is_object && owner_object_id != 0u) {
        if (const auto* owner_obj = doc::find_object(doc_, owner_object_id)) {
            force_obj_uni = (owner_obj->scale_policy == doc::KitbashScalePolicy::UniformOnly);
        }
    }
    const bool use_uni_lock = uniform_size_lock_ || force_obj_uni;
    const int s_driver = draw_xyz_row("trScl", is_object ? "Scale" : "HalfSize (mm)", tr.s.data(), 0.05f, s_min, s_max, "%.2f", out_mark_s, false);
    if (s_driver >= 0) {
        for (int a = 0; a < 3; ++a) tr.s[a] = std::clamp(tr.s[a], s_min, s_max);
        if (use_uni_lock) {
            if (prev_s[s_driver] > 1e-4f) {
                const float ratio = tr.s[s_driver] / prev_s[s_driver];
                for (int a = 0; a < 3; ++a) {
                    tr.s[a] = std::clamp(prev_s[a] * ratio, s_min, s_max);
                }
                if (!is_object && owner_object_id != 0u && owner_op_id != 0u) {
                    if (auto* o = doc::find_object(doc_, owner_object_id)) {
                        if (auto* g = doc::find_group_by_cid(doc_, o->cid)) {
                            if (auto* op = doc::find_op_recursive(g->ops, owner_op_id)) {
                                if (op->type == "bpoly") {
                                    doc::scale_bpoly_extra_fields(*op, ratio, ratio);
                                } else if (op->type == "gear") {
                                    op->gear.pitch_radius_mm *= ratio;
                                    op->gear.tooth_height_mm *= ratio;
                                    op->gear.bevel_mm *= ratio;
                                    op->gear.bore_radius_mm *= ratio;
                                    op->gear.thickness_mm *= ratio;
                                    op->gear.hub_radius_mm *= ratio;
                                    op->gear.hub_thickness_mm *= ratio;
                                    op->gear.keyway_width_mm *= ratio;
                                    op->gear.keyway_depth_mm *= ratio;
                                    op->gear.web_inner_r_mm *= ratio;
                                    op->gear.web_outer_r_mm *= ratio;
                                    op->gear.web_depth_mm *= ratio;
                                    op->gear.lighten_hole_r_mm *= ratio;
                                }
                            }
                        }
                    }
                }
            }
        } else if (!is_object && owner_object_id != 0u && owner_op_id != 0u) {
            if (auto* o = doc::find_object(doc_, owner_object_id)) {
                if (auto* g = doc::find_group_by_cid(doc_, o->cid)) {
                    if (auto* op = doc::find_op_recursive(g->ops, owner_op_id); op && op->type == "bpoly") {
                        const float fx = (prev_s[0] > 1e-4f) ? (tr.s[0] / prev_s[0]) : 1.0f;
                        const float fy = (prev_s[1] > 1e-4f) ? (tr.s[1] / prev_s[1]) : 1.0f;
                        if (std::abs(fx - 1.0f) > 1e-5f || std::abs(fy - 1.0f) > 1e-5f) {
                            doc::scale_bpoly_extra_fields(*op, fx, fy);
                        }
                    }
                }
            }
        }
    }

    if (is_object) {
        if (force_obj_uni) {
            ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.35f, 1.0f), "[Uniform Scale Policy]");
        }
        ImGui::Checkbox("Uniform Size", &uniform_size_lock_);
        ImGui::SameLine();
        ImGui::Checkbox("Lock Origin", &lock_origin_);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Keep pivot anchored during Ref-D / align scaling");
    } else {
        ImGui::Checkbox("Uniform Size##op", &uniform_size_lock_);
    }

    if (any_live_edit) {
        sync_document_to_engine("", false, false);
    }
    ImGui::PopID();
}

void StudioApp::draw_array_inspector(doc::ArraySpec& arr,
                                     bool& has_arr,
                                     bool is_object,
                                     uint32_t owner_id,
                                     const char* id_prefix) {
    ImGui::PushID(id_prefix);
    const char* hdr = is_object ? "Array (Object)" : "Array (CSG Op)";
    const bool open = ImGui::CollapsingHeader(hdr, (has_arr && arr.is_active()) ? ImGuiTreeNodeFlags_DefaultOpen : 0);
    if (open) {
        const doc::ArrayMode cur_m = (has_arr && arr.enabled) ? arr.mode : doc::ArrayMode::None;
        auto mode_btn = [&](const char* lbl, bool active) -> bool {
            if (active) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.24f, 0.56f, 0.86f, 1.0f));
            const bool clicked = ImGui::SmallButton(lbl);
            if (active) ImGui::PopStyleColor();
            return clicked;
        };

        if (mode_btn("Off", cur_m == doc::ArrayMode::None)) {
            has_arr = false;
            arr.mode = doc::ArrayMode::None;
            sync_document_to_engine("Disable Array", true, false);
        }
        ImGui::SameLine(0.0f, 3.0f);
        if (mode_btn("Horiz", cur_m == doc::ArrayMode::Grid3D && arr.count[1] == 1u && arr.count[2] == 1u && !arr.vector_step)) {
            has_arr = true;
            arr.enabled = true;
            arr.mode = doc::ArrayMode::Grid3D;
            arr.vector_step = false;
            arr.count = {std::max(2u, arr.count[0]), 1u, 1u};
            if (std::abs(arr.spacing_mm[0]) < 1e-3f) arr.spacing_mm[0] = 20.0f;
            sync_document_to_engine("Array Horizontal", true, false);
        }
        ImGui::SameLine(0.0f, 3.0f);
        if (mode_btn("Vert", cur_m == doc::ArrayMode::Grid3D && arr.count[0] == 1u && arr.count[1] == 1u && arr.count[2] > 1u && !arr.vector_step)) {
            has_arr = true;
            arr.enabled = true;
            arr.mode = doc::ArrayMode::Grid3D;
            arr.vector_step = false;
            arr.count = {1u, 1u, std::max(2u, arr.count[2] > 1u ? arr.count[2] : arr.count[0])};
            if (std::abs(arr.spacing_mm[2]) < 1e-3f) arr.spacing_mm[2] = 20.0f;
            sync_document_to_engine("Array Vertical", true, false);
        }
        ImGui::SameLine(0.0f, 3.0f);
        if (mode_btn("3D", cur_m == doc::ArrayMode::Grid3D && (arr.count[1] > 1u || arr.vector_step))) {
            has_arr = true;
            arr.enabled = true;
            arr.mode = doc::ArrayMode::Grid3D;
            arr.vector_step = false;
            arr.count = {std::max(2u, arr.count[0]), std::max(2u, arr.count[1]), 1u};
            if (std::abs(arr.spacing_mm[1]) < 1e-3f) arr.spacing_mm[1] = 20.0f;
            sync_document_to_engine("Array 3D Grid", true, false);
        }
        ImGui::SameLine(0.0f, 3.0f);
        if (mode_btn("Radial", cur_m == doc::ArrayMode::Radial)) {
            has_arr = true;
            arr.enabled = true;
            arr.mode = doc::ArrayMode::Radial;
            arr.radial_count = std::max(2u, arr.radial_count);
            sync_document_to_engine("Array Radial", true, false);
        }
        ImGui::SameLine(0.0f, 3.0f);
        if (mode_btn("Path", cur_m == doc::ArrayMode::Path)) {
            has_arr = true;
            arr.enabled = true;
            arr.mode = doc::ArrayMode::Path;
            arr.path_count = std::max(2u, arr.path_count);
            sync_document_to_engine("Array Path", true, false);
        }

        if (has_arr && arr.is_active()) {
            bool live_chg = false;
            if (arr.mode == doc::ArrayMode::Grid3D) {
                int c[3]{int(arr.count[0]), int(arr.count[1]), int(arr.count[2])};
                const bool c_chg = arr.vector_step
                    ? ImGui::SliderInt("Count##vec", &c[0], 2, int(doc::kMaxArrayInstancesPerNode))
                    : ImGui::DragInt3("Count (X,Y,Z)", c, 0.25f, 1, int(doc::kMaxArrayInstancesPerNode));
                if (ImGui::IsItemActivated()) history_.begin_drag("Array Count", doc_, sel_);
                if (c_chg) {
                    arr.count = {
                        static_cast<uint32_t>(std::clamp(c[0], 1, int(doc::kMaxArrayInstancesPerNode))),
                        static_cast<uint32_t>(std::clamp(c[1], 1, int(doc::kMaxArrayInstancesPerNode))),
                        static_cast<uint32_t>(std::clamp(c[2], 1, int(doc::kMaxArrayInstancesPerNode))),
                    };
                    live_chg = true;
                }
                if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);

                const bool sp_chg = ImGui::DragFloat3("Spacing (mm)", arr.spacing_mm.data(), 0.25f, -500.0f, 500.0f, "%.2f");
                if (ImGui::IsItemActivated()) history_.begin_drag("Array Spacing", doc_, sel_);
                if (sp_chg) live_chg = true;
                if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);

                if (ImGui::Checkbox("Centered", &arr.centered)) sync_document_to_engine("Array Centered", true, false);
                ImGui::SameLine();
                if (ImGui::Checkbox("Local", &arr.local_space)) sync_document_to_engine("Array Space", true, false);
                ImGui::SameLine();
                if (ImGui::Checkbox("VecStep", &arr.vector_step)) sync_document_to_engine("Array Vector Step", true, false);
            } else if (arr.mode == doc::ArrayMode::Radial) {
                int rc = int(arr.radial_count);
                if (ImGui::SliderInt("Count##rad", &rc, 2, int(doc::kMaxArrayInstancesPerNode))) {
                    arr.radial_count = static_cast<uint32_t>(rc);
                    live_chg = true;
                }
                if (ImGui::IsItemActivated()) history_.begin_drag("Radial Count", doc_, sel_);
                if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);

                ImGui::Text("Axis:"); ImGui::SameLine();
                for (int ax = 0; ax < 3; ++ax) {
                    const char* ax_lbls[3]{"X##rax", "Y##rax", "Z##rax"};
                    if (ax > 0) ImGui::SameLine();
                    if (ImGui::RadioButton(ax_lbls[ax], arr.radial_axis == static_cast<uint8_t>(ax))) {
                        arr.radial_axis = static_cast<uint8_t>(ax);
                        sync_document_to_engine("Radial Axis", true, false);
                    }
                }
                if (ImGui::DragFloat("Radius (mm)", &arr.radial_radius_mm, 0.25f, -500.0f, 500.0f, "%.2f")) live_chg = true;
                if (ImGui::IsItemActivated()) history_.begin_drag("Radial Radius", doc_, sel_);
                if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
                if (ImGui::DragFloat("Arc (deg)", &arr.radial_arc_deg, 1.0f, -360.0f, 360.0f, "%.1f")) live_chg = true;
                if (ImGui::IsItemActivated()) history_.begin_drag("Radial Arc", doc_, sel_);
                if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
                if (ImGui::DragFloat("Axial Step", &arr.radial_axial_step_mm, 0.25f, -200.0f, 200.0f, "%.2f")) live_chg = true;
                if (ImGui::IsItemActivated()) history_.begin_drag("Radial Axial", doc_, sel_);
                if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
                if (ImGui::Checkbox("Align Tangent", &arr.radial_align_tangent)) sync_document_to_engine("Radial Align", true, false);
            } else if (arr.mode == doc::ArrayMode::Path) {
                if (ImGui::BeginCombo("Curve Target", arr.path_object_id ? ("Obj #" + std::to_string(arr.path_object_id)).c_str() : "(Auto)")) {
                    for (const auto& po : doc_.objects) {
                        if (is_object && po.id == owner_id) continue;
                        const auto* pgrp = doc::find_group_by_cid(doc_, po.cid);
                        if (!pgrp) continue;
                        for (const auto& pop : pgrp->ops) {
                            if (pop.curve_points.size() < 2u && pop.stroke_samples.size() < 2u) continue;
                            if (!is_object && pop.id == owner_id) continue;
                            char item_lbl[160];
                            std::snprintf(item_lbl, sizeof(item_lbl), "%s / %s",
                                          po.name.c_str(), pop.name.empty() ? pop.type.c_str() : pop.name.c_str());
                            ImGui::PushID(&pop);
                            const bool is_cur = (arr.path_object_id == po.id && arr.path_op_id == pop.id);
                            if (ImGui::Selectable(item_lbl, is_cur)) {
                                arr.path_object_id = po.id;
                                arr.path_op_id = pop.id;
                                sync_document_to_engine("Array Path Target", true, false);
                            }
                            ImGui::PopID();
                        }
                    }
                    ImGui::EndCombo();
                }
                int pc = int(arr.path_count);
                if (ImGui::SliderInt("Count##path", &pc, 2, int(doc::kMaxArrayInstancesPerNode))) {
                    arr.path_count = static_cast<uint32_t>(pc);
                    live_chg = true;
                }
                if (ImGui::IsItemActivated()) history_.begin_drag("Path Count", doc_, sel_);
                if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
                if (ImGui::DragFloat("Step (0=by N)", &arr.path_spacing_mm, 0.25f, 0.0f, 500.0f, "%.2f")) live_chg = true;
                if (ImGui::IsItemActivated()) history_.begin_drag("Path Step", doc_, sel_);
                if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
                if (ImGui::DragFloat("Twist (deg)", &arr.path_twist_deg, 1.0f, -720.0f, 720.0f, "%.1f")) live_chg = true;
                if (ImGui::IsItemActivated()) history_.begin_drag("Path Twist", doc_, sel_);
                if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
                if (ImGui::Checkbox("Align##path", &arr.path_align_tangent)) sync_document_to_engine("Path Align", true, false);
                ImGui::SameLine();
                if (ImGui::Checkbox("Closed##path", &arr.path_closed)) sync_document_to_engine("Path Closed", true, false);
            }

            static const char* blend_names[] = {"Union", "SmoothUnion", "ChamferUnion", "Subtract", "SmoothSubtract"};
            int bo = static_cast<int>(arr.blend_op);
            if (ImGui::Combo("Array Blend Op", &bo, blend_names, 5)) {
                arr.blend_op = static_cast<doc::ArrayBlendOp>(std::clamp(bo, 0, 4));
                sync_document_to_engine("Array Blend Op", true, false);
            }
            if (ImGui::SliderFloat("Array Blend k", &arr.blend_k_mm, 0.0f, 32.0f, "%.2f mm")) live_chg = true;
            if (ImGui::IsItemActivated()) history_.begin_drag("Array Blend k", doc_, sel_);
            if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
            if (ImGui::SliderFloat("Step Scale", &arr.per_step_scale, 0.5f, 1.5f, "%.3f")) live_chg = true;
            if (ImGui::IsItemActivated()) history_.begin_drag("Array Step Scale", doc_, sel_);
            if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);

            if (live_chg) {
                sync_document_to_engine("", false, false);
            }

            if (is_object) {
                if (ImGui::Button("Bake Unique")) {
                    focus_scope_ = FocusScope::Objects;
                    bake_selected_array(true);
                }
                ImGui::SameLine();
                if (ImGui::Button("Bake Instances")) {
                    focus_scope_ = FocusScope::Objects;
                    bake_selected_array(false);
                }
            } else {
                if (ImGui::Button("Bake Array to Stack")) {
                    focus_scope_ = FocusScope::Stack;
                    sel_.shape_mode = true;
                    bake_selected_array(true);
                }
            }
        }
    }
    ImGui::PopID();
}

void StudioApp::draw_tube_profile_quick_controls(doc::CsgOpNode& op) {
    ImGui::PushID("TubeProfQuick");
    ImGui::Separator();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.36f, 0.56f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.22f, 0.46f, 0.70f, 1.0f));
    if (ImGui::Button("Profile & Segment Editor (Grid)...", ImVec2(-1.0f, 22.0f))) {
        set_profile_editor_open(true, 0);
    }
    ImGui::PopStyleColor(2);

    if (!ImGui::CollapsingHeader("Tube Section, Bundle & Spring##TubeSecHdr")) {
        ImGui::PopID();
        return;
    }

    static constexpr const char* kTubePresetNames[13] = {
        "0: Smooth Hydraulic",
        "1: Corrugated Bellows",
        "2: Tapered Hose",
        "3: Hollow Square Pipe",
        "4: Rail Tie (I-Beam)",
        "5: Hex Armored Conduit",
        "6: Coil Spring (Round)",
        "7: Die Spring (Square)",
        "8: Wire Bundle (7x)",
        "9: Parallel Bus (12x)",
        "10: Steel Wire Rope (7x7)",
        "11: Plumbing Pipe (Socket/Elbow)",
        "12: Flanged Manifold Pipe"
    };

    auto tube_drag = [&](const char* lbl, bool chg) {
        if (ImGui::IsItemActivated()) history_.begin_drag(lbl, doc_, sel_);
        if (chg) sync_document_to_engine("", false, false);
        if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
    };

    if (begin_prop_table("##TubeSecProps")) {
        prop_row_label("Preset");
        if (ImGui::BeginCombo("##TubePrCombo", "Apply Preset (0..12)...")) {
            for (int p = 0; p < 13; ++p) {
                if (ImGui::Selectable(kTubePresetNames[p], false)) {
                    doc::apply_tube_preset(op, p);
                    sync_document_to_engine("Apply Tube Preset", true, false);
                }
            }
            ImGui::EndCombo();
        }
        annotate_ui_item("Tube Preset", "Apply Tube Preset 0..12", "combo");

        prop_row_label("Section");
        int sec_idx = static_cast<int>(op.tube_section);
        static constexpr const char* kSectionNames[5] = {
            "Circle", "Ellipse", "Rhombus", "N-Gon (Polygon)", "Custom 2D (Grid)"
        };
        if (ImGui::Combo("##TubeSecCombo", &sec_idx, kSectionNames, 5)) {
            op.tube_section = static_cast<doc::TubeSectionKind>(std::clamp(sec_idx, 0, 4));
            if (op.tube_section == doc::TubeSectionKind::Custom2D && op.tube_section_verts.size() < 3) {
                doc::apply_tube_section_preset(op, 3);
            }
            sync_document_to_engine("Tube Section", true, false);
        }
        annotate_ui_item("Tube Section", "Tube cross-section kind", "combo", kSectionNames[std::clamp(sec_idx, 0, 4)]);

        if (op.tube_section == doc::TubeSectionKind::Ellipse ||
            op.tube_section == doc::TubeSectionKind::Rhombus ||
            op.tube_section == doc::TubeSectionKind::NGon) {
            prop_row_label("Sec Aspect");
            tube_drag("Section Aspect", ImGui::SliderFloat("##TubeAsp", &op.tube_section_aspect, 0.25f, 3.0f, "%.2f"));
            char vb[24];
            std::snprintf(vb, sizeof(vb), "%.2f", op.tube_section_aspect);
            annotate_ui_item("Section Aspect", "Cross-section aspect ratio", "slider_float", vb);
        }
        if (op.tube_section == doc::TubeSectionKind::NGon) {
            prop_row_label("Sides / Rnd");
            const float cw = std::max(34.0f, (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f);
            int sides = static_cast<int>(op.tube_section_sides);
            ImGui::SetNextItemWidth(cw);
            const bool sch = ImGui::SliderInt("##TubeNGonN", &sides, 3, 24, "%d");
            if (sch) op.tube_section_sides = static_cast<uint8_t>(std::clamp(sides, 3, 64));
            tube_drag("NGon Sides", sch);
            char vb[24];
            std::snprintf(vb, sizeof(vb), "%u", op.tube_section_sides);
            annotate_ui_item("N-Gon Sides", "Polygon side count", "slider_int", vb);
            ImGui::SameLine(0.0f, 4.0f);
            ImGui::SetNextItemWidth(cw);
            tube_drag("NGon Round", ImGui::SliderFloat("##TubeNGonR", &op.tube_section_round, 0.0f, 0.49f, "%.2f"));
            std::snprintf(vb, sizeof(vb), "%.2f", op.tube_section_round);
            annotate_ui_item("N-Gon Round", "Corner rounding", "slider_float", vb);
        }

        prop_row_label("Wall (mm)");
        {
            const bool wch = ImGui::DragFloat("##TubeWall", &op.tube_section_wall_mm, 0.2f, 0.0f, 40.0f, "%.2f");
            if (wch) op.tube_section_wall_mm = std::max(0.0f, op.tube_section_wall_mm);
            tube_drag("Hollow Wall", wch);
            char vb[24];
            std::snprintf(vb, sizeof(vb), "%.2f", op.tube_section_wall_mm);
            annotate_ui_item("Tube Wall (mm)", "Hollow pipe wall thickness (0=solid)", "drag_float", vb);
        }

        prop_row_label("Caps S / E");
        {
            const float cw = std::max(34.0f, (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f);
            int cap_s = static_cast<int>(op.tube_cap_start);
            int cap_e = static_cast<int>(op.tube_cap_end);
            const char* cap_items[] = {"Round", "Flat"};
            ImGui::SetNextItemWidth(cw);
            if (ImGui::Combo("##CapStartU", &cap_s, cap_items, 2)) {
                op.tube_cap_start = static_cast<uint8_t>(cap_s & 1);
                sync_document_to_engine("Cap Start", true, false);
            }
            annotate_ui_item("Tube Cap Start", "Start cap style", "combo", cap_items[cap_s & 1]);
            ImGui::SameLine(0.0f, 4.0f);
            ImGui::SetNextItemWidth(cw);
            if (ImGui::Combo("##CapEndU", &cap_e, cap_items, 2)) {
                op.tube_cap_end = static_cast<uint8_t>(cap_e & 1);
                sync_document_to_engine("Cap End", true, false);
            }
            annotate_ui_item("Tube Cap End", "End cap style", "combo", cap_items[cap_e & 1]);
        }

        prop_row_label("Structure");
        int smode = static_cast<int>(op.tube_struct_mode);
        const char* smode_items[] = {"Solid / Ribbed", "Coil Spring", "Wire Bundle", "Loft (3D Sections)"};
        if (ImGui::Combo("##TubeStruct", &smode, smode_items, 4)) {
            op.tube_struct_mode = static_cast<doc::TubeStructMode>(std::clamp(smode, 0, 3));
            if (op.tube_struct_mode == doc::TubeStructMode::Loft && op.tube_loft_stations.size() < 2u) {
                doc::ensure_default_loft_stations(op);
            }
            if (op.tube_struct_mode != doc::TubeStructMode::Loft) {
                sel_.loft_station_idx = -1;
                sel_.loft_vert_idx = -1;
                if (sel_.tube_sub_mode == doc::CurveEditSubMode::Sections) {
                    sel_.tube_sub_mode = doc::CurveEditSubMode::Whole;
                }
            }
            sync_document_to_engine("Tube Structure", true, false);
        }
        annotate_ui_item("Tube Structure", "Solid, Coil Spring, Wire Bundle or Loft 3D Sections", "combo", smode_items[std::clamp(smode, 0, 3)]);

        if (op.tube_struct_mode == doc::TubeStructMode::CoilSpring) {
            prop_row_label("Pitch / Wire");
            const float cw = std::max(34.0f, (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f);
            ImGui::SetNextItemWidth(cw);
            tube_drag("Coil Pitch", ImGui::DragFloat("##CoilPitch", &op.tube_coil_pitch_mm, 0.25f, 1.0f, 80.0f, "P:%.1f"));
            char vb[24];
            std::snprintf(vb, sizeof(vb), "%.2f", op.tube_coil_pitch_mm);
            annotate_ui_item("Coil Pitch (mm)", "Helical coil pitch", "drag_float", vb);
            ImGui::SameLine(0.0f, 4.0f);
            ImGui::SetNextItemWidth(cw);
            tube_drag("Coil Wire R", ImGui::DragFloat("##CoilWireR", &op.tube_coil_wire_r_mm, 0.1f, 0.2f, 25.0f, "R:%.2f"));
            std::snprintf(vb, sizeof(vb), "%.2f", op.tube_coil_wire_r_mm);
            annotate_ui_item("Coil Wire Radius (mm)", "Helical wire radius", "drag_float", vb);

            prop_row_label("Coil Ends");
            if (ImGui::Checkbox("Flat Ground Ends", &op.tube_coil_flat_ends)) {
                sync_document_to_engine("Coil Flat Ends", true, false);
            }
        } else if (op.tube_struct_mode == doc::TubeStructMode::WireBundle) {
            prop_row_label("Strands");
            int bcnt = static_cast<int>(op.tube_bundle_count);
            const bool bch = ImGui::SliderInt("##BundleN", &bcnt, 2, 24);
            if (bch) op.tube_bundle_count = static_cast<uint8_t>(std::clamp(bcnt, 2, 24));
            tube_drag("Bundle Strands", bch);
            char vb[24];
            std::snprintf(vb, sizeof(vb), "%u", op.tube_bundle_count);
            annotate_ui_item("Bundle Strands", "Number of strands in bundle", "slider_int", vb);

            prop_row_label("Layout");
            int blay = static_cast<int>(op.tube_bundle_layout);
            const char* blay_items[] = {"Ring", "Hex Core", "Steel Rope 7x7"};
            if (ImGui::Combo("##BundleLay", &blay, blay_items, 3)) {
                op.tube_bundle_layout = static_cast<uint8_t>(std::clamp(blay, 0, 2));
                sync_document_to_engine("Bundle Layout", true, false);
            }
            annotate_ui_item("Bundle Layout", "Strand cross-section arrangement", "combo", blay_items[std::clamp(blay, 0, 2)]);

            prop_row_label("Twist / Gap");
            const float cw = std::max(34.0f, (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f);
            ImGui::SetNextItemWidth(cw);
            tube_drag("Bundle Twist", ImGui::DragFloat("##BundleTw", &op.tube_bundle_twist_mm, 1.0f, -400.0f, 400.0f, "T:%.0f"));
            std::snprintf(vb, sizeof(vb), "%.1f", op.tube_bundle_twist_mm);
            annotate_ui_item("Bundle Twist (mm)", "Twist period in mm", "drag_float", vb);
            ImGui::SameLine(0.0f, 4.0f);
            ImGui::SetNextItemWidth(cw);
            tube_drag("Bundle Gap", ImGui::DragFloat("##BundleGap", &op.tube_bundle_gap_mm, 0.05f, 0.0f, 10.0f, "G:%.2f"));
            std::snprintf(vb, sizeof(vb), "%.2f", op.tube_bundle_gap_mm);
            annotate_ui_item("Bundle Gap (mm)", "Gap between strands", "drag_float", vb);

            if (op.tube_bundle_layout == 2u) {
                prop_row_label("7x7 Sub");
                ImGui::SetNextItemWidth(cw);
                tube_drag("Rope Sub-Twist", ImGui::DragFloat("##BundleSubTw", &op.tube_bundle_sub_twist_mm, 0.5f, -200.0f, 200.0f, "T:%.1f"));
                std::snprintf(vb, sizeof(vb), "%.1f", op.tube_bundle_sub_twist_mm);
                annotate_ui_item("Rope 7x7 Sub-Twist", "Sub-strand twist pitch", "drag_float", vb);
                ImGui::SameLine(0.0f, 4.0f);
                ImGui::SetNextItemWidth(cw);
                tube_drag("Rope Sub-Gap", ImGui::DragFloat("##BundleSubGap", &op.tube_bundle_sub_gap_mm, 0.02f, 0.0f, 4.0f, "G:%.3f"));
                std::snprintf(vb, sizeof(vb), "%.3f", op.tube_bundle_sub_gap_mm);
                annotate_ui_item("Rope 7x7 Sub-Gap", "Sub-strand gap", "drag_float", vb);
            }
        }
        ImGui::EndTable();
    }
    if (op.tube_struct_mode == doc::TubeStructMode::Loft) {
        if (op.tube_loft_stations.size() < 2u) doc::ensure_default_loft_stations(op);
        ImGui::Separator();
        ImGui::TextColored(ImVec4(0.98f, 0.78f, 0.34f, 1.0f),
                           "Loft 3D Sections (%zu / %u)",
                           op.tube_loft_stations.size(),
                           doc::kMaxLoftStations);
        const float sw3 = std::max(44.0f, (ImGui::GetContentRegionAvail().x - 8.0f) / 3.0f);
        auto draw_sub_btn = [&](const char* lbl, const char* id, doc::CurveEditSubMode m) {
            const bool active = (sel_.tube_sub_mode == m);
            if (active) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.86f, 0.45f, 0.14f, 1.0f));
            if (ImGui::Button(id, ImVec2(sw3, 21.0f))) set_tube_sub_mode(m);
            if (active) ImGui::PopStyleColor();
            annotate_ui_item(lbl, lbl, active ? "toggle_active" : "button");
        };
        draw_sub_btn("Loft Whole", "Whole##loftw", doc::CurveEditSubMode::Whole);
        ImGui::SameLine(0.0f, 4.0f);
        draw_sub_btn("Loft Spine", "Spine##lofts", doc::CurveEditSubMode::Spine);
        ImGui::SameLine(0.0f, 4.0f);
        draw_sub_btn("Loft Sections", "Sections##loftsec", doc::CurveEditSubMode::Sections);

        const bool can_add_st = op.tube_loft_stations.size() < doc::kMaxLoftStations;
        if (!can_add_st) ImGui::BeginDisabled();
        if (ImGui::SmallButton("+Section##loftadd")) {
            float u_ins = 0.5f;
            if (sel_.loft_station_idx >= 0 &&
                static_cast<size_t>(sel_.loft_station_idx + 1) < op.tube_loft_stations.size()) {
                u_ins = 0.5f * (op.tube_loft_stations[static_cast<size_t>(sel_.loft_station_idx)].u +
                                op.tube_loft_stations[static_cast<size_t>(sel_.loft_station_idx) + 1u].u);
            } else if (op.tube_loft_stations.size() >= 2u) {
                float best_gap = -1.0f;
                for (size_t i = 0u; i + 1u < op.tube_loft_stations.size(); ++i) {
                    const float g = op.tube_loft_stations[i + 1u].u - op.tube_loft_stations[i].u;
                    if (g > best_gap) {
                        best_gap = g;
                        u_ins = 0.5f * (op.tube_loft_stations[i].u + op.tube_loft_stations[i + 1u].u);
                    }
                }
            }
            const int32_t new_st = doc::insert_loft_station_sorted(op, u_ins);
            if (new_st >= 0) {
                sel_.tube_sub_mode = doc::CurveEditSubMode::Sections;
                sel_.curve_point_idx = -1;
                sel_.loft_station_idx = new_st;
                sel_.loft_vert_idx = -1;
                sync_document_to_engine("Add Loft Section", true, false);
            }
        }
        annotate_ui_item("+Section", "Insert interpolated loft station", "button");
        if (!can_add_st) ImGui::EndDisabled();
        ImGui::SameLine();
        const bool can_del_st = (op.tube_loft_stations.size() > 2u && sel_.loft_station_idx >= 0);
        if (!can_del_st) ImGui::BeginDisabled();
        if (ImGui::SmallButton("-Section##loftdel")) {
            op.tube_loft_stations.erase(op.tube_loft_stations.begin() + sel_.loft_station_idx);
            sel_.loft_station_idx = std::clamp(
                sel_.loft_station_idx, 0, static_cast<int32_t>(op.tube_loft_stations.size()) - 1);
            sel_.loft_vert_idx = -1;
            sync_document_to_engine("Delete Loft Section", true, false);
        }
        annotate_ui_item("-Section", "Delete selected loft station", "button");
        if (!can_del_st) ImGui::EndDisabled();

        for (size_t k = 0; k < op.tube_loft_stations.size(); ++k) {
            if (k > 0 && (k % 3u) != 0u) ImGui::SameLine(0.0f, 3.0f);
            char sb[32]{};
            std::snprintf(sb, sizeof(sb), "S%zu %.2f", k, op.tube_loft_stations[k].u);
            const bool is_cur = (static_cast<int32_t>(k) == sel_.loft_station_idx);
            if (is_cur) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.86f, 0.45f, 0.14f, 1.0f));
            if (ImGui::SmallButton(sb)) {
                set_selected_loft_station(static_cast<int32_t>(k));
            }
            if (is_cur) ImGui::PopStyleColor();
        }

        if (sel_.loft_station_idx >= 0 &&
            static_cast<size_t>(sel_.loft_station_idx) < op.tube_loft_stations.size()) {
            auto& st = op.tube_loft_stations[static_cast<size_t>(sel_.loft_station_idx)];
            if (begin_prop_table("##LoftStProps")) {
                prop_row_label("Pos u");
                tube_drag("Loft Pos u", ImGui::SliderFloat("##LoftU", &st.u, 0.0f, 1.0f, "%.3f"));
                if (ImGui::IsItemDeactivatedAfterEdit()) {
                    doc::normalize_loft_stations(op, &sel_.loft_station_idx);
                    sync_document_to_engine("Move Loft Station", false, false);
                }

                prop_row_label("Scale X / Y");
                const float cw = std::max(34.0f, (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f);
                ImGui::SetNextItemWidth(cw);
                const bool sxc = ImGui::DragFloat("##LoftSX", &st.scale_x, 0.02f, 0.05f, 10.0f, "X:%.2f");
                if (sxc) st.scale_x = std::clamp(st.scale_x, 0.05f, 10.0f);
                tube_drag("Loft Scale X", sxc);
                ImGui::SameLine(0.0f, 4.0f);
                ImGui::SetNextItemWidth(cw);
                const bool syc = ImGui::DragFloat("##LoftSY", &st.scale_y, 0.02f, 0.05f, 10.0f, "Y:%.2f");
                if (syc) st.scale_y = std::clamp(st.scale_y, 0.05f, 10.0f);
                tube_drag("Loft Scale Y", syc);

                prop_row_label("Roll (deg)");
                float roll_deg = st.roll_rad * (180.0f / 3.14159265f);
                const bool rch = ImGui::SliderFloat("##LoftRoll", &roll_deg, -180.0f, 180.0f, "%.1f");
                if (rch) st.roll_rad = roll_deg * (3.14159265f / 180.0f);
                tube_drag("Loft Roll", rch);

                prop_row_label("Corner Rnd");
                tube_drag("Loft Round", ImGui::SliderFloat("##LoftRnd", &st.round_v, 0.0f, 1.0f, "%.2f"));
                ImGui::EndTable();
            }

            auto stamp_shape = [&](const char* lbl, std::vector<std::array<float, 3>> shape) {
                st.verts = std::move(shape);
                sel_.loft_vert_idx = -1;
                sync_document_to_engine(lbl, true, false);
            };
            if (ImGui::SmallButton("Circle##ls")) {
                std::vector<std::array<float, 3>> v;
                for (int i = 0; i < 8; ++i) {
                    const float a = (6.28318530718f * float(i)) / 8.0f;
                    v.push_back({std::cos(a), std::sin(a), 0.18f});
                }
                stamp_shape("Loft Shape Circle", std::move(v));
            }
            ImGui::SameLine(0.0f, 3.0f);
            if (ImGui::SmallButton("Square##ls")) {
                stamp_shape("Loft Shape Square", {
                    {-1.0f, -1.0f, 0.15f}, {1.0f, -1.0f, 0.15f}, {1.0f, 1.0f, 0.15f}, {-1.0f, 1.0f, 0.15f}
                });
            }
            ImGui::SameLine(0.0f, 3.0f);
            if (ImGui::SmallButton("Hex##ls")) {
                std::vector<std::array<float, 3>> v;
                for (int i = 0; i < 6; ++i) {
                    const float a = (6.28318530718f * float(i)) / 6.0f;
                    v.push_back({std::cos(a), std::sin(a), 0.08f});
                }
                stamp_shape("Loft Shape Hex", std::move(v));
            }
            ImGui::SameLine(0.0f, 3.0f);
            if (ImGui::SmallButton("Airfoil##ls")) {
                stamp_shape("Loft Shape Airfoil", {
                    {1.15f, 0.0f, 0.06f}, {0.35f, 0.48f, 0.12f}, {-0.65f, 0.42f, 0.16f},
                    {-1.05f, 0.0f, 0.25f}, {-0.65f, -0.32f, 0.16f}, {0.35f, -0.22f, 0.12f}
                });
            }

            if (ImGui::SmallButton("Ring Pivot##lring")) {
                sel_.loft_vert_idx = -1;
                camera_dirty_ = true;
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (st.verts.size() >= doc::kMaxLoftVerts) ImGui::BeginDisabled();
            if (ImGui::SmallButton("+Vert##laddv")) {
                const size_t n = st.verts.size();
                const size_t i0 = (sel_.loft_vert_idx >= 0 && static_cast<size_t>(sel_.loft_vert_idx) < n)
                                    ? static_cast<size_t>(sel_.loft_vert_idx)
                                    : (n > 0u ? n - 1u : 0u);
                const size_t i1 = (i0 + 1u) % std::max<size_t>(n, 1u);
                if (n >= 3u) {
                    const auto& a = st.verts[i0];
                    const auto& b = st.verts[i1];
                    st.verts.insert(st.verts.begin() + static_cast<ptrdiff_t>(i0 + 1u),
                                    {0.5f * (a[0] + b[0]), 0.5f * (a[1] + b[1]), 0.5f * (a[2] + b[2])});
                    sel_.loft_vert_idx = static_cast<int32_t>(i0 + 1u);
                    sync_document_to_engine("Add Loft Vertex", true, false);
                }
            }
            if (st.verts.size() >= doc::kMaxLoftVerts) ImGui::EndDisabled();
            ImGui::SameLine(0.0f, 4.0f);
            const bool can_dv = (st.verts.size() > 3u && sel_.loft_vert_idx >= 0 &&
                                 static_cast<size_t>(sel_.loft_vert_idx) < st.verts.size());
            if (!can_dv) ImGui::BeginDisabled();
            if (ImGui::SmallButton("-Vert##ldelv")) {
                st.verts.erase(st.verts.begin() + sel_.loft_vert_idx);
                sel_.loft_vert_idx = std::clamp(
                    sel_.loft_vert_idx, 0, static_cast<int32_t>(st.verts.size()) - 1);
                sync_document_to_engine("Delete Loft Vertex", true, false);
            }
            if (!can_dv) ImGui::EndDisabled();

            for (size_t vi = 0; vi < st.verts.size(); ++vi) {
                if (vi > 0 && (vi % 5u) != 0u) ImGui::SameLine(0.0f, 3.0f);
                char vb[16]{};
                std::snprintf(vb, sizeof(vb), "v%zu##lv", vi);
                const bool vc = (static_cast<int32_t>(vi) == sel_.loft_vert_idx);
                if (vc) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.30f, 0.56f, 0.99f, 1.0f));
                if (ImGui::SmallButton(vb)) {
                    sel_.loft_vert_idx = static_cast<int32_t>(vi);
                    camera_dirty_ = true;
                }
                if (vc) ImGui::PopStyleColor();
            }

            if (sel_.loft_vert_idx >= 0 &&
                static_cast<size_t>(sel_.loft_vert_idx) < st.verts.size()) {
                auto& lv = st.verts[static_cast<size_t>(sel_.loft_vert_idx)];
                const float cw3 = std::max(34.0f, (ImGui::GetContentRegionAvail().x - 8.0f) / 3.0f);
                ImGui::SetNextItemWidth(cw3);
                tube_drag("Loft Vert X", ImGui::DragFloat("##lvx", &lv[0], 0.02f, -6.0f, 6.0f, "X:%.2f"));
                ImGui::SameLine(0.0f, 4.0f);
                ImGui::SetNextItemWidth(cw3);
                tube_drag("Loft Vert Y", ImGui::DragFloat("##lvy", &lv[1], 0.02f, -6.0f, 6.0f, "Y:%.2f"));
                ImGui::SameLine(0.0f, 4.0f);
                ImGui::SetNextItemWidth(cw3);
                tube_drag("Loft Vert Fillet", ImGui::DragFloat("##lvr", &lv[2], 0.01f, 0.0f, 0.45f, "R:%.2f"));
            }
        }
    }
    ImGui::PopID();
}

void StudioApp::draw_profile_editor_window() {
    if (!profile_editor_open_) return;

    auto* obj = doc::find_object(doc_, sel_.object_id);
    doc::GroupDef* grp = obj ? doc::find_group_by_cid(doc_, obj->cid) : nullptr;
    doc::CsgOpNode* op = grp ? doc::find_op_recursive(grp->ops, sel_.op_id) : nullptr;
    if (grp && (!op || !doc::is_curve_op_type(op->type))) {
        op = nullptr;
        for (auto& cand : grp->ops) {
            if (doc::is_curve_op_type(cand.type)) {
                op = &cand;
                break;
            }
        }
    }

    clamp_next_floating_window(top_chrome_h_, 26.0f, 610.0f, 640.0f);
    if (!ImGui::Begin("Profile & Segment Editor (Snap Grid)##ProfileEditorWindow", &profile_editor_open_)) {
        ImGui::End();
        return;
    }
    keep_current_floating_window_in_bounds(top_chrome_h_, 26.0f);

    if (!obj || !grp || !op) {
        ImGui::TextWrapped("Select an object with a Tube / Curve primitive (or create one below) to edit its 2D Cross-Section or Longitudinal Segment Profile.");
        if (grp && ImGui::Button("Add Corrugated Bellows Tube to Object", ImVec2(-1.0f, 28.0f))) {
            history_.begin_drag("Add Corrugated Tube", doc_, sel_);
            const uint32_t new_id = doc::add_op_to_group(doc_, *grp, "tube", "union");
            if (auto* created = doc::find_op_recursive(grp->ops, new_id)) {
                doc::apply_tube_preset(*created, 1);
                sel_.shape_mode = true;
                sel_.op_id = new_id;
                sel_.selected_op_ids = {new_id};
                op_sel_anchor_id_ = new_id;
            }
            history_.commit_drag(doc_, sel_);
            camera_dirty_ = true;
        }
        ImGui::End();
        return;
    }

    ImGui::Text("Target: %s / %s", obj->name.c_str(), op->name.c_str());
    ImGui::SameLine();
    static constexpr const char* kTubePresetTop[13] = {
        "0: Smooth Hydraulic", "1: Corrugated Bellows", "2: Tapered Hose", "3: Hollow Square Pipe",
        "4: Rail Tie (I-Beam)", "5: Hex Armored Conduit", "6: Coil Spring (Round)", "7: Die Spring (Square)",
        "8: Wire Bundle (7x)", "9: Parallel Bus (12x)",
        "10: Steel Wire Rope (7x7)", "11: Plumbing Pipe (Socket/Elbow)", "12: Flanged Manifold Pipe"
    };
    ImGui::SetNextItemWidth(205.0f);
    if (ImGui::BeginCombo("##TopPreset", "Quick Tube Preset...")) {
        for (int p = 0; p < 13; ++p) {
            if (ImGui::Selectable(kTubePresetTop[p], false)) {
                history_.begin_drag("Tube Preset", doc_, sel_);
                doc::apply_tube_preset(*op, p);
                history_.commit_drag(doc_, sel_);
                camera_dirty_ = true;
            }
        }
        ImGui::EndCombo();
    }

    // Common Snap Grid bar
    ImGui::Checkbox("Snap Grid (Shift bypass)", &prof_snap_grid_);
    ImGui::SameLine();
    const float steps[4] = {0.05f, 0.10f, 0.25f, 0.50f};
    const char* step_lbls[4] = {"0.05", "0.10", "0.25", "0.50"};
    for (int s = 0; s < 4; ++s) {
        ImGui::SameLine();
        const bool active = std::fabs(prof_grid_step_ - steps[s]) < 0.01f;
        if (active) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22f, 0.50f, 0.72f, 1.0f));
        if (ImGui::SmallButton(step_lbls[s])) {
            prof_grid_step_ = steps[s];
        }
        if (active) ImGui::PopStyleColor();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(78.0f);
    ImGui::SliderFloat("Zoom", &prof_canvas_zoom_, 0.5f, 2.5f, "%.2fx");

    auto snap_val = [&](float v, bool bypass) -> float {
        if (!prof_snap_grid_ || bypass || prof_grid_step_ <= 1e-4f) return v;
        return std::round(v / prof_grid_step_) * prof_grid_step_;
    };

    const bool tab_req_0 = (last_prof_tab_ != profile_editor_tab_ && profile_editor_tab_ == 0);
    const bool tab_req_1 = (last_prof_tab_ != profile_editor_tab_ && profile_editor_tab_ == 1);
    last_prof_tab_ = profile_editor_tab_;

    if (ImGui::BeginTabBar("##ProfileEditorTabBar")) {
        if (ImGui::BeginTabItem("Cross-Section (2D)", nullptr, tab_req_0 ? ImGuiTabItemFlags_SetSelected : 0)) {
            if (!tab_req_1) profile_editor_tab_ = 0;

            int sec_kind = static_cast<int>(op->tube_section);
            static constexpr const char* kSecKinds[5] = {
                "Circle", "Ellipse", "Rhombus", "N-Gon", "Custom 2D Loop(s)"
            };
            ImGui::SetNextItemWidth(165.0f);
            if (ImGui::Combo("Section##Ed", &sec_kind, kSecKinds, 5)) {
                history_.begin_drag("Section Kind", doc_, sel_);
                op->tube_section = static_cast<doc::TubeSectionKind>(std::clamp(sec_kind, 0, 4));
                if (op->tube_section == doc::TubeSectionKind::Custom2D && op->tube_section_verts.size() < 3) {
                    doc::apply_tube_section_preset(*op, 3);
                }
                history_.commit_drag(doc_, sel_);
                camera_dirty_ = true;
            }
            ImGui::SameLine();
            static constexpr const char* kSecPresets[8] = {
                "0: Circle", "1: Square (Rounded)", "2: Hollow Square Pipe", "3: Hex (6-Gon)",
                "4: Rail Tie (I-Beam)", "5: C-Channel", "6: Twin-Duct Hollow", "7: Rhombus"
            };
            ImGui::SetNextItemWidth(185.0f);
            if (ImGui::BeginCombo("##SecPresetCombo", "Section Preset...")) {
                for (int i = 0; i < 8; ++i) {
                    if (ImGui::Selectable(kSecPresets[i], false)) {
                        history_.begin_drag("Section Preset", doc_, sel_);
                        doc::apply_tube_section_preset(*op, i);
                        prof_edit_hole_idx_ = -1;
                        prof_sel_vert_idx_ = 0;
                        history_.commit_drag(doc_, sel_);
                        camera_dirty_ = true;
                    }
                }
                ImGui::EndCombo();
            }

            ImGui::SetNextItemWidth(120.0f);
            if (ImGui::DragFloat("Hollow Wall (mm)", &op->tube_section_wall_mm, 0.2f, 0.0f, 40.0f, "%.2f")) {
                op->tube_section_wall_mm = std::max(0.0f, op->tube_section_wall_mm);
                camera_dirty_ = true;
            }
            if (ImGui::IsItemActivated()) history_.begin_drag("Hollow Wall", doc_, sel_);
            if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);

            if (op->tube_section == doc::TubeSectionKind::NGon) {
                ImGui::SameLine();
                int ns = static_cast<int>(op->tube_section_sides);
                ImGui::SetNextItemWidth(90.0f);
                if (ImGui::SliderInt("Sides", &ns, 3, 24)) {
                    op->tube_section_sides = static_cast<uint8_t>(std::clamp(ns, 3, 64));
                    camera_dirty_ = true;
                }
                if (ImGui::IsItemActivated()) history_.begin_drag("Sides", doc_, sel_);
                if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(90.0f);
                if (ImGui::SliderFloat("Round", &op->tube_section_round, 0.0f, 0.49f, "%.2f")) {
                    camera_dirty_ = true;
                }
                if (ImGui::IsItemActivated()) history_.begin_drag("Round", doc_, sel_);
                if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
            } else if (op->tube_section != doc::TubeSectionKind::Custom2D &&
                       op->tube_section != doc::TubeSectionKind::Circle) {
                ImGui::SameLine();
                ImGui::SetNextItemWidth(110.0f);
                if (ImGui::SliderFloat("Aspect", &op->tube_section_aspect, 0.25f, 3.0f, "%.2f")) {
                    camera_dirty_ = true;
                }
                if (ImGui::IsItemActivated()) history_.begin_drag("Aspect", doc_, sel_);
                if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
            }

            bool open_s = (op->tube_cap_start != 0u);
            bool open_e = (op->tube_cap_end != 0u);
            if (ImGui::Checkbox("Flat Cap Start", &open_s)) {
                history_.begin_drag("Cap Start", doc_, sel_);
                op->tube_cap_start = open_s ? 1u : 0u;
                history_.commit_drag(doc_, sel_);
                camera_dirty_ = true;
            }
            ImGui::SameLine();
            if (ImGui::Checkbox("Flat Cap End", &open_e)) {
                history_.begin_drag("Cap End", doc_, sel_);
                op->tube_cap_end = open_e ? 1u : 0u;
                history_.commit_drag(doc_, sel_);
                camera_dirty_ = true;
            }

            // Loop selector for Custom2D
            if (op->tube_section_verts.size() < 3) {
                if (op->tube_section == doc::TubeSectionKind::Custom2D) {
                    doc::apply_tube_section_preset(*op, 3);
                }
            }
            ImGui::Separator();
            if (ImGui::Button("Outer Loop")) {
                prof_edit_hole_idx_ = -1;
                prof_sel_vert_idx_ = 0;
            }
            for (int h = 0; h < static_cast<int>(op->tube_section_holes.size()); ++h) {
                ImGui::SameLine();
                char hbuf[32];
                std::snprintf(hbuf, sizeof(hbuf), "Hole %d##EdH", h + 1);
                if (ImGui::Button(hbuf)) {
                    prof_edit_hole_idx_ = h;
                    prof_sel_vert_idx_ = 0;
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("+Hole")) {
                history_.begin_drag("Add Section Hole", doc_, sel_);
                op->tube_section = doc::TubeSectionKind::Custom2D;
                if (op->tube_section_verts.size() < 3) doc::apply_tube_section_preset(*op, 3);
                op->tube_section_holes.push_back({
                    {-0.35f, -0.35f, 0.05f}, {0.35f, -0.35f, 0.05f},
                    {0.35f, 0.35f, 0.05f}, {-0.35f, 0.35f, 0.05f}
                });
                prof_edit_hole_idx_ = static_cast<int>(op->tube_section_holes.size()) - 1;
                prof_sel_vert_idx_ = 0;
                history_.commit_drag(doc_, sel_);
                camera_dirty_ = true;
            }
            if (prof_edit_hole_idx_ >= 0 && prof_edit_hole_idx_ < static_cast<int>(op->tube_section_holes.size())) {
                ImGui::SameLine();
                if (ImGui::Button("-Hole")) {
                    history_.begin_drag("Remove Section Hole", doc_, sel_);
                    op->tube_section_holes.erase(op->tube_section_holes.begin() + prof_edit_hole_idx_);
                    prof_edit_hole_idx_ = -1;
                    prof_sel_vert_idx_ = 0;
                    history_.commit_drag(doc_, sel_);
                    camera_dirty_ = true;
                }
            }

            std::vector<std::array<float, 3>>* active_loop =
                (prof_edit_hole_idx_ >= 0 && prof_edit_hole_idx_ < static_cast<int>(op->tube_section_holes.size()))
                    ? &op->tube_section_holes[static_cast<size_t>(prof_edit_hole_idx_)]
                    : &op->tube_section_verts;

            ImGui::SameLine();
            if (ImGui::Button("Mirror X Sym") && active_loop && active_loop->size() >= 2) {
                history_.begin_drag("Mirror X Section", doc_, sel_);
                op->tube_section = doc::TubeSectionKind::Custom2D;
                std::vector<std::array<float, 3>> right_half;
                for (const auto& pt : *active_loop) {
                    if (pt[0] >= -1e-3f) right_half.push_back(pt);
                }
                if (right_half.size() >= 2) {
                    std::vector<std::array<float, 3>> rebuilt = right_half;
                    for (int k = static_cast<int>(right_half.size()) - 1; k >= 0; --k) {
                        auto mv = right_half[static_cast<size_t>(k)];
                        if (std::fabs(mv[0]) > 1e-3f) {
                            mv[0] = -mv[0];
                            rebuilt.push_back(mv);
                        }
                    }
                    if (rebuilt.size() >= 3) *active_loop = std::move(rebuilt);
                }
                history_.commit_drag(doc_, sel_);
                camera_dirty_ = true;
            }

            // Interactive Snap-Grid Canvas
            const ImVec2 canvas_sz(ImGui::GetContentRegionAvail().x, 285.0f);
            const ImVec2 p0 = ImGui::GetCursorScreenPos();
            const ImVec2 p1(p0.x + canvas_sz.x, p0.y + canvas_sz.y);
            ImGui::InvisibleButton("##SecSnapCanvas", canvas_sz);
            const bool hovered = ImGui::IsItemHovered();
            ImDrawList* dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled(p0, p1, IM_COL32(20, 23, 29, 255));
            dl->AddRect(p0, p1, IM_COL32(70, 80, 96, 255));
            dl->PushClipRect(p0, p1, true);

            const float half_dom = 1.55f / std::max(0.4f, prof_canvas_zoom_);
            const float px_per_unit = (std::min(canvas_sz.x, canvas_sz.y) * 0.5f) / half_dom;
            const ImVec2 ctr(p0.x + 0.5f * canvas_sz.x, p0.y + 0.5f * canvas_sz.y);
            auto to_scr = [&](float wx, float wy) -> ImVec2 {
                return ImVec2(ctr.x + wx * px_per_unit, ctr.y - wy * px_per_unit);
            };
            auto to_wld = [&](ImVec2 sp) -> std::array<float, 2> {
                return {(sp.x - ctr.x) / px_per_unit, -(sp.y - ctr.y) / px_per_unit};
            };

            if (hovered && ImGui::GetIO().MouseWheel != 0.0f) {
                prof_canvas_zoom_ = std::clamp(prof_canvas_zoom_ + ImGui::GetIO().MouseWheel * 0.1f, 0.5f, 2.5f);
            }

            // Grid lines
            const float gstep = std::max(0.05f, prof_grid_step_);
            const int g_max = static_cast<int>(std::ceil(half_dom * 2.0f / gstep));
            for (int gi = -g_max; gi <= g_max; ++gi) {
                const float v = static_cast<float>(gi) * gstep;
                const bool is_major = (gi % 4 == 0);
                const ImU32 col = (gi == 0) ? IM_COL32(100, 120, 150, 210)
                                            : (is_major ? IM_COL32(52, 60, 72, 180) : IM_COL32(34, 39, 48, 140));
                const ImVec2 vx0 = to_scr(v, -half_dom * 2.0f), vx1 = to_scr(v, half_dom * 2.0f);
                const ImVec2 hy0 = to_scr(-half_dom * 2.0f, v), hy1 = to_scr(half_dom * 2.0f, v);
                dl->AddLine(vx0, vx1, col, (gi == 0) ? 1.5f : 1.0f);
                dl->AddLine(hy0, hy1, col, (gi == 0) ? 1.5f : 1.0f);
            }
            dl->AddCircle(ctr, 1.0f * px_per_unit, IM_COL32(80, 105, 130, 120), 48, 1.0f);

            // Live cross-section outline preview
            if (op->tube_section == doc::TubeSectionKind::Custom2D && op->tube_section_verts.size() >= 3) {
                const auto cbr = doc::build_custom_loops_contour(op->tube_section_verts, op->tube_section_holes, 1.0, 1.0, false);
                for (const auto& s : cbr.segments) {
                    dl->AddLine(to_scr(s.ax, s.ay), to_scr(s.bx, s.by), IM_COL32(80, 225, 245, 255), 2.2f);
                }
            } else if (op->tube_section == doc::TubeSectionKind::Circle) {
                dl->AddCircle(ctr, px_per_unit, IM_COL32(80, 225, 245, 255), 64, 2.2f);
            } else if (op->tube_section == doc::TubeSectionKind::Ellipse) {
                const float asp = std::clamp(op->tube_section_aspect, 0.25f, 3.0f);
                for (int k = 0; k < 64; ++k) {
                    const float a0 = 6.2831853f * float(k) / 64.0f;
                    const float a1 = 6.2831853f * float(k + 1) / 64.0f;
                    dl->AddLine(to_scr(std::cos(a0) * asp, std::sin(a0)),
                                to_scr(std::cos(a1) * asp, std::sin(a1)),
                                IM_COL32(80, 225, 245, 255), 2.2f);
                }
            } else if (op->tube_section == doc::TubeSectionKind::Rhombus) {
                const float asp = std::clamp(op->tube_section_aspect, 0.25f, 3.0f);
                const ImVec2 rp[4] = {to_scr(asp, 0), to_scr(0, 1), to_scr(-asp, 0), to_scr(0, -1)};
                for (int k = 0; k < 4; ++k) dl->AddLine(rp[k], rp[(k + 1) & 3], IM_COL32(80, 225, 245, 255), 2.2f);
            } else if (op->tube_section == doc::TubeSectionKind::NGon) {
                const int n = std::clamp<int>(op->tube_section_sides, 3, 64);
                const float asp = std::clamp(op->tube_section_aspect, 0.25f, 3.0f);
                const float rnd = std::clamp(op->tube_section_round, 0.0f, 0.49f);
                std::vector<std::array<float, 3>> nverts;
                nverts.reserve(static_cast<size_t>(n));
                const float ang_off = (n == 4) ? 0.78539816f : 0.0f;
                for (int k = 0; k < n; ++k) {
                    const float a = ang_off + 6.2831853f * float(k) / float(n);
                    nverts.push_back({std::cos(a), std::sin(a), rnd});
                }
                const auto ng = doc::build_custom_loops_contour(nverts, {}, asp, 1.0, false);
                for (const auto& s : ng.segments) {
                    dl->AddLine(to_scr(s.ax, s.ay), to_scr(s.bx, s.by), IM_COL32(80, 225, 245, 255), 2.2f);
                }
            }

            // Draw control cage + vertices for Custom2D loops
            auto draw_loop_pts = [&](const std::vector<std::array<float, 3>>& loop, bool is_active) {
                for (size_t i = 0; i < loop.size(); ++i) {
                    const ImVec2 a = to_scr(loop[i][0], loop[i][1]);
                    const ImVec2 b = to_scr(loop[(i + 1u) % loop.size()][0], loop[(i + 1u) % loop.size()][1]);
                    dl->AddLine(a, b, is_active ? IM_COL32(255, 200, 90, 130) : IM_COL32(110, 140, 180, 95), 1.0f);
                }
                for (size_t i = 0; i < loop.size(); ++i) {
                    const ImVec2 pt = to_scr(loop[i][0], loop[i][1]);
                    const bool is_sel = is_active && (static_cast<int>(i) == prof_sel_vert_idx_);
                    const ImU32 vc = is_sel ? IM_COL32(255, 95, 180, 255)
                                            : (is_active ? IM_COL32(255, 210, 70, 255) : IM_COL32(120, 175, 255, 210));
                    dl->AddCircleFilled(pt, is_sel ? 6.5f : 5.0f, vc);
                }
            };
            if (!op->tube_section_verts.empty()) draw_loop_pts(op->tube_section_verts, prof_edit_hole_idx_ == -1);
            for (int h = 0; h < static_cast<int>(op->tube_section_holes.size()); ++h) {
                draw_loop_pts(op->tube_section_holes[static_cast<size_t>(h)], prof_edit_hole_idx_ == h);
            }

            // Mouse editing on active loop
            if (active_loop) {
                const auto& io = ImGui::GetIO();
                int hit_v = -1;
                float best_d2 = 144.0f;
                for (int i = 0; i < static_cast<int>(active_loop->size()); ++i) {
                    const ImVec2 sp = to_scr((*active_loop)[static_cast<size_t>(i)][0],
                                             (*active_loop)[static_cast<size_t>(i)][1]);
                    const float dx = io.MousePos.x - sp.x, dy = io.MousePos.y - sp.y;
                    const float d2 = dx * dx + dy * dy;
                    if (d2 < best_d2) {
                        best_d2 = d2;
                        hit_v = i;
                    }
                }
                if (hovered && ImGui::IsMouseClicked(0)) {
                    if (hit_v >= 0) {
                        prof_sel_vert_idx_ = hit_v;
                        prof_dragging_ = true;
                        history_.begin_drag("Drag Section Vertex", doc_, sel_);
                        op->tube_section = doc::TubeSectionKind::Custom2D;
                    } else if (io.KeyCtrl && active_loop->size() >= 3) {
                        const auto w = to_wld(io.MousePos);
                        const float nx = std::clamp(snap_val(w[0], io.KeyShift), -1.5f, 1.5f);
                        const float ny = std::clamp(snap_val(w[1], io.KeyShift), -1.5f, 1.5f);
                        size_t best_edge = 0;
                        float min_ed2 = 1e9f;
                        for (size_t e = 0; e < active_loop->size(); ++e) {
                            const auto& a = (*active_loop)[e];
                            const auto& b = (*active_loop)[(e + 1u) % active_loop->size()];
                            const float mx = 0.5f * (a[0] + b[0]), my = 0.5f * (a[1] + b[1]);
                            const float d2 = (nx - mx) * (nx - mx) + (ny - my) * (ny - my);
                            if (d2 < min_ed2) { min_ed2 = d2; best_edge = e; }
                        }
                        history_.begin_drag("Insert Section Vertex", doc_, sel_);
                        op->tube_section = doc::TubeSectionKind::Custom2D;
                        active_loop->insert(active_loop->begin() + static_cast<ptrdiff_t>(best_edge + 1u), {nx, ny, 0.04f});
                        prof_sel_vert_idx_ = static_cast<int>(best_edge + 1u);
                        prof_dragging_ = true;
                        camera_dirty_ = true;
                    }
                }
                if (prof_dragging_ && ImGui::IsMouseDown(0) &&
                    prof_sel_vert_idx_ >= 0 && prof_sel_vert_idx_ < static_cast<int>(active_loop->size())) {
                    const auto w = to_wld(io.MousePos);
                    auto& v = (*active_loop)[static_cast<size_t>(prof_sel_vert_idx_)];
                    v[0] = std::clamp(snap_val(w[0], io.KeyShift), -1.5f, 1.5f);
                    v[1] = std::clamp(snap_val(w[1], io.KeyShift), -1.5f, 1.5f);
                    camera_dirty_ = true;
                }
                if (prof_dragging_ && !ImGui::IsMouseDown(0)) {
                    prof_dragging_ = false;
                    history_.commit_drag(doc_, sel_);
                }
                if (hovered && ImGui::IsMouseClicked(1) && hit_v >= 0 && active_loop->size() > 3) {
                    history_.begin_drag("Delete Section Vertex", doc_, sel_);
                    op->tube_section = doc::TubeSectionKind::Custom2D;
                    active_loop->erase(active_loop->begin() + hit_v);
                    prof_sel_vert_idx_ = std::min(prof_sel_vert_idx_, static_cast<int>(active_loop->size()) - 1);
                    history_.commit_drag(doc_, sel_);
                    camera_dirty_ = true;
                }
            }
            dl->PopClipRect();
            ImGui::TextDisabled("LMB drag vertex | Ctrl+LMB insert on edge | RMB delete | Wheel zoom | Shift no-snap");

            if (active_loop && !active_loop->empty()) {
                prof_sel_vert_idx_ = std::clamp(prof_sel_vert_idx_, 0, static_cast<int>(active_loop->size()) - 1);
                auto& sv = (*active_loop)[static_cast<size_t>(prof_sel_vert_idx_)];
                ImGui::SetNextItemWidth(100.0f);
                if (ImGui::DragFloat("Vert X", &sv[0], 0.01f, -1.5f, 1.5f, "%.3f")) {
                    op->tube_section = doc::TubeSectionKind::Custom2D;
                    camera_dirty_ = true;
                }
                if (ImGui::IsItemActivated()) history_.begin_drag("Vert X", doc_, sel_);
                if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(100.0f);
                if (ImGui::DragFloat("Vert Y", &sv[1], 0.01f, -1.5f, 1.5f, "%.3f")) {
                    op->tube_section = doc::TubeSectionKind::Custom2D;
                    camera_dirty_ = true;
                }
                if (ImGui::IsItemActivated()) history_.begin_drag("Vert Y", doc_, sel_);
                if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(100.0f);
                if (ImGui::DragFloat("Fillet v_r", &sv[2], 0.005f, 0.0f, 0.45f, "%.3f")) {
                    op->tube_section = doc::TubeSectionKind::Custom2D;
                    camera_dirty_ = true;
                }
                if (ImGui::IsItemActivated()) history_.begin_drag("Vert Fillet", doc_, sel_);
                if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
            }
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Segment & Structure", nullptr, tab_req_1 ? ImGuiTabItemFlags_SetSelected : 0)) {
            if (!tab_req_0) profile_editor_tab_ = 1;

            int smode = static_cast<int>(op->tube_struct_mode);
            const char* smodes[] = {"Solid / Ribbed", "Coil Spring", "Wire Bundle", "Loft (3D Sections)"};
            ImGui::SetNextItemWidth(180.0f);
            if (ImGui::Combo("Structure##SegEd", &smode, smodes, 4)) {
                history_.begin_drag("Structure Mode", doc_, sel_);
                op->tube_struct_mode = static_cast<doc::TubeStructMode>(std::clamp(smode, 0, 3));
                if (op->tube_struct_mode == doc::TubeStructMode::Loft && op->tube_loft_stations.size() < 2u) {
                    doc::ensure_default_loft_stations(*op);
                }
                history_.commit_drag(doc_, sel_);
                camera_dirty_ = true;
            }
            if (op->tube_struct_mode == doc::TubeStructMode::Loft) {
                ImGui::SameLine();
                if (ImGui::Button("Edit Sections in Viewport##EdLoftSec")) {
                    set_shape_mode(true);
                    set_tube_sub_mode(doc::CurveEditSubMode::Sections);
                }
                ImGui::SameLine();
                if (ImGui::Button("+Section##EdLoftAdd")) {
                    const int32_t ns = doc::insert_loft_station_sorted(*op, 0.5f);
                    if (ns >= 0) {
                        set_shape_mode(true);
                        sel_.tube_sub_mode = doc::CurveEditSubMode::Sections;
                        sel_.loft_station_idx = ns;
                        sel_.loft_vert_idx = -1;
                        sync_document_to_engine("Add Loft Section", true, false);
                    }
                }
            }

            if (op->tube_struct_mode == doc::TubeStructMode::Solid) {
                ImGui::SameLine();
                static constexpr const char* kSegPresets[8] = {
                    "0: Smooth (None)", "1: Smooth Bellows", "2: Accordion Bellows", "3: Cooling Fins",
                    "4: Ball Armor", "5: Stepped Bayonet", "6: O-Ring Grooves", "7: Dovetail Ribs"
                };
                ImGui::SetNextItemWidth(195.0f);
                if (ImGui::BeginCombo("##SegPre", "Segment Preset...")) {
                    for (int p = 0; p < 8; ++p) {
                        if (ImGui::Selectable(kSegPresets[p], false)) {
                            history_.begin_drag("Segment Preset", doc_, sel_);
                            doc::apply_tube_segment_preset(*op, p);
                            seg_sel_vert_idx_ = 0;
                            history_.commit_drag(doc_, sel_);
                            camera_dirty_ = true;
                        }
                    }
                    ImGui::EndCombo();
                }

                if (ImGui::Checkbox("Corrugated Ribs##SegEd", &op->tube_corrugation.enabled)) {
                    history_.begin_drag("Toggle Ribs", doc_, sel_);
                    history_.commit_drag(doc_, sel_);
                    camera_dirty_ = true;
                }
                ImGui::SameLine();
                int rstyle = static_cast<int>(op->tube_corrugation.style);
                const char* rstyles[] = {"SmoothWave", "BellowsTrap", "SharpFin", "CustomProfile"};
                ImGui::SetNextItemWidth(135.0f);
                if (ImGui::Combo("Rib Style##SegEd", &rstyle, rstyles, 4)) {
                    history_.begin_drag("Rib Style", doc_, sel_);
                    op->tube_corrugation.style = static_cast<doc::TubeRibStyle>(std::clamp(rstyle, 0, 3));
                    if (op->tube_corrugation.style == doc::TubeRibStyle::CustomProfile &&
                        op->tube_segment_profile.size() < 3) {
                        doc::apply_tube_segment_preset(*op, 4);
                    }
                    history_.commit_drag(doc_, sel_);
                    camera_dirty_ = true;
                }
                ImGui::SetNextItemWidth(115.0f);
                if (ImGui::DragFloat("Period (mm)", &op->tube_corrugation.period_mm, 0.25f, 1.0f, 100.0f, "%.2f")) camera_dirty_ = true;
                if (ImGui::IsItemActivated()) history_.begin_drag("Rib Period", doc_, sel_);
                if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(115.0f);
                if (ImGui::DragFloat("Amp (mm)", &op->tube_corrugation.amp_mm, 0.1f, 0.0f, 25.0f, "%.2f")) camera_dirty_ = true;
                if (ImGui::IsItemActivated()) history_.begin_drag("Rib Amp", doc_, sel_);
                if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(100.0f);
                if (ImGui::SliderFloat("Phase", &op->tube_corrugation.phase_rad, -3.1416f, 3.1416f, "%.2f")) camera_dirty_ = true;
                if (ImGui::IsItemActivated()) history_.begin_drag("Rib Phase", doc_, sel_);
                if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);

                if (op->tube_segment_profile.size() < 3) {
                    doc::apply_tube_segment_preset(*op, 4);
                }

                // Periodic [0,1] + [-0.5,1.5] ghost canvas
                const ImVec2 sc_sz(ImGui::GetContentRegionAvail().x, 240.0f);
                const ImVec2 sp0 = ImGui::GetCursorScreenPos();
                const ImVec2 sp1(sp0.x + sc_sz.x, sp0.y + sc_sz.y);
                ImGui::InvisibleButton("##SegUnitCanvas", sc_sz);
                const bool s_hov = ImGui::IsItemHovered();
                ImDrawList* dl = ImGui::GetWindowDrawList();
                dl->AddRectFilled(sp0, sp1, IM_COL32(20, 23, 29, 255));
                dl->AddRect(sp0, sp1, IM_COL32(70, 80, 96, 255));
                dl->PushClipRect(sp0, sp1, true);

                // Map t in [-0.5, 1.5] -> X, y in [-1.2, 1.2] -> Y
                auto seg_to_scr = [&](float t, float y) -> ImVec2 {
                    const float u = (t + 0.5f) * 0.5f;
                    const float v = (1.2f - y) / 2.4f;
                    return ImVec2(sp0.x + u * sc_sz.x, sp0.y + v * sc_sz.y);
                };
                auto scr_to_seg = [&](ImVec2 mp) -> std::array<float, 2> {
                    const float t = ((mp.x - sp0.x) / std::max(1.0f, sc_sz.x)) * 2.0f - 0.5f;
                    const float y = 1.2f - ((mp.y - sp0.y) / std::max(1.0f, sc_sz.y)) * 2.4f;
                    return {t, y};
                };

                // Shade active unit cell [0,1]
                dl->AddRectFilled(seg_to_scr(0.0f, 1.2f), seg_to_scr(1.0f, -1.2f), IM_COL32(34, 42, 54, 150));
                const float gstep_s = std::max(0.05f, prof_grid_step_);
                for (float gt = -0.5f; gt <= 1.501f; gt += gstep_s) {
                    dl->AddLine(seg_to_scr(gt, -1.2f), seg_to_scr(gt, 1.2f), IM_COL32(45, 52, 65, 130), 1.0f);
                }
                for (float gy = -1.0f; gy <= 1.001f; gy += gstep_s) {
                    dl->AddLine(seg_to_scr(-0.5f, gy), seg_to_scr(1.5f, gy),
                                (std::fabs(gy) < 0.01f) ? IM_COL32(110, 125, 145, 200) : IM_COL32(45, 52, 65, 130), 1.0f);
                }
                dl->AddLine(seg_to_scr(0.0f, -1.2f), seg_to_scr(0.0f, 1.2f), IM_COL32(240, 180, 60, 210), 1.6f);
                dl->AddLine(seg_to_scr(1.0f, -1.2f), seg_to_scr(1.0f, 1.2f), IM_COL32(240, 180, 60, 210), 1.6f);

                const auto psegs = doc::build_periodic_segment_profile(op->tube_segment_profile);
                for (const auto& s : psegs) {
                    const bool in_cell = (0.5f * (s.ax + s.bx) >= 0.0f && 0.5f * (s.ax + s.bx) <= 1.0f);
                    dl->AddLine(seg_to_scr(s.ax, s.ay), seg_to_scr(s.bx, s.by),
                                in_cell ? IM_COL32(90, 235, 195, 255) : IM_COL32(80, 145, 140, 140),
                                in_cell ? 2.4f : 1.5f);
                }

                auto& prof = op->tube_segment_profile;
                for (int i = 0; i < static_cast<int>(prof.size()); ++i) {
                    const ImVec2 cp = seg_to_scr(prof[static_cast<size_t>(i)][0], prof[static_cast<size_t>(i)][1]);
                    const bool is_sel = (i == seg_sel_vert_idx_);
                    dl->AddCircleFilled(cp, is_sel ? 6.5f : 5.0f,
                                        is_sel ? IM_COL32(255, 95, 180, 255) : IM_COL32(255, 210, 70, 255));
                }

                const auto& io = ImGui::GetIO();
                int hit_sp = -1;
                float best_sd2 = 144.0f;
                for (int i = 0; i < static_cast<int>(prof.size()); ++i) {
                    const ImVec2 cp = seg_to_scr(prof[static_cast<size_t>(i)][0], prof[static_cast<size_t>(i)][1]);
                    const float dx = io.MousePos.x - cp.x, dy = io.MousePos.y - cp.y;
                    if (dx * dx + dy * dy < best_sd2) { best_sd2 = dx * dx + dy * dy; hit_sp = i; }
                }
                if (s_hov && ImGui::IsMouseClicked(0)) {
                    if (hit_sp >= 0) {
                        seg_sel_vert_idx_ = hit_sp;
                        prof_dragging_ = true;
                        history_.begin_drag("Drag Segment Vertex", doc_, sel_);
                        op->tube_corrugation.enabled = true;
                        op->tube_corrugation.style = doc::TubeRibStyle::CustomProfile;
                    } else if (io.KeyCtrl) {
                        const auto sg = scr_to_seg(io.MousePos);
                        const float nt = std::clamp(snap_val(sg[0], io.KeyShift), 0.0f, 1.0f);
                        const float ny = std::clamp(snap_val(sg[1], io.KeyShift), -1.0f, 1.0f);
                        history_.begin_drag("Insert Segment Point", doc_, sel_);
                        op->tube_corrugation.enabled = true;
                        op->tube_corrugation.style = doc::TubeRibStyle::CustomProfile;
                        auto it = std::upper_bound(prof.begin(), prof.end(), nt,
                                                   [](float val, const std::array<float, 3>& a) { return val < a[0]; });
                        seg_sel_vert_idx_ = static_cast<int>(it - prof.begin());
                        prof.insert(it, {nt, ny, 0.06f});
                        prof_dragging_ = true;
                        camera_dirty_ = true;
                    }
                }
                if (prof_dragging_ && ImGui::IsMouseDown(0) &&
                    seg_sel_vert_idx_ >= 0 && seg_sel_vert_idx_ < static_cast<int>(prof.size())) {
                    const auto sg = scr_to_seg(io.MousePos);
                    auto& pv = prof[static_cast<size_t>(seg_sel_vert_idx_)];
                    pv[0] = std::clamp(snap_val(sg[0], io.KeyShift), 0.0f, 1.0f);
                    pv[1] = std::clamp(snap_val(sg[1], io.KeyShift), -1.0f, 1.0f);
                    camera_dirty_ = true;
                }
                if (prof_dragging_ && !ImGui::IsMouseDown(0)) {
                    prof_dragging_ = false;
                    history_.commit_drag(doc_, sel_);
                }
                if (s_hov && ImGui::IsMouseClicked(1) && hit_sp >= 0 && prof.size() > 3) {
                    history_.begin_drag("Delete Segment Point", doc_, sel_);
                    prof.erase(prof.begin() + hit_sp);
                    seg_sel_vert_idx_ = std::min(seg_sel_vert_idx_, static_cast<int>(prof.size()) - 1);
                    history_.commit_drag(doc_, sel_);
                    camera_dirty_ = true;
                }
                dl->PopClipRect();
                ImGui::TextDisabled("Unit cell t in [0,1] (gold seams) + periodic ghosts | Ctrl+LMB insert | RMB delete");

                if (!prof.empty()) {
                    seg_sel_vert_idx_ = std::clamp(seg_sel_vert_idx_, 0, static_cast<int>(prof.size()) - 1);
                    auto& sp = prof[static_cast<size_t>(seg_sel_vert_idx_)];
                    ImGui::SetNextItemWidth(95.0f);
                    if (ImGui::DragFloat("t##SegT", &sp[0], 0.01f, 0.0f, 1.0f, "%.3f")) {
                        op->tube_corrugation.enabled = true;
                        op->tube_corrugation.style = doc::TubeRibStyle::CustomProfile;
                        camera_dirty_ = true;
                    }
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(95.0f);
                    if (ImGui::DragFloat("y##SegY", &sp[1], 0.01f, -1.0f, 1.0f, "%.3f")) {
                        op->tube_corrugation.enabled = true;
                        op->tube_corrugation.style = doc::TubeRibStyle::CustomProfile;
                        camera_dirty_ = true;
                    }
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(95.0f);
                    if (ImGui::DragFloat("v_r##SegR", &sp[2], 0.005f, 0.0f, 0.35f, "%.3f")) {
                        op->tube_corrugation.enabled = true;
                        op->tube_corrugation.style = doc::TubeRibStyle::CustomProfile;
                        camera_dirty_ = true;
                    }
                }
            } else if (op->tube_struct_mode == doc::TubeStructMode::CoilSpring) {
                if (ImGui::DragFloat("Coil Pitch (mm)##Ed", &op->tube_coil_pitch_mm, 0.25f, 1.0f, 80.0f, "%.2f")) camera_dirty_ = true;
                if (ImGui::DragFloat("Wire Radius (mm)##Ed", &op->tube_coil_wire_r_mm, 0.1f, 0.2f, 25.0f, "%.2f")) camera_dirty_ = true;
                if (ImGui::Checkbox("Flat Ground Ends##Ed", &op->tube_coil_flat_ends)) camera_dirty_ = true;
            } else if (op->tube_struct_mode == doc::TubeStructMode::WireBundle) {
                int bc = static_cast<int>(op->tube_bundle_count);
                if (ImGui::SliderInt("Strands##Ed", &bc, 2, 24)) {
                    op->tube_bundle_count = static_cast<uint8_t>(std::clamp(bc, 2, 24));
                    camera_dirty_ = true;
                }
                int bl = static_cast<int>(op->tube_bundle_layout);
                const char* bl_items[] = {"Ring", "Hex Core", "Steel Rope 7x7"};
                if (ImGui::Combo("Layout##Ed", &bl, bl_items, 3)) {
                    op->tube_bundle_layout = static_cast<uint8_t>(std::clamp(bl, 0, 2));
                    camera_dirty_ = true;
                }
                if (ImGui::DragFloat("Twist Period (mm)##Ed", &op->tube_bundle_twist_mm, 1.0f, -400.0f, 400.0f, "%.1f")) camera_dirty_ = true;
                if (ImGui::DragFloat("Strand Gap (mm)##Ed", &op->tube_bundle_gap_mm, 0.05f, 0.0f, 10.0f, "%.2f")) camera_dirty_ = true;
                if (op->tube_bundle_layout == 2u) {
                    if (ImGui::DragFloat("Sub-Twist (mm)##Ed", &op->tube_bundle_sub_twist_mm, 0.5f, -200.0f, 200.0f, "%.1f")) camera_dirty_ = true;
                    if (ImGui::DragFloat("Sub-Gap (mm)##Ed", &op->tube_bundle_sub_gap_mm, 0.02f, 0.0f, 4.0f, "%.3f")) camera_dirty_ = true;
                }
            }
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::End();
}

void StudioApp::draw_curve_inspector(doc::CsgOpNode& op) {
    ImGui::Separator();
    ImGui::TextColored(ImVec4(0.45f, 0.85f, 1.0f, 1.0f),
                       "Curve Path (%zu / %u pts)",
                       op.curve_points.size(),
                       doc::kMaxCurvePoints);

    auto drag_commit = [&](const char* lbl, bool chg) {
        if (ImGui::IsItemActivated()) history_.begin_drag(lbl, doc_, sel_);
        if (chg) sync_document_to_engine("", false, false);
        if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
    };

    bool is_3d = op.curve_is_3d;
    if (ImGui::Checkbox("3D Free##curve3d", &is_3d)) {
        op.curve_is_3d = is_3d;
        if (!is_3d && !op.curve_points.empty()) {
            const float z0 = op.curve_points[0].pos[2];
            for (auto& cp : op.curve_points) {
                cp.pos[2] = z0;
                cp.handle_in[2] = 0.0f;
                cp.handle_out[2] = 0.0f;
            }
        }
        sync_document_to_engine("Toggle Curve 2D/3D", true, false);
    }
    ImGui::SameLine();
    bool closed = op.closed;
    if (ImGui::Checkbox("Closed##curveclosed", &closed)) {
        op.closed = closed;
        op.has_closed = closed;
        sync_document_to_engine("Toggle Curve Closed", true, false);
    }

    if (begin_prop_table("##CurvePathTbl")) {
        prop_row_label("Interp");
        int interp_i = static_cast<int>(op.curve_mode);
        if (ImGui::Combo("##curveinterp", &interp_i, "BezierCubic\0PipePath\0CatmullRom\0Polyline\0")) {
            op.curve_mode = static_cast<doc::CurveInterpMode>(std::clamp(interp_i, 0, 3));
            sync_document_to_engine("Curve Interpolation", true, false);
        }

        prop_row_label("Size Mode");
        int sz_i = static_cast<int>(op.tube_size_mode);
        if (ImGui::Combo("##tubeszm", &sz_i, "Variable\0Uniform\0LinearTaper\0")) {
            op.tube_size_mode = static_cast<doc::TubeSizeMode>(std::clamp(sz_i, 0, 2));
            sync_document_to_engine("Tube Size Mode", true, false);
        }

        if (op.curve_mode == doc::CurveInterpMode::PipePath) {
            prop_row_label("Fillet (mm)");
            drag_commit("Pipe Fillet", ImGui::SliderFloat("##pipef", &op.pipe_fillet_mm, 0.5f, 80.0f, "%.1f"));
            prop_row_label("Auto Joints");
            if (ImGui::Checkbox("Plumbing Fittings##pipeaj", &op.pipe_auto_joints)) {
                sync_document_to_engine("Toggle Plumbing Auto-Joints", true, false);
            }
            if (op.pipe_auto_joints) {
                prop_row_label("Joint Kind");
                int pjk = static_cast<int>(op.pipe_joint_kind);
                if (ImGui::Combo("##pipejk", &pjk,
                                 "None\0SocketBell\0CouplingCollar\0ElbowFitting\0UnionHexNut\0FlangeBolted\0TeeStub\0")) {
                    op.pipe_joint_kind = static_cast<doc::PipeJointKind>(std::clamp(pjk, 0, 6));
                    sync_document_to_engine("Plumbing Joint Kind", true, false);
                }
                prop_row_label("J Scale / Mat");
                const float cw = std::max(34.0f, (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f);
                ImGui::SetNextItemWidth(cw);
                drag_commit("Joint Scale", ImGui::SliderFloat("##pipejsc", &op.pipe_joint_scale, 1.05f, 2.2f, "x%.2f"));
                ImGui::SameLine(0.0f, 4.0f);
                ImGui::SetNextItemWidth(cw);
                if (ImGui::SliderInt("##pipejmat", &op.pipe_joint_material, -1, 31, "M%d")) {
                    sync_document_to_engine("Plumbing Joint Material", true, false);
                }
            }
        }
        ImGui::EndTable();
    }

    if (ImGui::TreeNode("Profile & Bulge##tubeprof")) {
        drag_commit("Taper Start", ImGui::SliderFloat("Taper Start", &op.tube_profile.taper_start, 0.05f, 3.0f, "%.2f"));
        drag_commit("Taper End", ImGui::SliderFloat("Taper End", &op.tube_profile.taper_end, 0.05f, 3.0f, "%.2f"));
        drag_commit("Taper Len S", ImGui::SliderFloat("Len Start u", &op.tube_profile.taper_len_start_u, 0.0f, 1.0f, "%.2f"));
        drag_commit("Taper Len E", ImGui::SliderFloat("Len End u", &op.tube_profile.taper_len_end_u, 0.0f, 1.0f, "%.2f"));
        drag_commit("Bulge Amp", ImGui::SliderFloat("Bulge Amp (mm)", &op.tube_profile.bulge_amp_mm, -10.0f, 30.0f, "%.2f"));
        drag_commit("Bulge Pos", ImGui::SliderFloat("Bulge u", &op.tube_profile.bulge_pos_u, 0.0f, 1.0f, "%.2f"));
        drag_commit("Bulge Width", ImGui::SliderFloat("Bulge Width u", &op.tube_profile.bulge_width_u, 0.05f, 0.8f, "%.2f"));
        ImGui::TreePop();
    }

    if (ImGui::TreeNode("Corrugation (Bellows)##tubecorr")) {
        if (ImGui::Checkbox("Enable##corren", &op.tube_corrugation.enabled)) {
            sync_document_to_engine("Toggle Corrugation", true, false);
        }
        int r_st = static_cast<int>(op.tube_corrugation.style);
        if (ImGui::Combo("Style##corrst", &r_st, "SmoothWave\0BellowsTrap\0SharpFin\0CustomProfile\0")) {
            op.tube_corrugation.style = static_cast<doc::TubeRibStyle>(std::clamp(r_st, 0, 3));
            if (op.tube_corrugation.style == doc::TubeRibStyle::CustomProfile && op.tube_segment_profile.size() < 2u) {
                doc::apply_tube_segment_preset(op, 4);
            }
            sync_document_to_engine("Corrugation Style", true, false);
        }
        drag_commit("Rib Period", ImGui::SliderFloat("Period (mm)", &op.tube_corrugation.period_mm, 0.8f, 40.0f, "%.2f"));
        drag_commit("Rib Amp", ImGui::SliderFloat("Amp (mm)", &op.tube_corrugation.amp_mm, 0.05f, 15.0f, "%.2f"));
        drag_commit("Crest Duty", ImGui::SliderFloat("Crest Duty", &op.tube_corrugation.crest_duty, 0.12f, 0.88f, "%.2f"));
        drag_commit("Rib Phase", ImGui::SliderFloat("Phase (rad)", &op.tube_corrugation.phase_rad, -3.1416f, 3.1416f, "%.2f"));
        if (ImGui::Checkbox("Smooth Joints##corrsj", &op.tube_corrugation.smooth_joints)) {
            sync_document_to_engine("Corrugation Joints", true, false);
        }
        ImGui::TreePop();
    }

    if (ImGui::TreeNode("Fittings##tubefit")) {
        auto add_fit = [&](const char* lbl, doc::TubeFittingKind k, float u) {
            if (ImGui::SmallButton(lbl)) {
                doc::TubeFittingSpec fs{};
                fs.kind = k;
                fs.u = u;
                fs.width_mm = 6.0f;
                fs.radius_add_mm = 2.5f;
                fs.chamfer_mm = 0.6f;
                op.tube_fittings.push_back(fs);
                sync_document_to_engine("Add Tube Fitting", true, false);
            }
        };
        add_fit("+Collar", doc::TubeFittingKind::Collar, 0.0f); ImGui::SameLine();
        add_fit("+Flange", doc::TubeFittingKind::Flange, 1.0f); ImGui::SameLine();
        add_fit("+HexNut", doc::TubeFittingKind::HexNut, 0.5f);
        add_fit("+Ferrule", doc::TubeFittingKind::FerruleSleeve, 0.04f); ImGui::SameLine();
        add_fit("+Thimble", doc::TubeFittingKind::ThimbleEye, 0.97f); ImGui::SameLine();
        add_fit("+Turnbuckle", doc::TubeFittingKind::Turnbuckle, 0.50f);

        int erase_fi = -1;
        for (size_t fi = 0; fi < op.tube_fittings.size(); ++fi) {
            ImGui::PushID(static_cast<int>(fi));
            auto& f = op.tube_fittings[fi];
            int fk = static_cast<int>(f.kind);
            if (ImGui::Combo("Kind", &fk, "Collar\0Flange\0HexNut\0FerruleSleeve\0ThimbleEye\0Turnbuckle\0")) {
                f.kind = static_cast<doc::TubeFittingKind>(std::clamp(fk, 0, 5));
                sync_document_to_engine("Fitting Kind", true, false);
            }
            drag_commit("Fitting u", ImGui::SliderFloat("u", &f.u, 0.0f, 1.0f, "%.2f"));
            drag_commit("Fitting W", ImGui::SliderFloat("Width", &f.width_mm, 1.0f, 30.0f, "%.1f"));
            drag_commit("Fitting R+", ImGui::SliderFloat("Rad+", &f.radius_add_mm, 0.2f, 20.0f, "%.1f"));
            drag_commit("Fitting Chamf", ImGui::SliderFloat("Chamf", &f.chamfer_mm, 0.0f, 5.0f, "%.2f"));
            if (ImGui::SliderInt("MatOvr", &f.material_override, -1, 255)) {
                drag_commit("Fitting Mat", true);
            }
            if (ImGui::SmallButton("Remove Fitting")) erase_fi = static_cast<int>(fi);
            ImGui::Separator();
            ImGui::PopID();
        }
        if (erase_fi >= 0) {
            op.tube_fittings.erase(op.tube_fittings.begin() + erase_fi);
            sync_document_to_engine("Remove Tube Fitting", true, false);
        }
        ImGui::TreePop();
    }

    if (op.tube_struct_mode == doc::TubeStructMode::Loft) {
        const float sw3 = std::max(44.0f, (ImGui::GetContentRegionAvail().x - 8.0f) / 3.0f);
        auto draw_sub = [&](const char* lbl, const char* id, doc::CurveEditSubMode m) {
            const bool active = (sel_.tube_sub_mode == m);
            if (active) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.86f, 0.45f, 0.14f, 1.0f));
            if (ImGui::Button(id, ImVec2(sw3, 20.0f))) set_tube_sub_mode(m);
            if (active) ImGui::PopStyleColor();
            annotate_ui_item(lbl, lbl, active ? "toggle_active" : "button");
        };
        draw_sub("Whole SubMode", "Whole##cp_w", doc::CurveEditSubMode::Whole);
        ImGui::SameLine(0.0f, 4.0f);
        draw_sub("Spine SubMode", "Spine##cp_sp", doc::CurveEditSubMode::Spine);
        ImGui::SameLine(0.0f, 4.0f);
        draw_sub("Sections SubMode", "Sections##cp_sc", doc::CurveEditSubMode::Sections);
    }

    if (ImGui::TreeNodeEx("Control Points##tubepts", ImGuiTreeNodeFlags_DefaultOpen)) {
        const bool can_add = op.curve_points.size() < doc::kMaxCurvePoints;
        if (!can_add) ImGui::BeginDisabled();
        if (ImGui::SmallButton("+Pt##addpt")) {
            doc::CurvePointNode np{};
            if (op.curve_points.size() >= 2u) {
                const auto& a = op.curve_points[op.curve_points.size() - 2u];
                const auto& b = op.curve_points.back();
                np.pos = {b.pos[0] + (b.pos[0] - a.pos[0]) * 0.5f,
                          b.pos[1] + (b.pos[1] - a.pos[1]) * 0.5f,
                          op.curve_is_3d ? (b.pos[2] + (b.pos[2] - a.pos[2]) * 0.5f) : op.curve_points[0].pos[2]};
                np.radius_mm = b.radius_mm;
            } else if (!op.curve_points.empty()) {
                np.pos = {op.curve_points[0].pos[0] + 18.0f, op.curve_points[0].pos[1], op.curve_points[0].pos[2]};
                np.radius_mm = op.curve_points[0].radius_mm;
            }
            op.curve_points.push_back(np);
            sel_.curve_point_idx = static_cast<int32_t>(op.curve_points.size() - 1u);
            sync_document_to_engine("Add Curve Point", true, false);
        }
        if (!can_add) ImGui::EndDisabled();
        ImGui::SameLine();
        const bool can_del = op.curve_points.size() > 2u;
        if (!can_del) ImGui::BeginDisabled();
        if (ImGui::SmallButton("-Pt##delpt")) {
            const size_t idx = (sel_.curve_point_idx >= 0 && static_cast<size_t>(sel_.curve_point_idx) < op.curve_points.size())
                                   ? static_cast<size_t>(sel_.curve_point_idx)
                                   : (op.curve_points.size() - 1u);
            op.curve_points.erase(op.curve_points.begin() + static_cast<ptrdiff_t>(idx));
            if (sel_.curve_point_idx >= static_cast<int32_t>(op.curve_points.size())) {
                sel_.curve_point_idx = static_cast<int32_t>(op.curve_points.size()) - 1;
            }
            sync_document_to_engine("Remove Curve Point", true, false);
        }
        if (!can_del) ImGui::EndDisabled();
        ImGui::SameLine();
        {
            const bool whole_cur = (sel_.curve_point_idx < 0);
            if (whole_cur) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.851f, 0.498f, 0.141f, 1.0f));
            if (ImGui::SmallButton("Whole Op##curvewhole")) {
                sel_.curve_point_idx = -1;
                camera_dirty_ = true;
            }
            if (whole_cur) ImGui::PopStyleColor();
            annotate_ui_item("Whole Curve Op", "Select Whole Op gizmo (-1)", whole_cur ? "toggle_active" : "button");
        }
        ImGui::TextDisabled("Ctrl+Click:Ext(#0/#last)/Ins | Del");

        const float row_aw = std::max(100.0f, ImGui::GetContentRegionAvail().x);
        const float r_w = 46.0f;
        const float btn_w = 24.0f;
        const float sm_w = 20.0f;
        const float pos_w = std::max(56.0f, row_aw - btn_w - r_w - sm_w - 18.0f);
        const float pts_child_h = std::clamp(20.0f + 23.0f * static_cast<float>(op.curve_points.size()), 64.0f, 220.0f);
        ImGui::BeginChild("##TubePtsScroll", ImVec2(0.0f, pts_child_h), true);
        for (size_t i = 0; i < op.curve_points.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            auto& cp = op.curve_points[i];
            const bool is_sel = (sel_.curve_point_idx == static_cast<int32_t>(i));
            if (is_sel && last_scrolled_curve_pt_ != sel_.curve_point_idx) {
                ImGui::SetScrollHereY(0.5f);
                last_scrolled_curve_pt_ = sel_.curve_point_idx;
            }
            char b_lbl[24]{};
            std::snprintf(b_lbl, sizeof(b_lbl), "#%zu", i);
            ImGui::PushStyleColor(ImGuiCol_Button, is_sel ? ImVec4(0.851f, 0.498f, 0.141f, 1.0f) : ImVec4(0.18f, 0.21f, 0.26f, 1.0f));
            if (ImGui::Button(b_lbl, ImVec2(btn_w, 19.0f))) {
                sel_.curve_point_idx = static_cast<int32_t>(i);
                camera_dirty_ = true;
            }
            ImGui::PopStyleColor();
            {
                char sl[48];
                std::snprintf(sl, sizeof(sl), "Select Curve Point #%zu", i);
                annotate_ui_item(sl, nullptr, is_sel ? "toggle_active" : "button");
            }
            ImGui::SameLine(0.0f, 3.0f);
            {
                const int n_axes = op.curve_is_3d ? 3 : 2;
                const float cw = std::max(18.0f, (pos_w - float(n_axes - 1) * 2.0f) / float(n_axes));
                const char* axn[3]{"X", "Y", "Z"};
                for (int a = 0; a < n_axes; ++a) {
                    if (a > 0) ImGui::SameLine(0.0f, 2.0f);
                    ImGui::PushID(a);
                    ImGui::SetNextItemWidth(cw);
                    const bool ac = ImGui::DragFloat("##pa", &cp.pos[static_cast<size_t>(a)], 0.25f, -500.0f, 500.0f, "%.1f");
                    if (!op.curve_is_3d && !op.curve_points.empty()) cp.pos[2] = op.curve_points[0].pos[2];
                    drag_commit("Curve Point Pos", ac);
                    char sl[48], sv[32];
                    std::snprintf(sl, sizeof(sl), "Curve Point #%zu %s", i, axn[a]);
                    std::snprintf(sv, sizeof(sv), "%.2f", cp.pos[static_cast<size_t>(a)]);
                    annotate_ui_item(sl, "Point coordinate in curve op space", "drag_float", sv);
                    ImGui::PopID();
                }
            }
            ImGui::SameLine(0.0f, 3.0f);
            ImGui::SetNextItemWidth(r_w);
            drag_commit("Curve Point R", ImGui::DragFloat("##r", &cp.radius_mm, 0.1f, 0.1f, 200.0f, "R%.1f"));
            {
                char sl[48], sv[32];
                std::snprintf(sl, sizeof(sl), "Curve Point #%zu Radius", i);
                std::snprintf(sv, sizeof(sv), "%.2f", cp.radius_mm);
                annotate_ui_item(sl, "Point radius (mm)", "drag_float", sv);
            }
            ImGui::SameLine(0.0f, 3.0f);
            if (ImGui::Checkbox("##sm", &cp.smooth_corner)) {
                sync_document_to_engine("Curve Point Smooth", true, false);
            }
            {
                char sl[48];
                std::snprintf(sl, sizeof(sl), "Curve Point #%zu Smooth", i);
                annotate_ui_item(sl, "Smooth Corner", cp.smooth_corner ? "checkbox_checked" : "checkbox",
                                 cp.smooth_corner ? "true" : "false");
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Smooth Corner");
            ImGui::PopID();
        }
        ImGui::EndChild();
        if (op.curve_mode == doc::CurveInterpMode::BezierCubic &&
            sel_.curve_point_idx >= 0 &&
            static_cast<size_t>(sel_.curve_point_idx) < op.curve_points.size()) {
            auto& scp = op.curve_points[static_cast<size_t>(sel_.curve_point_idx)];
            ImGui::TextDisabled("Selected Pt #%d Bezier Handles:", sel_.curve_point_idx);
            const int n_axes = op.curve_is_3d ? 3 : 2;
            auto draw_handle_row = [&](const char* idp, const char* hname, std::array<float, 3>& hv) {
                ImGui::TextDisabled("%s", hname);
                const float haw = std::max(72.0f, ImGui::GetContentRegionAvail().x);
                const float hcw = std::max(22.0f, (haw - float(n_axes - 1) * 3.0f) / float(n_axes));
                const char* axn[3]{"X", "Y", "Z"};
                for (int a = 0; a < n_axes; ++a) {
                    if (a > 0) ImGui::SameLine(0.0f, 3.0f);
                    ImGui::PushID(idp);
                    ImGui::PushID(a);
                    ImGui::SetNextItemWidth(hcw);
                    const bool hc = ImGui::DragFloat("##hv", &hv[static_cast<size_t>(a)], 0.25f, -500.0f, 500.0f, "%.1f");
                    if (hc) scp.has_handles = true;
                    if (!op.curve_is_3d) hv[2] = 0.0f;
                    drag_commit(hname, hc);
                    char sl[64], sv[32];
                    std::snprintf(sl, sizeof(sl), "%s %s", hname, axn[a]);
                    std::snprintf(sv, sizeof(sv), "%.2f", hv[static_cast<size_t>(a)]);
                    annotate_ui_item(sl, "Bezier handle offset in curve op space", "drag_float", sv);
                    ImGui::PopID();
                    ImGui::PopID();
                }
            };
            draw_handle_row("ptHIn", "Handle In", scp.handle_in);
            draw_handle_row("ptHOut", "Handle Out", scp.handle_out);
        }
        ImGui::TreePop();
    }
}

bool StudioApp::is_unselected_overlay_point_hovered(const sdf_engine::CameraView& cam_view,
                                                      const StudioViewportRect& vp,
                                                      ImVec2 mouse_pos) const noexcept {
    if (!sel_.shape_mode || sel_.object_id == 0u || sel_.op_id == 0u ||
        pen_machine_.config().enabled || sel_.selected_op_ids.size() > 1u) {
        return false;
    }
    const auto* obj = doc::find_object(doc_, sel_.object_id);
    const auto* grp = (obj && !obj->is_folder()) ? doc::find_group_by_cid(doc_, obj->cid) : nullptr;
    const auto* op = grp ? doc::find_op_recursive(grp->ops, sel_.op_id) : nullptr;
    if (!op) return false;
    const uint8_t mmask = op->has_m_flag
                              ? static_cast<uint8_t>(sel_.mirror_copy_mask & static_cast<uint8_t>(op->m_flag & 7))
                              : 0u;
    auto to_world = [&](const std::array<float, 3>& lp) -> std::array<float, 3> {
        std::array<float, 3> wp{};
        if (op_local_to_world_point(doc_, sel_.object_id, op->id, lp, wp, mmask)) return wp;
        return {0.0f, 0.0f, 0.0f};
    };

    if (doc::is_curve_op_type(op->type) && op->tube_struct_mode == doc::TubeStructMode::Loft) {
        if (sel_.tube_sub_mode == doc::CurveEditSubMode::Sections) {
            for (size_t k = 0; k < op->tube_loft_stations.size(); ++k) {
                const auto& st = op->tube_loft_stations[k];
                doc::EvaluatedTubeWorldFrame wf{};
                if (!doc::evaluate_tube_loft_station_world_frame(doc_, sel_.object_id, *op, st.u, st.roll_rad, wf) || !wf.valid) continue;
                if (static_cast<int32_t>(k) == sel_.loft_station_idx) {
                    const float rx = std::max(0.05f, wf.radius_mm * st.scale_x);
                    const float ry = std::max(0.05f, wf.radius_mm * st.scale_y);
                    for (size_t vi = 0; vi < st.verts.size(); ++vi) {
                        if (static_cast<int32_t>(vi) == sel_.loft_vert_idx) continue;
                        const auto& vpt = st.verts[vi];
                        const std::array<float, 3> wp{
                            wf.pos_world[0] + wf.normal_world[0] * (vpt[0] * rx) + wf.binormal_world[0] * (vpt[1] * ry),
                            wf.pos_world[1] + wf.normal_world[1] * (vpt[0] * rx) + wf.binormal_world[1] * (vpt[1] * ry),
                            wf.pos_world[2] + wf.normal_world[2] * (vpt[0] * rx) + wf.binormal_world[2] * (vpt[1] * ry),
                        };
                        ImVec2 sc{};
                        if (project_world_to_screen(cam_view, vp, wp, sc) &&
                            std::hypot(mouse_pos.x - sc.x, mouse_pos.y - sc.y) <= 11.0f) {
                            return true;
                        }
                    }
                } else {
                    ImVec2 sc{};
                    if (project_world_to_screen(cam_view, vp, wf.pos_world, sc) &&
                        std::hypot(mouse_pos.x - sc.x, mouse_pos.y - sc.y) <= 11.0f) {
                        return true;
                    }
                }
            }
            return false;
        }
        for (size_t k = 0; k < op->tube_loft_stations.size(); ++k) {
            const auto& st = op->tube_loft_stations[k];
            doc::EvaluatedTubeWorldFrame wf{};
            if (!doc::evaluate_tube_loft_station_world_frame(doc_, sel_.object_id, *op, st.u, st.roll_rad, wf) || !wf.valid) continue;
            const std::array<float, 3> rim_w{
                wf.pos_world[0] + wf.normal_world[0] * (wf.radius_mm * st.scale_x),
                wf.pos_world[1] + wf.normal_world[1] * (wf.radius_mm * st.scale_x),
                wf.pos_world[2] + wf.normal_world[2] * (wf.radius_mm * st.scale_x),
            };
            ImVec2 sc{};
            if (project_world_to_screen(cam_view, vp, rim_w, sc) &&
                std::hypot(mouse_pos.x - sc.x, mouse_pos.y - sc.y) <= 10.0f) {
                return true;
            }
        }
    }
    if (doc::is_curve_op_type(op->type) && !op->curve_points.empty()) {
        const float z0_2d = op->curve_points[0].pos[2];
        for (size_t i = 0; i < op->curve_points.size(); ++i) {
            if (static_cast<int32_t>(i) == sel_.curve_point_idx) continue;
            const auto& cp = op->curve_points[i];
            const std::array<float, 3> lp{cp.pos[0], cp.pos[1], op->curve_is_3d ? cp.pos[2] : z0_2d};
            ImVec2 sc{};
            if (project_world_to_screen(cam_view, vp, to_world(lp), sc) &&
                std::hypot(mouse_pos.x - sc.x, mouse_pos.y - sc.y) <= 10.5f) {
                return true;
            }
        }
    } else if (op->type == "bpoly") {
        const auto verts = parse_bpoly_ui(*op);
        for (size_t i = 0; i < verts.size(); ++i) {
            if (static_cast<int32_t>(i) == sel_.bpoly_vert_idx) {
                const size_t npts = verts.size();
                if (!verts[i].smooth && npts >= 3u) {
                    const auto& A = verts[(i + npts - 1u) % npts];
                    const auto& P = verts[i];
                    const auto& B = verts[(i + 1u) % npts];
                    float ax = A.x - P.x, ay = A.y - P.y;
                    float bx = B.x - P.x, by = B.y - P.y;
                    const float la = std::hypot(ax, ay), lb = std::hypot(bx, by);
                    if (la > 1e-4f && lb > 1e-4f) {
                        ax /= la; ay /= la;
                        float rx = ax + bx / lb, ry = ay + by / lb;
                        const float rl = std::hypot(rx, ry);
                        if (rl > 1e-4f) {
                            rx /= rl; ry /= rl;
                            const float push = 1.2f + std::min(P.r, 0.4f * std::min(la, lb));
                            ImVec2 fsc{};
                            if (project_world_to_screen(cam_view, vp, to_world({P.x + rx * push, P.y + ry * push, 0.0f}), fsc) &&
                                std::hypot(mouse_pos.x - fsc.x, mouse_pos.y - fsc.y) <= 9.0f) {
                                return true;
                            }
                        }
                    }
                }
                continue;
            }
            ImVec2 sc{};
            if (project_world_to_screen(cam_view, vp, to_world({verts[i].x, verts[i].y, 0.0f}), sc) &&
                std::hypot(mouse_pos.x - sc.x, mouse_pos.y - sc.y) <= 11.0f) {
                return true;
            }
        }
    }
    return false;
}

bool StudioApp::draw_curve_overlay_and_handle_input(ImDrawList* dl,
                                                    const sdf_engine::CameraView& cam_view,
                                                    const StudioViewportRect& vp,
                                                    bool viewport_hovered,
                                                    bool gizmo_busy) {
    if (!dl || !sel_.shape_mode || sel_.object_id == 0u || sel_.op_id == 0u) {
        curve_pt_snap_dragging_ = false;
        curve_pt_free_dragging_ = false;
        curve_pt_press_armed_ = false;
        curve_pt_drag_idx_ = -1;
        return false;
    }
    auto* obj = doc::find_object(doc_, sel_.object_id);
    auto* grp = obj ? doc::find_group_by_cid(doc_, obj->cid) : nullptr;
    auto* op = grp ? doc::find_op_recursive(grp->ops, sel_.op_id) : nullptr;
    if (!op || !doc::is_curve_op_type(op->type) || op->curve_points.empty() ||
        (op->tube_struct_mode == doc::TubeStructMode::Loft && sel_.tube_sub_mode == doc::CurveEditSubMode::Sections)) {
        curve_pt_snap_dragging_ = false;
        curve_pt_free_dragging_ = false;
        curve_pt_press_armed_ = false;
        curve_pt_drag_idx_ = -1;
        return false;
    }

    const uint8_t mmask = op->has_m_flag
                              ? static_cast<uint8_t>(sel_.mirror_copy_mask & static_cast<uint8_t>(op->m_flag & 7))
                              : 0u;
    auto to_world = [&](const std::array<float, 3>& lp) -> std::array<float, 3> {
        std::array<float, 3> wp{};
        if (op_local_to_world_point(doc_, sel_.object_id, op->id, lp, wp, mmask)) return wp;
        return {0.0f, 0.0f, 0.0f};
    };

    // Draw sampled centerline polyline
    {
        std::vector<std::array<float, 3>> poly_pts;
        std::vector<float> poly_r;
        bool poly_closed = false;
        if (doc::evaluate_curve_polyline_for_op(*op, poly_pts, poly_r, poly_closed, 10u) && poly_pts.size() >= 2u) {
            ImVec2 prev_sc{};
            bool prev_ok = false;
            for (const auto& p : poly_pts) {
                ImVec2 sc{};
                const bool ok = project_world_to_screen(cam_view, vp, to_world(p), sc);
                if (ok && prev_ok) {
                    dl->AddLine(prev_sc, sc, IM_COL32(255, 200, 60, 215), 2.0f);
                }
                prev_sc = sc;
                prev_ok = ok;
            }
            if (poly_closed && poly_pts.size() >= 3u) {
                ImVec2 s0{}, s1{};
                if (project_world_to_screen(cam_view, vp, to_world(poly_pts.back()), s0) &&
                    project_world_to_screen(cam_view, vp, to_world(poly_pts.front()), s1)) {
                    dl->AddLine(s0, s1, IM_COL32(255, 200, 60, 215), 2.0f);
                }
            }
        }
    }

    // Project control points and control polygon
    const size_t npts = op->curve_points.size();
    std::vector<ImVec2> pts_sc(npts);
    std::vector<bool> pts_ok(npts, false);
    const float z0_2d = op->curve_points[0].pos[2];
    for (size_t i = 0; i < npts; ++i) {
        const auto& cp = op->curve_points[i];
        const std::array<float, 3> lp{cp.pos[0], cp.pos[1], op->curve_is_3d ? cp.pos[2] : z0_2d};
        pts_ok[i] = project_world_to_screen(cam_view, vp, to_world(lp), pts_sc[i]);
    }
    const size_t seg_count = op->closed ? npts : (npts > 0u ? npts - 1u : 0u);
    for (size_t i = 0; i < seg_count; ++i) {
        const size_t j = (i + 1u) % npts;
        if (pts_ok[i] && pts_ok[j]) {
            dl->AddLine(pts_sc[i], pts_sc[j], IM_COL32(130, 195, 240, 115), 1.25f);
        }
    }

    const ImGuiIO& mio = ImGui::GetIO();
    int32_t hover_pt = -1;
    float best_pt_dist = 10.5f;
    if (viewport_hovered && !gizmo_busy) {
        for (size_t i = 0; i < npts; ++i) {
            if (!pts_ok[i]) continue;
            const float d = std::hypot(mio.MousePos.x - pts_sc[i].x, mio.MousePos.y - pts_sc[i].y);
            if (d <= best_pt_dist) {
                best_pt_dist = d;
                hover_pt = static_cast<int32_t>(i);
            }
        }
    }

    auto find_best_segment = [&](float max_px, float& out_t) -> int32_t {
        int32_t best_seg = -1;
        float best_d = max_px;
        out_t = 0.5f;
        for (size_t i = 0; i < seg_count; ++i) {
            const size_t j = (i + 1u) % npts;
            if (!pts_ok[i] || !pts_ok[j]) continue;
            const float abx = pts_sc[j].x - pts_sc[i].x;
            const float aby = pts_sc[j].y - pts_sc[i].y;
            const float apx = mio.MousePos.x - pts_sc[i].x;
            const float apy = mio.MousePos.y - pts_sc[i].y;
            const float ab2 = abx * abx + aby * aby;
            const float t = (ab2 > 1e-4f) ? std::clamp((apx * abx + apy * aby) / ab2, 0.05f, 0.95f) : 0.5f;
            const float d = std::hypot(apx - abx * t, apy - aby * t);
            if (d <= best_d) {
                best_d = d;
                best_seg = static_cast<int32_t>(i);
                out_t = t;
            }
        }
        return best_seg;
    };

    const bool extend_from_start = (!op->closed && sel_.curve_point_idx == 0);
    const size_t anchor_idx = extend_from_start ? 0u : (npts - 1u);
    auto compute_ctrl_point_at_mouse = [&](std::array<float, 3>& out_lp) -> bool {
        const StudioRay ray = screen_ray(cam_view, vp, mio.MousePos.x, mio.MousePos.y);
        const float ref_r = op->curve_points[anchor_idx].radius_mm;
        std::array<float, 3> hit_w{}, n_w{};
        if (pick_surface_excluding(ray, op->id, hit_w, n_w)) {
            const std::array<float, 3> snap_w{
                hit_w[0] + n_w[0] * (ref_r + snap_embed_mm_),
                hit_w[1] + n_w[1] * (ref_r + snap_embed_mm_),
                hit_w[2] + n_w[2] * (ref_r + snap_embed_mm_),
            };
            if (world_to_op_local_point(doc_, sel_.object_id, op->id, snap_w, out_lp, mmask)) {
                if (!op->curve_is_3d) out_lp[2] = z0_2d;
                return true;
            }
        }
        const auto& lp_ref = op->curve_points[anchor_idx].pos;
        const std::array<float, 3> ref_local{lp_ref[0], lp_ref[1], op->curve_is_3d ? lp_ref[2] : z0_2d};
        const auto ref_w = to_world(ref_local);
        std::array<float, 3> plane_n = cam_view.forward;
        if (!op->curve_is_3d) {
            const auto z1_w = to_world({ref_local[0], ref_local[1], ref_local[2] + 1.0f});
            const float dx = z1_w[0] - ref_w[0], dy = z1_w[1] - ref_w[1], dz = z1_w[2] - ref_w[2];
            const float dl_n = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (dl_n > 1e-6f) {
                const std::array<float, 3> z_n{dx / dl_n, dy / dl_n, dz / dl_n};
                if (std::abs(z_n[0] * ray.d[0] + z_n[1] * ray.d[1] + z_n[2] * ray.d[2]) >= 0.08f) {
                    plane_n = z_n;
                }
            }
        }
        const float denom = plane_n[0] * ray.d[0] + plane_n[1] * ray.d[1] + plane_n[2] * ray.d[2];
        if (std::abs(denom) <= 1e-4f) return false;
        const float t_p = ((ref_w[0] - ray.o[0]) * plane_n[0] +
                           (ref_w[1] - ray.o[1]) * plane_n[1] +
                           (ref_w[2] - ray.o[2]) * plane_n[2]) / denom;
        if (t_p <= 0.01f || t_p >= 1200.0f) return false;
        const std::array<float, 3> pw{ray.o[0] + ray.d[0] * t_p, ray.o[1] + ray.d[1] * t_p, ray.o[2] + ray.d[2] * t_p};
        if (!world_to_op_local_point(doc_, sel_.object_id, op->id, pw, out_lp, mmask)) return false;
        if (!op->curve_is_3d) out_lp[2] = z0_2d;
        return true;
    };

    for (size_t i = 0; i < npts; ++i) {
        if (!pts_ok[i]) continue;
        const bool is_sel = (sel_.curve_point_idx == static_cast<int32_t>(i));
        const bool is_hov = (hover_pt == static_cast<int32_t>(i));
        const float r_px = is_sel ? 7.0f : (is_hov ? 6.0f : 4.8f);
        const ImU32 fill_c = is_sel
                                 ? IM_COL32(255, 215, 45, 245)
                                 : (is_hov ? IM_COL32(140, 245, 255, 245) : IM_COL32(235, 240, 248, 225));
        dl->AddCircleFilled(pts_sc[i], r_px, fill_c, 16);
        dl->AddCircle(pts_sc[i], r_px, is_sel ? IM_COL32(255, 255, 255, 255) : IM_COL32(40, 50, 68, 220),
                      16, is_sel ? 2.0f : 1.2f);
        char lbl[16]{};
        std::snprintf(lbl, sizeof(lbl), "%zu", i);
        dl->AddText(ImVec2(pts_sc[i].x + r_px + 3.0f, pts_sc[i].y - 7.0f), IM_COL32(240, 245, 255, 220), lbl);
    }

    if (pen_machine_.config().enabled) {
        if (curve_pt_free_dragging_ || curve_pt_snap_dragging_) {
            history_.commit_drag(doc_, sel_);
        }
        curve_pt_snap_dragging_ = false;
        curve_pt_free_dragging_ = false;
        curve_pt_press_armed_ = false;
        curve_pt_drag_idx_ = -1;
        return false;
    }

    // Ghost preview when Ctrl held for directional extension / mid-span insertion
    if (viewport_hovered && !gizmo_busy && !curve_pt_snap_dragging_ && !curve_pt_free_dragging_ &&
        !curve_pt_press_armed_ && mio.KeyCtrl && !mio.KeyShift && !mio.KeyAlt && hover_pt < 0 &&
        op->curve_points.size() < doc::kMaxCurvePoints) {
        float seg_t = 0.5f;
        const int32_t hov_seg = find_best_segment(12.0f, seg_t);
        if (hov_seg >= 0 && pts_ok[static_cast<size_t>(hov_seg)] && pts_ok[(static_cast<size_t>(hov_seg) + 1u) % npts]) {
            const auto& sa = pts_sc[static_cast<size_t>(hov_seg)];
            const auto& sb = pts_sc[(static_cast<size_t>(hov_seg) + 1u) % npts];
            const ImVec2 gp(sa.x + (sb.x - sa.x) * seg_t, sa.y + (sb.y - sa.y) * seg_t);
            dl->AddCircle(gp, 6.0f, IM_COL32(100, 240, 255, 200), 16, 1.8f);
        } else if (!op->closed) {
            std::array<float, 3> prev_lp{};
            ImVec2 ghost_sc{};
            if (compute_ctrl_point_at_mouse(prev_lp) &&
                project_world_to_screen(cam_view, vp, to_world(prev_lp), ghost_sc)) {
                if (pts_ok[anchor_idx]) {
                    dl->AddLine(pts_sc[anchor_idx], ghost_sc, IM_COL32(100, 235, 255, 165), 1.6f);
                }
                dl->AddCircle(ghost_sc, 5.8f, IM_COL32(100, 240, 255, 205), 16, 1.8f);
                dl->AddText(ImVec2(ghost_sc.x + 8.0f, ghost_sc.y - 7.0f),
                            IM_COL32(140, 245, 255, 210), extend_from_start ? "+#0" : "+End");
            }
        }
    }

    auto apply_snap_at_mouse = [&](int32_t pt_idx) -> bool {
        if (pt_idx < 0 || static_cast<size_t>(pt_idx) >= op->curve_points.size()) return false;
        const StudioRay ray = screen_ray(cam_view, vp, mio.MousePos.x, mio.MousePos.y);
        std::array<float, 3> hit_w{}, n_w{};
        if (!pick_surface_excluding(ray, op->id, hit_w, n_w)) return false;
        auto& cp = op->curve_points[static_cast<size_t>(pt_idx)];
        const float off_r = cp.radius_mm + snap_embed_mm_;
        const std::array<float, 3> snap_w{
            hit_w[0] + n_w[0] * off_r,
            hit_w[1] + n_w[1] * off_r,
            hit_w[2] + n_w[2] * off_r,
        };
        std::array<float, 3> new_lp{};
        if (!world_to_op_local_point(doc_, sel_.object_id, op->id, snap_w, new_lp, mmask)) return false;
        cp.pos[0] = new_lp[0];
        cp.pos[1] = new_lp[1];
        if (op->curve_is_3d) cp.pos[2] = new_lp[2];
        else cp.pos[2] = op->curve_points[0].pos[2];
        sync_document_to_engine("", false, false);
        last_status_ = "Curve Point Surface Snap";
        return true;
    };

    auto apply_free_drag_at_mouse = [&](int32_t pt_idx) -> bool {
        if (pt_idx < 0 || static_cast<size_t>(pt_idx) >= op->curve_points.size()) return false;
        const StudioRay ray = screen_ray(cam_view, vp, mio.MousePos.x, mio.MousePos.y);
        const float denom = curve_pt_press_plane_n_[0] * ray.d[0] +
                            curve_pt_press_plane_n_[1] * ray.d[1] +
                            curve_pt_press_plane_n_[2] * ray.d[2];
        if (std::abs(denom) <= 1e-4f) return false;
        const float t_p = ((curve_pt_press_plane_p_[0] - ray.o[0]) * curve_pt_press_plane_n_[0] +
                           (curve_pt_press_plane_p_[1] - ray.o[1]) * curve_pt_press_plane_n_[1] +
                           (curve_pt_press_plane_p_[2] - ray.o[2]) * curve_pt_press_plane_n_[2]) / denom;
        if (t_p <= 0.01f || t_p >= 2000.0f) return false;
        const std::array<float, 3> pw{
            ray.o[0] + ray.d[0] * t_p,
            ray.o[1] + ray.d[1] * t_p,
            ray.o[2] + ray.d[2] * t_p,
        };
        std::array<float, 3> new_lp{};
        if (!world_to_op_local_point(doc_, sel_.object_id, op->id, pw, new_lp, mmask)) return false;
        auto& cp = op->curve_points[static_cast<size_t>(pt_idx)];
        cp.pos[0] = new_lp[0];
        cp.pos[1] = new_lp[1];
        if (op->curve_is_3d) cp.pos[2] = new_lp[2];
        else cp.pos[2] = op->curve_points[0].pos[2];
        sync_document_to_engine("", false, false);
        last_status_ = "Drag Curve Point #" + std::to_string(pt_idx);
        return true;
    };

    if (curve_pt_snap_dragging_ || curve_pt_free_dragging_) {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
            curve_pt_drag_idx_ < 0 ||
            static_cast<size_t>(curve_pt_drag_idx_) >= op->curve_points.size()) {
            history_.commit_drag(doc_, sel_);
            curve_pt_snap_dragging_ = false;
            curve_pt_free_dragging_ = false;
            curve_pt_drag_idx_ = -1;
            camera_dirty_ = true;
        } else if (std::abs(mio.MouseDelta.x) > 0.1f || std::abs(mio.MouseDelta.y) > 0.1f) {
            if (curve_pt_snap_dragging_) apply_snap_at_mouse(curve_pt_drag_idx_);
            else apply_free_drag_at_mouse(curve_pt_drag_idx_);
        }
        return true;
    }

    if (curve_pt_press_armed_) {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
            curve_pt_press_idx_ < 0 ||
            static_cast<size_t>(curve_pt_press_idx_) >= op->curve_points.size()) {
            curve_pt_press_armed_ = false;
            curve_pt_press_idx_ = -1;
        } else if (std::hypot(mio.MousePos.x - curve_pt_press_pos_.x,
                              mio.MousePos.y - curve_pt_press_pos_.y) >= 4.0f) {
            curve_pt_free_dragging_ = true;
            curve_pt_drag_idx_ = curve_pt_press_idx_;
            curve_pt_press_armed_ = false;
            curve_pt_press_idx_ = -1;
            history_.begin_drag("Drag Curve Point", doc_, sel_);
            apply_free_drag_at_mouse(curve_pt_drag_idx_);
        }
        return true;
    }

    if (viewport_hovered && !gizmo_busy && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (hover_pt >= 0) {
            sel_.curve_point_idx = hover_pt;
            if (op->tube_struct_mode == doc::TubeStructMode::Loft) {
                sel_.tube_sub_mode = doc::CurveEditSubMode::Spine;
                sel_.loft_station_idx = -1;
                sel_.loft_vert_idx = -1;
            }
            camera_dirty_ = true;
            if (mio.KeyCtrl && !mio.KeyShift && !mio.KeyAlt) {
                curve_pt_snap_dragging_ = true;
                curve_pt_drag_idx_ = hover_pt;
                history_.begin_drag("Curve Point Surface Snap", doc_, sel_);
                apply_snap_at_mouse(hover_pt);
            } else if (!mio.KeyShift && !mio.KeyAlt) {
                const auto& cp = op->curve_points[static_cast<size_t>(hover_pt)];
                const std::array<float, 3> lp{cp.pos[0], cp.pos[1], op->curve_is_3d ? cp.pos[2] : z0_2d};
                curve_pt_press_plane_p_ = to_world(lp);
                curve_pt_press_plane_n_ = cam_view.forward;
                if (!op->curve_is_3d) {
                    const auto z1_w = to_world({lp[0], lp[1], lp[2] + 1.0f});
                    const float dx = z1_w[0] - curve_pt_press_plane_p_[0];
                    const float dy = z1_w[1] - curve_pt_press_plane_p_[1];
                    const float dz = z1_w[2] - curve_pt_press_plane_p_[2];
                    const float dl_n = std::sqrt(dx * dx + dy * dy + dz * dz);
                    const StudioRay ray0 = screen_ray(cam_view, vp, mio.MousePos.x, mio.MousePos.y);
                    if (dl_n > 1e-6f) {
                        const std::array<float, 3> z_n{dx / dl_n, dy / dl_n, dz / dl_n};
                        if (std::abs(z_n[0] * ray0.d[0] + z_n[1] * ray0.d[1] + z_n[2] * ray0.d[2]) >= 0.08f) {
                            curve_pt_press_plane_n_ = z_n;
                        }
                    }
                }
                curve_pt_press_armed_ = true;
                curve_pt_press_idx_ = hover_pt;
                curve_pt_press_pos_ = mio.MousePos;
                last_status_ = "Curve Point #" + std::to_string(hover_pt);
            }
            return true;
        }

        if (mio.KeyCtrl && !mio.KeyShift && !mio.KeyAlt && op->curve_points.size() < doc::kMaxCurvePoints) {
            float best_seg_t = 0.5f;
            const int32_t best_seg = find_best_segment(op->closed ? 48.0f : 12.0f, best_seg_t);
            if (best_seg >= 0) {
                const auto& pa = op->curve_points[static_cast<size_t>(best_seg)];
                const auto& pb = op->curve_points[(static_cast<size_t>(best_seg) + 1u) % npts];
                doc::CurvePointNode np{};
                np.pos = {
                    pa.pos[0] + (pb.pos[0] - pa.pos[0]) * best_seg_t,
                    pa.pos[1] + (pb.pos[1] - pa.pos[1]) * best_seg_t,
                    op->curve_is_3d ? (pa.pos[2] + (pb.pos[2] - pa.pos[2]) * best_seg_t) : z0_2d,
                };
                np.radius_mm = pa.radius_mm + (pb.radius_mm - pa.radius_mm) * best_seg_t;
                np.smooth_corner = true;
                op->curve_points.insert(op->curve_points.begin() + best_seg + 1, np);
                sel_.curve_point_idx = best_seg + 1;
                sync_document_to_engine("Insert Curve Point", true, false);
                return true;
            }

            if (!op->closed) {
                std::array<float, 3> new_lp{};
                if (compute_ctrl_point_at_mouse(new_lp)) {
                    doc::CurvePointNode np{};
                    np.pos = new_lp;
                    np.radius_mm = op->curve_points[anchor_idx].radius_mm;
                    np.smooth_corner = true;
                    if (extend_from_start) {
                        op->curve_points.insert(op->curve_points.begin(), np);
                        sel_.curve_point_idx = 0;
                        sync_document_to_engine("Prepend Curve Point", true, false);
                    } else {
                        op->curve_points.push_back(np);
                        sel_.curve_point_idx = static_cast<int32_t>(op->curve_points.size() - 1u);
                        sync_document_to_engine("Append Curve Point", true, false);
                    }
                    return true;
                }
            }
        }
    }
    return false;
}

bool StudioApp::draw_bpoly_overlay_and_handle_input(ImDrawList* dl,
                                                     const sdf_engine::CameraView& cam_view,
                                                     const StudioViewportRect& vp,
                                                     bool viewport_hovered,
                                                     bool gizmo_busy) {
    if (!dl || !sel_.shape_mode || sel_.object_id == 0u || sel_.op_id == 0u) {
        bpoly_vert_dragging_ = false;
        bpoly_fillet_dragging_ = false;
        bpoly_vert_press_armed_ = false;
        bpoly_fillet_press_armed_ = false;
        return false;
    }
    auto* obj = doc::find_object(doc_, sel_.object_id);
    auto* grp = obj ? doc::find_group_by_cid(doc_, obj->cid) : nullptr;
    auto* op = grp ? doc::find_op_recursive(grp->ops, sel_.op_id) : nullptr;
    if (!op || op->type != "bpoly") {
        bpoly_vert_dragging_ = false;
        bpoly_fillet_dragging_ = false;
        bpoly_vert_press_armed_ = false;
        bpoly_fillet_press_armed_ = false;
        return false;
    }
    auto verts = parse_bpoly_ui(*op);
    if (verts.size() < 3u) {
        bpoly_vert_dragging_ = false;
        bpoly_fillet_dragging_ = false;
        bpoly_vert_press_armed_ = false;
        bpoly_fillet_press_armed_ = false;
        return false;
    }
    const size_t npts = verts.size();
    if (sel_.bpoly_vert_idx >= static_cast<int32_t>(npts)) {
        sel_.bpoly_vert_idx = static_cast<int32_t>(npts) - 1;
    }

    const uint8_t mmask = op->has_m_flag
                              ? static_cast<uint8_t>(sel_.mirror_copy_mask & static_cast<uint8_t>(op->m_flag & 7))
                              : 0u;
    auto to_world = [&](const std::array<float, 3>& lp) -> std::array<float, 3> {
        std::array<float, 3> wp{};
        if (op_local_to_world_point(doc_, sel_.object_id, op->id, lp, wp, mmask)) return wp;
        return {0.0f, 0.0f, 0.0f};
    };

    std::vector<ImVec2> pts_sc(npts);
    std::vector<bool> pts_ok(npts, false);
    for (size_t i = 0; i < npts; ++i) {
        pts_ok[i] = project_world_to_screen(cam_view, vp, to_world({verts[i].x, verts[i].y, 0.0f}), pts_sc[i]);
    }
    for (size_t i = 0; i < npts; ++i) {
        const size_t j = (i + 1u) % npts;
        if (pts_ok[i] && pts_ok[j]) {
            dl->AddLine(pts_sc[i], pts_sc[j], IM_COL32(130, 190, 235, 95), 1.1f);
        }
    }
    // Render evaluated smooth/filleted Contour2D outline in amber
    {
        const auto cb_ov = doc::build_bpoly_contour(*op, 1.0, 1.0, false);
        if (cb_ov.valid && !cb_ov.segments.empty()) {
            for (const auto& sg : cb_ov.segments) {
                ImVec2 s0{}, s1{};
                if (project_world_to_screen(cam_view, vp, to_world({sg.ax, sg.ay, 0.0f}), s0) &&
                    project_world_to_screen(cam_view, vp, to_world({sg.bx, sg.by, 0.0f}), s1)) {
                    dl->AddLine(s0, s1, IM_COL32(255, 195, 65, 225), 2.0f);
                }
            }
        }
    }

    // Fillet handle dot along corner bisector in local XY (for sharp/fillet corners)
    std::vector<ImVec2> fil_sc(npts);
    std::vector<bool> fil_ok(npts, false);
    for (size_t i = 0; i < npts; ++i) {
        if (verts[i].smooth) continue;
        const auto& A = verts[(i + npts - 1u) % npts];
        const auto& P = verts[i];
        const auto& B = verts[(i + 1u) % npts];
        float ax = A.x - P.x, ay = A.y - P.y;
        float bx = B.x - P.x, by = B.y - P.y;
        const float la = std::hypot(ax, ay), lb = std::hypot(bx, by);
        if (la > 1e-4f && lb > 1e-4f) {
            ax /= la; ay /= la;
            float rx = ax + bx / lb, ry = ay + by / lb;
            const float rl = std::hypot(rx, ry);
            if (rl > 1e-4f) {
                rx /= rl; ry /= rl;
                const float push = 1.2f + std::min(P.r, 0.4f * std::min(la, lb));
                fil_ok[i] = project_world_to_screen(cam_view, vp, to_world({P.x + rx * push, P.y + ry * push, 0.0f}), fil_sc[i]);
            }
        }
    }

    const ImGuiIO& mio = ImGui::GetIO();
    int32_t hover_v = -1;
    int32_t hover_fil = -1;
    float best_vd = 11.0f;
    float best_fd = 9.0f;
    if (viewport_hovered && !gizmo_busy && !pen_machine_.config().enabled) {
        for (size_t i = 0; i < npts; ++i) {
            if (pts_ok[i]) {
                const float d = std::hypot(mio.MousePos.x - pts_sc[i].x, mio.MousePos.y - pts_sc[i].y);
                if (d < best_vd) { best_vd = d; hover_v = static_cast<int32_t>(i); }
            }
            if (fil_ok[i] && sel_.bpoly_vert_idx >= 0 && i == static_cast<size_t>(sel_.bpoly_vert_idx)) {
                const float d = std::hypot(mio.MousePos.x - fil_sc[i].x, mio.MousePos.y - fil_sc[i].y);
                if (d < best_fd) { best_fd = d; hover_fil = static_cast<int32_t>(i); }
            }
        }
    }

    for (size_t i = 0; i < npts; ++i) {
        if (!pts_ok[i]) continue;
        const bool is_sel = (sel_.bpoly_vert_idx == static_cast<int32_t>(i));
        const bool is_hov = (hover_v == static_cast<int32_t>(i));
        const float rp = is_sel ? 7.0f : (is_hov ? 6.0f : 4.8f);
        const ImU32 col = is_sel
            ? IM_COL32(255, 220, 50, 248)
            : (is_hov ? IM_COL32(150, 245, 255, 240)
                      : (verts[i].smooth ? IM_COL32(120, 220, 255, 230) : IM_COL32(235, 240, 248, 225)));
        dl->AddCircleFilled(pts_sc[i], rp, col, 16);
        dl->AddCircle(pts_sc[i], rp, is_sel ? IM_COL32(255, 255, 255, 240) : IM_COL32(40, 50, 68, 220), 16, is_sel ? 1.8f : 1.1f);
        char vtag[32]{};
        std::snprintf(vtag, sizeof(vtag),
                      verts[i].smooth ? "v%zu*" : (verts[i].r > 0.05f ? "v%zu(r%.1f)" : "v%zu"),
                      i, verts[i].r);
        dl->AddText(ImVec2(pts_sc[i].x + rp + 3.0f, pts_sc[i].y - 7.0f), IM_COL32(255, 240, 200, 220), vtag);
        if (is_sel && fil_ok[i]) {
            dl->AddLine(pts_sc[i], fil_sc[i], IM_COL32(80, 230, 255, 200), 1.4f);
            dl->AddCircleFilled(fil_sc[i], hover_fil >= 0 ? 5.5f : 4.5f, IM_COL32(80, 230, 255, 240), 12);
        }
    }

    if (pen_machine_.config().enabled) {
        if (bpoly_vert_dragging_ || bpoly_fillet_dragging_) history_.commit_drag(doc_, sel_);
        bpoly_vert_dragging_ = false;
        bpoly_fillet_dragging_ = false;
        bpoly_vert_press_armed_ = false;
        bpoly_fillet_press_armed_ = false;
        return false;
    }

    auto find_best_edge = [&](float max_px, float& out_u) -> int32_t {
        int32_t best_e = -1;
        float best_ed = max_px;
        out_u = 0.5f;
        for (size_t i = 0; i < npts; ++i) {
            const size_t j = (i + 1u) % npts;
            if (!pts_ok[i] || !pts_ok[j]) continue;
            const float ex = pts_sc[j].x - pts_sc[i].x, ey = pts_sc[j].y - pts_sc[i].y;
            const float ee = ex * ex + ey * ey;
            if (ee < 1e-4f) continue;
            const float u = std::clamp(((mio.MousePos.x - pts_sc[i].x) * ex + (mio.MousePos.y - pts_sc[i].y) * ey) / ee, 0.05f, 0.95f);
            const float d = std::hypot(mio.MousePos.x - (pts_sc[i].x + ex * u), mio.MousePos.y - (pts_sc[i].y + ey * u));
            if (d < best_ed) {
                best_ed = d;
                best_e = static_cast<int32_t>(i);
                out_u = u;
            }
        }
        return best_e;
    };

    if (viewport_hovered && !gizmo_busy && !bpoly_vert_dragging_ && !bpoly_fillet_dragging_ &&
        !bpoly_vert_press_armed_ && !bpoly_fillet_press_armed_ &&
        mio.KeyCtrl && !mio.KeyShift && !mio.KeyAlt && hover_v < 0 && hover_fil < 0) {
        float eu = 0.5f;
        const int32_t he = find_best_edge(12.0f, eu);
        if (he >= 0) {
            const size_t ha = static_cast<size_t>(he);
            const size_t hb = (ha + 1u) % npts;
            const ImVec2 gp(pts_sc[ha].x + (pts_sc[hb].x - pts_sc[ha].x) * eu,
                            pts_sc[ha].y + (pts_sc[hb].y - pts_sc[ha].y) * eu);
            dl->AddCircle(gp, 6.0f, IM_COL32(100, 240, 255, 200), 16, 1.8f);
        }
    }

    auto ray_to_bpoly_xy = [&](float mx, float my, std::array<float, 2>& out_xy) -> bool {
        const StudioRay ray = screen_ray(cam_view, vp, mx, my);
        std::array<float, 3> ref_lp{0.0f, 0.0f, 0.0f};
        if (sel_.bpoly_vert_idx >= 0 && static_cast<size_t>(sel_.bpoly_vert_idx) < verts.size()) {
            ref_lp = {verts[static_cast<size_t>(sel_.bpoly_vert_idx)].x, verts[static_cast<size_t>(sel_.bpoly_vert_idx)].y, 0.0f};
        }
        const auto org_w = to_world(ref_lp);
        const auto z1_w = to_world({ref_lp[0], ref_lp[1], 1.0f});
        const float dx = z1_w[0] - org_w[0], dy = z1_w[1] - org_w[1], dz = z1_w[2] - org_w[2];
        const float nl = std::hypot(dx, std::hypot(dy, dz));
        if (nl < 1e-6f) return false;
        std::array<float, 3> pn{dx / nl, dy / nl, dz / nl};
        float denom = pn[0] * ray.d[0] + pn[1] * ray.d[1] + pn[2] * ray.d[2];
        if (std::abs(denom) < 0.08f) {
            pn = cam_view.forward;
            denom = pn[0] * ray.d[0] + pn[1] * ray.d[1] + pn[2] * ray.d[2];
        }
        if (std::abs(denom) < 1e-4f) return false;
        const float t_p = ((org_w[0] - ray.o[0]) * pn[0] +
                           (org_w[1] - ray.o[1]) * pn[1] +
                           (org_w[2] - ray.o[2]) * pn[2]) / denom;
        if (t_p <= 0.01f || t_p >= 2000.0f) return false;
        const std::array<float, 3> pw{
            ray.o[0] + ray.d[0] * t_p,
            ray.o[1] + ray.d[1] * t_p,
            ray.o[2] + ray.d[2] * t_p,
        };
        std::array<float, 3> lp{};
        if (!world_to_op_local_point(doc_, sel_.object_id, op->id, pw, lp, mmask)) return false;
        out_xy = {lp[0], lp[1]};
        return true;
    };

    if (bpoly_vert_dragging_ || bpoly_fillet_dragging_) {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
            sel_.bpoly_vert_idx < 0 ||
            static_cast<size_t>(sel_.bpoly_vert_idx) >= verts.size()) {
            history_.commit_drag(doc_, sel_);
            bpoly_vert_dragging_ = false;
            bpoly_fillet_dragging_ = false;
            camera_dirty_ = true;
        } else if (std::abs(mio.MouseDelta.x) > 0.1f || std::abs(mio.MouseDelta.y) > 0.1f) {
            std::array<float, 2> nxy{};
            if (ray_to_bpoly_xy(mio.MousePos.x, mio.MousePos.y, nxy)) {
                auto& vt = verts[static_cast<size_t>(sel_.bpoly_vert_idx)];
                if (bpoly_fillet_dragging_) {
                    vt.r = std::clamp(std::hypot(nxy[0] - vt.x, nxy[1] - vt.y), 0.0f, 120.0f);
                    last_status_ = "Drag BPoly Fillet v_r";
                } else {
                    vt.x = nxy[0];
                    vt.y = nxy[1];
                    last_status_ = "Drag BPoly Vertex #" + std::to_string(sel_.bpoly_vert_idx);
                }
                write_bpoly_ui(*op, verts);
                sync_document_to_engine("", false, false);
            }
        }
        return true;
    }

    if (bpoly_vert_press_armed_ || bpoly_fillet_press_armed_) {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
            bpoly_press_idx_ < 0 ||
            static_cast<size_t>(bpoly_press_idx_) >= verts.size()) {
            bpoly_vert_press_armed_ = false;
            bpoly_fillet_press_armed_ = false;
            bpoly_press_idx_ = -1;
        } else if (std::hypot(mio.MousePos.x - bpoly_press_pos_.x,
                              mio.MousePos.y - bpoly_press_pos_.y) >= 4.0f) {
            sel_.bpoly_vert_idx = bpoly_press_idx_;
            if (bpoly_fillet_press_armed_) bpoly_fillet_dragging_ = true;
            else bpoly_vert_dragging_ = true;
            bpoly_vert_press_armed_ = false;
            bpoly_fillet_press_armed_ = false;
            bpoly_press_idx_ = -1;
            history_.begin_drag(bpoly_fillet_dragging_ ? "Drag BPoly Fillet" : "Drag BPoly Vertex", doc_, sel_);
            std::array<float, 2> nxy{};
            if (ray_to_bpoly_xy(mio.MousePos.x, mio.MousePos.y, nxy)) {
                auto& vt = verts[static_cast<size_t>(sel_.bpoly_vert_idx)];
                if (bpoly_fillet_dragging_) vt.r = std::clamp(std::hypot(nxy[0] - vt.x, nxy[1] - vt.y), 0.0f, 120.0f);
                else { vt.x = nxy[0]; vt.y = nxy[1]; }
                write_bpoly_ui(*op, verts);
                sync_document_to_engine("", false, false);
            }
        }
        return true;
    }

    if (viewport_hovered && !gizmo_busy && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (hover_fil >= 0) {
            sel_.bpoly_vert_idx = hover_fil;
            bpoly_fillet_press_armed_ = true;
            bpoly_press_idx_ = hover_fil;
            bpoly_press_pos_ = mio.MousePos;
            camera_dirty_ = true;
            return true;
        }
        if (hover_v >= 0) {
            sel_.bpoly_vert_idx = hover_v;
            if (mio.KeyAlt) bpoly_fillet_press_armed_ = true;
            else bpoly_vert_press_armed_ = true;
            bpoly_press_idx_ = hover_v;
            bpoly_press_pos_ = mio.MousePos;
            camera_dirty_ = true;
            last_status_ = "BPoly Vertex v" + std::to_string(hover_v);
            return true;
        }
        const bool want_edge_insert =
            (mio.KeyCtrl && !mio.KeyShift && !mio.KeyAlt) ||
            ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
        if (want_edge_insert) {
            float edge_u = 0.5f;
            const int32_t best_e = find_best_edge(12.0f, edge_u);
            if (best_e >= 0) {
                std::array<float, 2> nxy{};
                if (ray_to_bpoly_xy(mio.MousePos.x, mio.MousePos.y, nxy)) {
                    BPolyVertUI nv{};
                    nv.x = nxy[0];
                    nv.y = nxy[1];
                    nv.smooth = verts[static_cast<size_t>(best_e)].smooth ||
                                verts[(static_cast<size_t>(best_e) + 1u) % npts].smooth;
                    verts.insert(verts.begin() + best_e + 1, nv);
                    sel_.bpoly_vert_idx = best_e + 1;
                    write_bpoly_ui(*op, verts);
                    sync_document_to_engine("Insert BPoly Vertex", true, false);
                    return true;
                }
            }
        }
    }
    return false;
}

bool StudioApp::draw_view_cube_and_handle_input(ImDrawList* dl,
                                                 const sdf_engine::CameraView& cam_view,
                                                 const StudioViewportRect& vp,
                                                 bool viewport_hovered) {
    if (!dl || vp.w < 200.0f || vp.h < 160.0f) return false;
    if (debug_view_ == sdf_engine::DebugView::PathRender) return false;

    const float cx = vp.x + vp.w - 46.0f;
    const float cy = vp.y + 48.0f;
    const float h = 19.0f;
    const std::array<float, 3> to_cam{-cam_view.forward[0], -cam_view.forward[1], -cam_view.forward[2]};

    auto dot3 = [](const std::array<float, 3>& a, const std::array<float, 3>& b) {
        return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    };
    auto proj_pt = [&](const std::array<float, 3>& p) -> ImVec2 {
        return ImVec2(cx + dot3(p, cam_view.right) * h,
                      cy - dot3(p, cam_view.up) * h);
    };

    struct CubeFace {
        int id;
        const char* label;
        std::array<float, 3> n;
        std::array<float, 3> u;
        std::array<float, 3> v;
        ImU32 fill_col;
        float depth = 0.0f;
        ImVec2 q[4]{};
        ImVec2 center{};
    };
    std::array<CubeFace, 6> faces{{
        {0, "FRT", { 0.0f,  0.0f,  1.0f}, { 1.0f, 0.0f,  0.0f}, {0.0f, 1.0f,  0.0f}, IM_COL32(62, 108, 178, 220)},
        {1, "BCK", { 0.0f,  0.0f, -1.0f}, {-1.0f, 0.0f,  0.0f}, {0.0f, 1.0f,  0.0f}, IM_COL32(50,  80, 128, 220)},
        {2, "LFT", {-1.0f,  0.0f,  0.0f}, { 0.0f, 0.0f,  1.0f}, {0.0f, 1.0f,  0.0f}, IM_COL32(148, 66,  66, 220)},
        {3, "RGT", { 1.0f,  0.0f,  0.0f}, { 0.0f, 0.0f, -1.0f}, {0.0f, 1.0f,  0.0f}, IM_COL32(182, 76,  76, 220)},
        {4, "TOP", { 0.0f,  1.0f,  0.0f}, { 1.0f, 0.0f,  0.0f}, {0.0f, 0.0f, -1.0f}, IM_COL32(58, 152, 102, 220)},
        {5, "BOT", { 0.0f, -1.0f,  0.0f}, { 1.0f, 0.0f,  0.0f}, {0.0f, 0.0f,  1.0f}, IM_COL32(46, 112,  76, 220)},
    }};

    std::vector<CubeFace> vis;
    vis.reserve(6);
    for (auto& f : faces) {
        const float nd = dot3(f.n, to_cam);
        if (nd <= 0.02f) continue;
        f.depth = nd;
        auto mk = [&](float su, float sv) -> std::array<float, 3> {
            return {
                f.n[0] + f.u[0] * su + f.v[0] * sv,
                f.n[1] + f.u[1] * su + f.v[1] * sv,
                f.n[2] + f.u[2] * su + f.v[2] * sv,
            };
        };
        f.q[0] = proj_pt(mk(-1.0f, -1.0f));
        f.q[1] = proj_pt(mk( 1.0f, -1.0f));
        f.q[2] = proj_pt(mk( 1.0f,  1.0f));
        f.q[3] = proj_pt(mk(-1.0f,  1.0f));
        f.center = proj_pt(f.n);
        vis.push_back(f);
    }
    std::sort(vis.begin(), vis.end(), [](const CubeFace& a, const CubeFace& b) {
        return a.depth < b.depth;
    });

    auto pt_in_quad = [](const ImVec2& m, const ImVec2 q[4]) -> bool {
        int pos = 0, neg = 0;
        for (int i = 0; i < 4; ++i) {
            const ImVec2& a = q[i];
            const ImVec2& b = q[(i + 1) & 3];
            const float c = (b.x - a.x) * (m.y - a.y) - (b.y - a.y) * (m.x - a.x);
            if (c >= 0.0f) ++pos;
            if (c <= 0.0f) ++neg;
        }
        return (pos == 4 || neg == 4);
    };

    const ImGuiIO& mio = ImGui::GetIO();
    int hover_face = -1;
    const ImVec2 iso_btn_min(cx - 20.0f, cy + 28.0f);
    const ImVec2 iso_btn_max(cx + 20.0f, cy + 44.0f);
    const bool hover_iso = viewport_hovered &&
                           mio.MousePos.x >= iso_btn_min.x && mio.MousePos.x <= iso_btn_max.x &&
                           mio.MousePos.y >= iso_btn_min.y && mio.MousePos.y <= iso_btn_max.y;

    if (viewport_hovered && !hover_iso) {
        for (int i = static_cast<int>(vis.size()) - 1; i >= 0; --i) {
            if (pt_in_quad(mio.MousePos, vis[static_cast<size_t>(i)].q)) {
                hover_face = vis[static_cast<size_t>(i)].id;
                break;
            }
        }
    }

    dl->AddCircleFilled(ImVec2(cx, cy), 33.0f, IM_COL32(18, 22, 28, 130));
    dl->AddCircle(ImVec2(cx, cy), 33.0f, IM_COL32(95, 110, 128, 120), 32, 1.0f);
    for (const auto& f : vis) {
        const bool hov = (f.id == hover_face);
        const ImU32 fill = hov ? IM_COL32(92, 168, 255, 245) : f.fill_col;
        const ImU32 edge = hov ? IM_COL32(255, 255, 255, 255) : IM_COL32(215, 224, 236, 200);
        dl->AddQuadFilled(f.q[0], f.q[1], f.q[2], f.q[3], fill);
        dl->AddQuad(f.q[0], f.q[1], f.q[2], f.q[3], edge, hov ? 1.8f : 1.1f);
        if (f.depth > 0.25f) {
            const ImVec2 ts = ImGui::CalcTextSize(f.label);
            dl->AddText(ImVec2(f.center.x - ts.x * 0.5f, f.center.y - ts.y * 0.5f),
                        IM_COL32(250, 252, 255, 245), f.label);
        }
    }

    // ISO button below cube
    dl->AddRectFilled(iso_btn_min, iso_btn_max, hover_iso ? IM_COL32(76, 144, 246, 235) : IM_COL32(34, 40, 48, 205), 3.0f);
    dl->AddRect(iso_btn_min, iso_btn_max, IM_COL32(120, 135, 155, 180), 3.0f, 0, 1.0f);
    {
        const ImVec2 ts = ImGui::CalcTextSize("ISO");
        dl->AddText(ImVec2(cx - ts.x * 0.5f, iso_btn_min.y + 1.0f), IM_COL32(236, 242, 250, 245), "ISO");
    }

    const bool over_widget = (hover_face >= 0) || hover_iso ||
                             (std::hypot(mio.MousePos.x - cx, mio.MousePos.y - cy) <= 34.0f);
    if (viewport_hovered && (hover_face >= 0 || hover_iso) && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (hover_iso) {
            snap_camera_to_view_cube(6);
        } else {
            snap_camera_to_view_cube(hover_face);
        }
        return true;
    }
    return over_widget && ImGui::IsMouseDown(ImGuiMouseButton_Left);
}

bool StudioApp::draw_loft_sections_overlay_and_handle_input(ImDrawList* dl,
                                                            const sdf_engine::CameraView& cam_view,
                                                            const StudioViewportRect& vp,
                                                            bool viewport_hovered,
                                                            bool gizmo_busy) {
    if (!dl || !sel_.shape_mode || sel_.object_id == 0u || sel_.op_id == 0u) {
        loft_vert_dragging_ = false;
        loft_vert_press_armed_ = false;
        loft_press_station_ = -1;
        loft_press_vert_ = -1;
        return false;
    }
    auto* obj = doc::find_object(doc_, sel_.object_id);
    auto* grp = obj ? doc::find_group_by_cid(doc_, obj->cid) : nullptr;
    auto* op = grp ? doc::find_op_recursive(grp->ops, sel_.op_id) : nullptr;
    if (!op || !doc::is_curve_op_type(op->type) ||
        op->tube_struct_mode != doc::TubeStructMode::Loft ||
        op->curve_points.empty() || op->tube_loft_stations.empty()) {
        loft_vert_dragging_ = false;
        loft_vert_press_armed_ = false;
        loft_press_station_ = -1;
        loft_press_vert_ = -1;
        return false;
    }
    if (sel_.tube_sub_mode == doc::CurveEditSubMode::Spine) {
        loft_vert_dragging_ = false;
        loft_vert_press_armed_ = false;
        return false;
    }

    auto dot_v = [](const std::array<float, 3>& a, const std::array<float, 3>& b) -> float {
        return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    };
    auto seg_dist_px = [](ImVec2 p, ImVec2 a, ImVec2 b, float& out_t) -> float {
        const float dx = b.x - a.x, dy = b.y - a.y;
        const float dd = dx * dx + dy * dy;
        out_t = (dd > 1e-4f) ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / dd, 0.0f, 1.0f) : 0.0f;
        const float px = a.x + dx * out_t, py = a.y + dy * out_t;
        return std::hypot(p.x - px, p.y - py);
    };

    const ImGuiIO& mio = ImGui::GetIO();
    const size_t n_st = op->tube_loft_stations.size();
    std::vector<doc::EvaluatedTubeWorldFrame> st_frames(n_st);
    std::vector<bool> st_frame_ok(n_st, false);
    for (size_t k = 0u; k < n_st; ++k) {
        const auto& st = op->tube_loft_stations[k];
        st_frame_ok[k] = doc::evaluate_tube_loft_station_world_frame(
            doc_, sel_.object_id, *op, st.u, st.roll_rad, st_frames[k]) && st_frames[k].valid;
    }

    const bool full_sections = (sel_.tube_sub_mode == doc::CurveEditSubMode::Sections);
    int32_t hover_vert = -1;
    int32_t hover_station_rim = -1;
    float best_v_dist = 12.0f;
    float best_rim_dist = 12.0f;
    float active_rx = 1.0f, active_ry = 1.0f;

    // Draw station cross-section rings & collect interactive vertex / rim handles
    for (size_t k = 0u; k < n_st; ++k) {
        if (!st_frame_ok[k]) continue;
        const auto& st = op->tube_loft_stations[k];
        const auto& wf = st_frames[k];
        const float rx = std::max(0.05f, wf.radius_mm * st.scale_x);
        const float ry = std::max(0.05f, wf.radius_mm * st.scale_y);
        const bool is_active = full_sections && (static_cast<int32_t>(k) == sel_.loft_station_idx);
        if (is_active) {
            active_rx = rx;
            active_ry = ry;
        }

        const auto contour = doc::build_loft_station_contour(st.verts, st.round_v);
        if (contour.valid && !contour.segments.empty()) {
            std::vector<ImVec2> poly_px;
            poly_px.reserve(contour.segments.size());
            bool all_ok = true;
            for (const auto& sg : contour.segments) {
                const std::array<float, 3> wp{
                    wf.pos_world[0] + wf.normal_world[0] * (sg.ax * rx) + wf.binormal_world[0] * (sg.ay * ry),
                    wf.pos_world[1] + wf.normal_world[1] * (sg.ax * rx) + wf.binormal_world[1] * (sg.ay * ry),
                    wf.pos_world[2] + wf.normal_world[2] * (sg.ax * rx) + wf.binormal_world[2] * (sg.ay * ry),
                };
                ImVec2 sc{};
                if (!project_world_to_screen(cam_view, vp, wp, sc)) {
                    all_ok = false;
                    break;
                }
                poly_px.push_back(sc);
            }
            if (all_ok && poly_px.size() >= 3u) {
                const ImU32 ring_col = is_active
                    ? IM_COL32(255, 204, 72, 245)
                    : (full_sections ? IM_COL32(95, 195, 255, 175) : IM_COL32(95, 195, 255, 105));
                dl->AddPolyline(poly_px.data(), static_cast<int>(poly_px.size()), ring_col,
                                ImDrawFlags_Closed, is_active ? 2.4f : 1.3f);
            }
        }

        // Station rim handle (visible on all stations so user can click directly onto another section)
        const std::array<float, 3> rim_w{
            wf.pos_world[0] + wf.normal_world[0] * rx,
            wf.pos_world[1] + wf.normal_world[1] * rx,
            wf.pos_world[2] + wf.normal_world[2] * rx,
        };
        ImVec2 rim_sc{};
        if (project_world_to_screen(cam_view, vp, rim_w, rim_sc)) {
            const float dr = std::hypot(mio.MousePos.x - rim_sc.x, mio.MousePos.y - rim_sc.y);
            if (!is_active && viewport_hovered && !pen_machine_.config().enabled && dr < best_rim_dist) {
                best_rim_dist = dr;
                hover_station_rim = static_cast<int32_t>(k);
            }
            if (full_sections || dr < 24.0f) {
                dl->AddCircleFilled(rim_sc, is_active ? 4.5f : 4.0f,
                                    is_active ? IM_COL32(255, 195, 65, 225) : IM_COL32(95, 200, 255, 210));
                if (!is_active) {
                    char s_lbl[12]{};
                    std::snprintf(s_lbl, sizeof(s_lbl), "S%zu", k);
                    dl->AddText(ImVec2(rim_sc.x + 6.0f, rim_sc.y - 6.0f), IM_COL32(145, 215, 255, 225), s_lbl);
                }
            }
        }

        if (is_active) {
            for (size_t vi = 0u; vi < st.verts.size(); ++vi) {
                const auto& pt = st.verts[vi];
                const std::array<float, 3> wp{
                    wf.pos_world[0] + wf.normal_world[0] * (pt[0] * rx) + wf.binormal_world[0] * (pt[1] * ry),
                    wf.pos_world[1] + wf.normal_world[1] * (pt[0] * rx) + wf.binormal_world[1] * (pt[1] * ry),
                    wf.pos_world[2] + wf.normal_world[2] * (pt[0] * rx) + wf.binormal_world[2] * (pt[1] * ry),
                };
                ImVec2 sc{};
                if (!project_world_to_screen(cam_view, vp, wp, sc)) continue;
                const float d = std::hypot(mio.MousePos.x - sc.x, mio.MousePos.y - sc.y);
                if (viewport_hovered && !pen_machine_.config().enabled && d < best_v_dist) {
                    best_v_dist = d;
                    hover_vert = static_cast<int32_t>(vi);
                }
                const bool is_vsel = (static_cast<int32_t>(vi) == sel_.loft_vert_idx);
                if (d < 12.0f || is_vsel) {
                    dl->AddCircle(sc, is_vsel ? 8.5f : 7.0f, IM_COL32(255, 225, 90, 235), 14, 1.5f);
                }
                dl->AddCircleFilled(sc, is_vsel ? 6.0f : 4.8f,
                                    is_vsel ? IM_COL32(255, 210, 48, 255) : IM_COL32(115, 225, 255, 245));
                dl->AddCircle(sc, is_vsel ? 6.0f : 4.8f, IM_COL32(14, 18, 24, 240), 14, 1.2f);
            }
        }
    }

    auto apply_ray_drag = [&](int32_t st_idx, int32_t v_idx) {
        if (st_idx < 0 || static_cast<size_t>(st_idx) >= op->tube_loft_stations.size()) return;
        auto& st = op->tube_loft_stations[static_cast<size_t>(st_idx)];
        if (v_idx < 0 || static_cast<size_t>(v_idx) >= st.verts.size()) return;
        const StudioRay ray = screen_ray(cam_view, vp, mio.MousePos.x, mio.MousePos.y);
        const float denom = dot_v(ray.d, loft_drag_plane_n_);
        if (std::abs(denom) < 1e-6f) return;
        const std::array<float, 3> delta_o{
            loft_drag_frame_.pos_world[0] - ray.o[0],
            loft_drag_frame_.pos_world[1] - ray.o[1],
            loft_drag_frame_.pos_world[2] - ray.o[2],
        };
        const float t_hit = dot_v(delta_o, loft_drag_plane_n_) / denom;
        if (!(t_hit > 0.0f && std::isfinite(t_hit))) return;
        const std::array<float, 3> rel{
            ray.o[0] + ray.d[0] * t_hit - loft_drag_frame_.pos_world[0],
            ray.o[1] + ray.d[1] * t_hit - loft_drag_frame_.pos_world[1],
            ray.o[2] + ray.d[2] * t_hit - loft_drag_frame_.pos_world[2],
        };
        const float rx = std::max(0.05f, loft_drag_frame_.radius_mm * st.scale_x);
        const float ry = std::max(0.05f, loft_drag_frame_.radius_mm * st.scale_y);
        st.verts[static_cast<size_t>(v_idx)][0] = std::clamp(dot_v(rel, loft_drag_frame_.normal_world) / rx, -6.0f, 6.0f);
        st.verts[static_cast<size_t>(v_idx)][1] = std::clamp(dot_v(rel, loft_drag_frame_.binormal_world) / ry, -6.0f, 6.0f);
        sync_document_to_engine("", false, false);
        camera_dirty_ = true;
    };

    if (loft_vert_dragging_) {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
            loft_press_station_ < 0 || static_cast<size_t>(loft_press_station_) >= op->tube_loft_stations.size()) {
            history_.commit_drag(doc_, sel_);
            loft_vert_dragging_ = false;
            loft_press_station_ = -1;
            loft_press_vert_ = -1;
            camera_dirty_ = true;
        } else if (std::abs(mio.MouseDelta.x) > 0.1f || std::abs(mio.MouseDelta.y) > 0.1f) {
            apply_ray_drag(loft_press_station_, loft_press_vert_);
        }
        return true;
    }

    if (loft_vert_press_armed_) {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
            loft_press_station_ < 0 || static_cast<size_t>(loft_press_station_) >= op->tube_loft_stations.size()) {
            loft_vert_press_armed_ = false;
            loft_press_station_ = -1;
            loft_press_vert_ = -1;
        } else if (std::hypot(mio.MousePos.x - loft_press_pos_.x, mio.MousePos.y - loft_press_pos_.y) >= 4.0f) {
            loft_vert_dragging_ = true;
            loft_vert_press_armed_ = false;
            history_.begin_drag("Drag Loft Section Vertex", doc_, sel_);
            apply_ray_drag(loft_press_station_, loft_press_vert_);
        }
        return true;
    }

    if (viewport_hovered && !gizmo_busy && !pen_machine_.config().enabled && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (full_sections && hover_vert >= 0 && sel_.loft_station_idx >= 0 &&
            static_cast<size_t>(sel_.loft_station_idx) < n_st && st_frame_ok[static_cast<size_t>(sel_.loft_station_idx)]) {
            sel_.loft_vert_idx = hover_vert;
            camera_dirty_ = true;
            if (!mio.KeyShift && !mio.KeyAlt && !mio.KeyCtrl) {
                loft_drag_frame_ = st_frames[static_cast<size_t>(sel_.loft_station_idx)];
                const StudioRay ray0 = screen_ray(cam_view, vp, mio.MousePos.x, mio.MousePos.y);
                loft_drag_plane_n_ = (std::abs(dot_v(ray0.d, loft_drag_frame_.tangent_world)) >= 0.08f)
                                         ? loft_drag_frame_.tangent_world
                                         : cam_view.forward;
                loft_vert_press_armed_ = true;
                loft_press_station_ = sel_.loft_station_idx;
                loft_press_vert_ = hover_vert;
                loft_press_pos_ = mio.MousePos;
                last_status_ = "Loft S" + std::to_string(sel_.loft_station_idx) + " v" + std::to_string(hover_vert);
            }
            return true;
        }

        if (hover_station_rim >= 0 && !mio.KeyCtrl && !mio.KeyShift && !mio.KeyAlt) {
            set_selected_loft_station(hover_station_rim);
            last_status_ = "Loft Station S" + std::to_string(hover_station_rim);
            return true;
        }

        if (full_sections && mio.KeyCtrl && !mio.KeyShift && !mio.KeyAlt) {
            // 1) Ctrl+Click near active station contour edge -> insert vertex on active station
            if (sel_.loft_station_idx >= 0 && static_cast<size_t>(sel_.loft_station_idx) < n_st &&
                st_frame_ok[static_cast<size_t>(sel_.loft_station_idx)]) {
                auto& st = op->tube_loft_stations[static_cast<size_t>(sel_.loft_station_idx)];
                if (st.verts.size() >= 3u && st.verts.size() < doc::kMaxLoftVerts) {
                    const auto& wf = st_frames[static_cast<size_t>(sel_.loft_station_idx)];
                    int32_t best_edge = -1;
                    float best_et = 0.5f;
                    float best_ed = 14.0f;
                    for (size_t vi = 0u; vi < st.verts.size(); ++vi) {
                        const size_t vj = (vi + 1u) % st.verts.size();
                        const auto& pa = st.verts[vi];
                        const auto& pb = st.verts[vj];
                        const std::array<float, 3> wa{
                            wf.pos_world[0] + wf.normal_world[0] * (pa[0] * active_rx) + wf.binormal_world[0] * (pa[1] * active_ry),
                            wf.pos_world[1] + wf.normal_world[1] * (pa[0] * active_rx) + wf.binormal_world[1] * (pa[1] * active_ry),
                            wf.pos_world[2] + wf.normal_world[2] * (pa[0] * active_rx) + wf.binormal_world[2] * (pa[1] * active_ry),
                        };
                        const std::array<float, 3> wb{
                            wf.pos_world[0] + wf.normal_world[0] * (pb[0] * active_rx) + wf.binormal_world[0] * (pb[1] * active_ry),
                            wf.pos_world[1] + wf.normal_world[1] * (pb[0] * active_rx) + wf.binormal_world[1] * (pb[1] * active_ry),
                            wf.pos_world[2] + wf.normal_world[2] * (pb[0] * active_rx) + wf.binormal_world[2] * (pb[1] * active_ry),
                        };
                        ImVec2 sa{}, sb{};
                        if (project_world_to_screen(cam_view, vp, wa, sa) &&
                            project_world_to_screen(cam_view, vp, wb, sb)) {
                            float ft = 0.5f;
                            const float ed = seg_dist_px(mio.MousePos, sa, sb, ft);
                            if (ed < best_ed) {
                                best_ed = ed;
                                best_edge = static_cast<int32_t>(vi);
                                best_et = ft;
                            }
                        }
                    }
                    if (best_edge >= 0) {
                        const size_t i0 = static_cast<size_t>(best_edge);
                        const size_t i1 = (i0 + 1u) % st.verts.size();
                        const auto& pa = st.verts[i0];
                        const auto& pb = st.verts[i1];
                        const std::array<float, 3> nv{
                            pa[0] + (pb[0] - pa[0]) * best_et,
                            pa[1] + (pb[1] - pa[1]) * best_et,
                            pa[2] + (pb[2] - pa[2]) * best_et,
                        };
                        st.verts.insert(st.verts.begin() + static_cast<ptrdiff_t>(i0 + 1u), nv);
                        sel_.loft_vert_idx = static_cast<int32_t>(i0 + 1u);
                        sync_document_to_engine("Ctrl+Click Insert Loft Vertex", true, false);
                        return true;
                    }
                }
            }

            // 2) Ctrl+Click along spine -> insert new interpolated Loft station at closest spine u
            std::vector<doc::EvaluatedTubeWorldFrame> smp;
            if (doc::sample_tube_spine_world(doc_, sel_.object_id, *op, 12u, smp) && smp.size() >= 2u &&
                op->tube_loft_stations.size() < doc::kMaxLoftStations) {
                float best_d = 1.0e9f;
                float best_u = 0.5f;
                for (size_t i = 0u; i + 1u < smp.size(); ++i) {
                    ImVec2 sa{}, sb{};
                    if (project_world_to_screen(cam_view, vp, smp[i].pos_world, sa) &&
                        project_world_to_screen(cam_view, vp, smp[i + 1u].pos_world, sb)) {
                        float ft = 0.5f;
                        const float d = seg_dist_px(mio.MousePos, sa, sb, ft);
                        if (d < best_d) {
                            best_d = d;
                            best_u = smp[i].u + (smp[i + 1u].u - smp[i].u) * ft;
                        }
                    }
                }
                const int32_t new_st = doc::insert_loft_station_sorted(*op, best_u);
                if (new_st >= 0) {
                    sel_.loft_station_idx = new_st;
                    sel_.loft_vert_idx = -1;
                    sync_document_to_engine("Ctrl+Click Add Loft Section", true, false);
                    last_status_ = "Inserted Loft S" + std::to_string(new_st);
                    return true;
                }
            }
        }
    }
    return false;
}

bool StudioApp::draw_ruler_and_bounds_overlay(ImDrawList* dl,
                                              const sdf_engine::CameraView& cam_view,
                                              const StudioViewportRect& vp,
                                              bool viewport_hovered,
                                              bool gizmo_busy) {
    if (!dl || vp.w < 16.0f || vp.h < 16.0f) return false;

    // 1) rm_bo: 3D Bounding Box Outline around selected object / shape
    if (show_bounds_outline_ && sel_.object_id != 0u && debug_view_ != sdf_engine::DebugView::PathRender) {
        std::array<float, 3> bmin{}, bmax{};
        const bool single_op = sel_.shape_mode && (sel_.op_id != 0u);
        if (compute_isolated_bounds(doc_, sel_.object_id, sel_.op_id, single_op, bmin, bmax)) {
            std::array<ImVec2, 8> sc{};
            std::array<bool, 8> ok{};
            for (int c = 0; c < 8; ++c) {
                const std::array<float, 3> p{
                    (c & 1) ? bmax[0] : bmin[0],
                    (c & 2) ? bmax[1] : bmin[1],
                    (c & 4) ? bmax[2] : bmin[2],
                };
                ok[size_t(c)] = project_world_to_screen(cam_view, vp, p, sc[size_t(c)]);
            }
            constexpr int kEdges[12][2] = {
                {0, 1}, {1, 3}, {3, 2}, {2, 0},
                {4, 5}, {5, 7}, {7, 6}, {6, 4},
                {0, 4}, {1, 5}, {2, 6}, {3, 7},
            };
            const ImU32 bcol = IM_COL32(255, 196, 68, 225);
            for (const auto& e : kEdges) {
                if (ok[size_t(e[0])] && ok[size_t(e[1])]) {
                    dl->AddLine(sc[size_t(e[0])], sc[size_t(e[1])], bcol, 1.5f);
                }
            }
            if (ok[7]) {
                char dim_txt[72]{};
                std::snprintf(dim_txt, sizeof(dim_txt), "%.1f x %.1f x %.1f mm",
                              bmax[0] - bmin[0], bmax[1] - bmin[1], bmax[2] - bmin[2]);
                const ImVec2 ts = ImGui::CalcTextSize(dim_txt);
                const ImVec2 tp(std::clamp(sc[7].x + 6.0f, vp.x + 6.0f, vp.x + vp.w - ts.x - 10.0f),
                                std::clamp(sc[7].y - 18.0f, vp.y + 42.0f, vp.y + vp.h - 24.0f));
                dl->AddRectFilled(ImVec2(tp.x - 4.0f, tp.y - 2.0f), ImVec2(tp.x + ts.x + 4.0f, tp.y + ts.y + 2.0f),
                                  IM_COL32(22, 26, 32, 210), 3.0f);
                dl->AddText(tp, IM_COL32(255, 212, 102, 250), dim_txt);
            }
        }
    }

    // 2) 3D Ruler interaction and overlay line
    const ImGuiIO& mio = ImGui::GetIO();
    bool consumed = false;
    if (ruler_active_ && viewport_hovered && !gizmo_busy && !pen_machine_.config().enabled) {
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            pick_ruler_point_at_viewport_pos(mio.MousePos.x, mio.MousePos.y);
            consumed = true;
        }
    }

    if (ruler_stage_ >= 1u) {
        std::array<float, 3> end_pt = ruler_p1_;
        if (ruler_stage_ == 1u && ruler_active_ && viewport_hovered) {
            uint32_t px = 0u, py = 0u;
            const uint32_t ew = host_.engine().output_width();
            const uint32_t eh = host_.engine().output_height();
            bool live_ok = false;
            if (viewport_to_engine_pixel(vp, ew, eh, mio.MousePos.x, mio.MousePos.y, px, py)) {
                const auto hp = host_.engine().pick_surface_fast(px, py);
                if (hp.ok()) {
                    end_pt = {hp.value().point.x, hp.value().point.y, hp.value().point.z};
                    live_ok = true;
                }
            }
            if (!live_ok) {
                const StudioRay ray = screen_ray(cam_view, vp, mio.MousePos.x, mio.MousePos.y);
                if (std::abs(ray.d[1]) > 1e-5f) {
                    const float t = (ruler_p0_[1] - ray.o[1]) / ray.d[1];
                    if (t > 0.05f && t < 5000.0f) {
                        end_pt = {ray.o[0] + t * ray.d[0], ray.o[1] + t * ray.d[1], ray.o[2] + t * ray.d[2]};
                    }
                }
            }
        }
        ImVec2 sa{}, sb{};
        if (project_world_to_screen(cam_view, vp, ruler_p0_, sa) &&
            project_world_to_screen(cam_view, vp, end_pt, sb)) {
            dl->AddLine(sa, sb, IM_COL32(20, 20, 24, 200), 4.0f);
            dl->AddLine(sa, sb, IM_COL32(72, 244, 212, 245), 2.2f);
            dl->AddCircleFilled(sa, 4.5f, IM_COL32(255, 224, 92, 255));
            dl->AddCircleFilled(sb, 4.5f, IM_COL32(72, 244, 212, 255));
            const float dx = std::abs(end_pt[0] - ruler_p0_[0]);
            const float dy = std::abs(end_pt[1] - ruler_p0_[1]);
            const float dz = std::abs(end_pt[2] - ruler_p0_[2]);
            const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            char txt[96]{};
            std::snprintf(txt, sizeof(txt), "%.2f mm (dX:%.1f dY:%.1f dZ:%.1f)", dist, dx, dy, dz);
            const ImVec2 ts = ImGui::CalcTextSize(txt);
            const ImVec2 mid((sa.x + sb.x) * 0.5f - ts.x * 0.5f, (sa.y + sb.y) * 0.5f - ts.y - 10.0f);
            dl->AddRectFilled(ImVec2(mid.x - 5.0f, mid.y - 2.0f), ImVec2(mid.x + ts.x + 5.0f, mid.y + ts.y + 2.0f),
                              IM_COL32(16, 22, 28, 225), 4.0f);
            dl->AddRect(ImVec2(mid.x - 5.0f, mid.y - 2.0f), ImVec2(mid.x + ts.x + 5.0f, mid.y + ts.y + 2.0f),
                        IM_COL32(72, 244, 212, 210), 4.0f, 0, 1.0f);
            dl->AddText(mid, IM_COL32(236, 255, 250, 255), txt);
        }
    }
    return consumed;
}

void StudioApp::draw_gear_inspector(doc::CsgOpNode& op) {
    auto& g = op.gear;
    ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.36f, 1.0f), "Parametric Gear (Z=%u)", static_cast<unsigned>(g.teeth));

    auto gdrag = [&](const char* lbl, bool chg) {
        if (ImGui::IsItemActivated()) history_.begin_drag(lbl, doc_, sel_);
        if (chg) sync_document_to_engine("", false, false);
        if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
    };

    if (begin_prop_table("##GearTbl")) {
        prop_row_label("Kind / Prof");
        {
            const float cw = std::max(34.0f, (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f);
            int gk = static_cast<int>(g.kind);
            ImGui::SetNextItemWidth(cw);
            if (ImGui::Combo("##gk", &gk, "Spur/Helix\0Ring\0Rack\0Herring\0")) {
                g.kind = static_cast<doc::GearKind>(std::clamp(gk, 0, 3));
                sync_document_to_engine("Gear Kind", true, false);
            }
            ImGui::SameLine(0.0f, 4.0f);
            int gp = static_cast<int>(g.profile);
            ImGui::SetNextItemWidth(cw);
            if (ImGui::Combo("##gprof", &gp, "Involute\0Trapezoid\0")) {
                g.profile = static_cast<doc::GearProfile>(std::clamp(gp, 0, 1));
                sync_document_to_engine("Gear Profile", true, false);
            }
        }

        prop_row_label("Teeth (N)");
        int teeth = static_cast<int>(g.teeth);
        if (ImGui::SliderInt("##gN", &teeth, 4, 96, "%d")) {
            g.teeth = static_cast<uint8_t>(std::clamp(teeth, 4, 96));
            sync_document_to_engine("", false, false);
        }
        gdrag("Gear Teeth", false);

        prop_row_label(g.kind == doc::GearKind::Rack ? "Step / Thk" : "PitchR / Thk");
        {
            const float cw = std::max(34.0f, (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f);
            ImGui::SetNextItemWidth(cw);
            gdrag("Gear Pitch R", ImGui::DragFloat("##grp", &g.pitch_radius_mm, 0.25f, 0.5f, 200.0f, "R:%.2f"));
            ImGui::SameLine(0.0f, 4.0f);
            ImGui::SetNextItemWidth(cw);
            gdrag("Gear Thickness", ImGui::DragFloat("##gthk", &g.thickness_mm, 0.2f, 0.5f, 120.0f, "Z:%.2f"));
        }

        prop_row_label("ToothH / Press");
        {
            const float cw = std::max(34.0f, (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f);
            ImGui::SetNextItemWidth(cw);
            gdrag("Gear Tooth H", ImGui::DragFloat("##gth", &g.tooth_height_mm, 0.1f, 0.2f, 30.0f, "H:%.2f"));
            ImGui::SameLine(0.0f, 4.0f);
            ImGui::SetNextItemWidth(cw);
            gdrag("Gear Pressure", ImGui::DragFloat("##gpa", &g.pressure_angle_deg, 0.25f, 10.0f, 35.0f, "%.1f°"));
        }

        prop_row_label("Helix / Bevel");
        {
            const float cw = std::max(34.0f, (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f);
            ImGui::SetNextItemWidth(cw);
            gdrag("Gear Helix", ImGui::DragFloat("##ghlx", &g.helix_angle_deg, 0.5f, -42.0f, 42.0f, "%.1f°"));
            ImGui::SameLine(0.0f, 4.0f);
            ImGui::SetNextItemWidth(cw);
            gdrag("Gear Bevel", ImGui::DragFloat("##gbev", &g.bevel_mm, 0.05f, 0.0f, 5.0f, "Bv:%.2f"));
        }

        prop_row_label(g.kind == doc::GearKind::InternalRing ? "RimR / Tip" : (g.kind == doc::GearKind::Rack ? "Back / Tip" : "BoreR / Tip"));
        {
            const float cw = std::max(34.0f, (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f);
            ImGui::SetNextItemWidth(cw);
            gdrag("Gear Aux R", ImGui::DragFloat("##gbore", &g.bore_radius_mm, 0.1f, 0.0f, 150.0f, "B:%.2f"));
            ImGui::SameLine(0.0f, 4.0f);
            ImGui::SetNextItemWidth(cw);
            gdrag("Gear Tooth Round", ImGui::DragFloat("##gtr", &g.tooth_round_norm, 0.02f, 0.0f, 1.0f, "Tp:%.2f"));
        }

        prop_row_label("Add Ratio");
        gdrag("Gear Add Ratio", ImGui::SliderFloat("##gar", &g.add_ratio, 0.20f, 0.80f, "%.2f"));
        ImGui::EndTable();
    }

    if (g.kind != doc::GearKind::Rack && ImGui::TreeNode("Hub / Keyway / Lighten##ghub")) {
        if (ImGui::Checkbox("Center Hub##ghubon", &g.has_hub)) {
            sync_document_to_engine("Gear Hub", true, false);
        }
        if (g.has_hub) {
            gdrag("Hub R", ImGui::DragFloat("Hub R (mm)", &g.hub_radius_mm, 0.1f, 0.5f, 150.0f, "%.2f"));
            gdrag("Hub T", ImGui::DragFloat("Hub Thick (mm)", &g.hub_thickness_mm, 0.2f, 0.5f, 150.0f, "%.2f"));
            if (ImGui::SliderInt("Hub Material", &g.hub_material, -1, 31)) {
                sync_document_to_engine("Gear Hub Material", true, false);
            }
        }
        gdrag("Keyway W", ImGui::DragFloat("Keyway W (mm)", &g.keyway_width_mm, 0.05f, 0.0f, 20.0f, "%.2f"));
        gdrag("Keyway D", ImGui::DragFloat("Keyway Depth (mm)", &g.keyway_depth_mm, 0.05f, 0.0f, 15.0f, "%.2f"));
        if (ImGui::Checkbox("Web Recess##gwebon", &g.has_web_recess)) {
            sync_document_to_engine("Gear Web Recess", true, false);
        }
        if (g.has_web_recess) {
            gdrag("Web In", ImGui::DragFloat("Web Inner R", &g.web_inner_r_mm, 0.1f, 0.2f, 120.0f, "%.2f"));
            gdrag("Web Out", ImGui::DragFloat("Web Outer R", &g.web_outer_r_mm, 0.1f, 0.4f, 140.0f, "%.2f"));
            gdrag("Web Depth", ImGui::DragFloat("Web Depth", &g.web_depth_mm, 0.05f, 0.1f, 30.0f, "%.2f"));
        }
        int lh = static_cast<int>(g.lighten_holes);
        if (ImGui::SliderInt("Lighten Holes", &lh, 0, 12)) {
            g.lighten_holes = static_cast<uint8_t>(std::clamp(lh, 0, 12));
            sync_document_to_engine("Gear Lighten Holes", true, false);
        }
        if (g.lighten_holes >= 2u) {
            gdrag("Hole R", ImGui::DragFloat("Hole R (mm)", &g.lighten_hole_r_mm, 0.05f, 0.1f, 25.0f, "%.2f"));
        }
        ImGui::TreePop();
    }
}

void StudioApp::draw_contour_inspector(doc::CsgOpNode& op) {
    ImGui::Separator();
    if (op.type == "gear") {
        draw_gear_inspector(op);
    } else if (op.type == "chr") {
        ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.36f, 1.0f), "DirectWrite Font Glyph (Chr)");
        char txt[256]{};
        const std::string cur_t = get_op_extra(op, "chr", get_op_extra(op, "text", "A"));
        std::snprintf(txt, sizeof(txt), "%s", cur_t.c_str());
        if (ImGui::InputText("Text##chr_txt", txt, sizeof(txt))) {
            set_op_extra(op, "chr", txt);
            sync_document_to_engine("Edit Chr Text", true, false);
        }
        static const char* kFonts[] = {
            "Segoe UI", "Arial", "Consolas", "Times New Roman", "Impact", "Georgia", "Trebuchet MS"
        };
        const std::string cur_font = get_op_extra(op, "font", "Segoe UI");
        if (ImGui::BeginCombo("Font##chr_fnt", cur_font.c_str())) {
            for (const char* fn : kFonts) {
                const bool sel_f = (cur_font == fn);
                if (ImGui::Selectable(fn, sel_f)) {
                    set_op_extra(op, "font", fn);
                    sync_document_to_engine("Select Chr Font", true, false);
                }
            }
            ImGui::EndCombo();
        }
        bool is_bold = (get_op_extra(op, "bold", "0") != "0");
        bool is_ital = (get_op_extra(op, "italic", "0") != "0");
        if (ImGui::Checkbox("Bold##chrb", &is_bold)) {
            set_op_extra(op, "bold", is_bold ? "1" : "0");
            sync_document_to_engine("Chr Bold", true, false);
        }
        ImGui::SameLine();
        if (ImGui::Checkbox("Italic##chri", &is_ital)) {
            set_op_extra(op, "italic", is_ital ? "1" : "0");
            sync_document_to_engine("Chr Italic", true, false);
        }
        if (ImGui::Button("Load TTF/OTF Font...")) {
            if (os_dialogs_disabled_) {
                trigger_path_modal(StudioPathAction::OpenFont, "Load Font (.ttf/.otf)", "C:/Windows/Fonts/arial.ttf", op.id);
            } else {
                std::filesystem::path fp;
                if (open_filter_file_dialog(host_.hwnd(), L"Fonts (*.ttf;*.otf;*.ttc)\0*.ttf;*.otf;*.ttc\0All Files (*.*)\0*.*\0",
                                            fp, os_dialogs_disabled_, &os_dialog_blocked_count_, &last_status_)) {
                    set_op_extra(op, "font_path", fp.string());
                    sync_document_to_engine("Load Chr Font File", true, false);
                }
            }
        }
    } else if (op.type == "svg") {
        ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.36f, 1.0f), "SVG Vector Contour (Even-Odd)");
        if (ImGui::SmallButton("Shield")) {
            set_op_extra(op, "svg", "M -10 -12 L 10 -12 L 12 4 L 0 13 L -12 4 Z M -4 -3 L 0 -7 L 4 -3 L 0 3 Z");
            sync_document_to_engine("SVG Preset Shield", true, false);
        }
        ImGui::SameLine(0.0f, 3.0f);
        if (ImGui::SmallButton("Washer")) {
            set_op_extra(op, "svg", "<svg viewBox=\"0 0 100 100\"><circle cx=\"50\" cy=\"50\" r=\"46\"/><rect x=\"30\" y=\"30\" width=\"40\" height=\"40\"/></svg>");
            sync_document_to_engine("SVG Preset Washer", true, false);
        }
        ImGui::SameLine(0.0f, 3.0f);
        if (ImGui::SmallButton("Star")) {
            set_op_extra(op, "svg", "M 50 5 L 62 35 L 95 38 L 69 59 L 78 92 L 50 73 L 22 92 L 31 59 L 5 38 L 38 35 Z");
            sync_document_to_engine("SVG Preset Star", true, false);
        }
        ImGui::SameLine(0.0f, 3.0f);
        if (ImGui::SmallButton("Import SVG...")) {
            if (os_dialogs_disabled_) {
                trigger_path_modal(StudioPathAction::OpenSvg, "Import SVG File", ".work/shape.svg", op.id);
            } else {
                std::filesystem::path sp;
                if (open_filter_file_dialog(host_.hwnd(), L"SVG Vector (*.svg)\0*.svg\0All Files (*.*)\0*.*\0",
                                            sp, os_dialogs_disabled_, &os_dialog_blocked_count_, &last_status_)) {
                    std::ifstream ifs(sp, std::ios::binary);
                    if (ifs) {
                        std::ostringstream ss;
                        ss << ifs.rdbuf();
                        const std::string ext = doc::extract_svg_path_spec_from_xml(ss.str());
                        if (!ext.empty()) {
                            set_op_extra(op, "svg", ext);
                            sync_document_to_engine("Import SVG File", true, false);
                        }
                    }
                }
            }
        }
        char sbuf[1024]{};
        const std::string cur_s = get_op_extra(op, "svg");
        std::snprintf(sbuf, sizeof(sbuf), "%s", cur_s.c_str());
        if (ImGui::InputText("SVG Path d##svgin", sbuf, sizeof(sbuf))) {
            set_op_extra(op, "svg", doc::extract_svg_path_spec_from_xml(sbuf));
            sync_document_to_engine("Edit SVG Path", true, false);
        }
    } else if (op.type == "circle") {
        ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.36f, 1.0f), "Circle / Sector Contour");
        float ang = 360.0f;
        const std::string sa = get_op_extra(op, "angle", "360");
        ang = std::clamp(static_cast<float>(std::strtod(sa.c_str(), nullptr)), 15.0f, 360.0f);
        if (ImGui::SliderFloat("Sweep Angle##ca", &ang, 15.0f, 360.0f, "%.0f deg")) {
            set_op_extra(op, "angle", std::to_string(ang));
            sync_document_to_engine("", false, false);
        }
        if (ImGui::IsItemActivated()) history_.begin_drag("Circle Angle", doc_, sel_);
        if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);

        float st = static_cast<float>(std::strtod(get_op_extra(op, "start_deg", "0").c_str(), nullptr));
        if (ImGui::SliderFloat("Start Angle##cs", &st, 0.0f, 360.0f, "%.0f deg")) {
            set_op_extra(op, "start_deg", std::to_string(st));
            sync_document_to_engine("", false, false);
        }
        if (ImGui::IsItemActivated()) history_.begin_drag("Circle Start", doc_, sel_);
        if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
    } else if (op.type == "bpoly") {
        auto verts = parse_bpoly_ui(op);
        ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.36f, 1.0f), "BPoly Shape & Spline (%zu pts)", verts.size());
        {
            float ext_z = op.transform.s[2] * 2.0f;
            if (ImGui::DragFloat("Size Z (Extrude)##bpextz", &ext_z, 0.25f, 0.1f, 2000.0f, "%.2f")) {
                op.transform.s[2] = std::clamp(0.5f * ext_z, 0.05f, 1000.0f);
                sync_document_to_engine("", false, false);
            }
            if (ImGui::IsItemActivated()) history_.begin_drag("BPoly Size Z", doc_, sel_);
            if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
        }
        {
            const bool whole_bp = (sel_.bpoly_vert_idx < 0);
            if (whole_bp) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.851f, 0.498f, 0.141f, 1.0f));
            if (ImGui::SmallButton("Whole Op##bpwhole")) {
                sel_.bpoly_vert_idx = -1;
                camera_dirty_ = true;
            }
            if (whole_bp) ImGui::PopStyleColor();
            annotate_ui_item("Whole BPoly Shape", "Select Whole Shape gizmo (-1)", whole_bp ? "toggle_active" : "button");
        }
        ImGui::SameLine(0.0f, 3.0f);
        if (ImGui::SmallButton("+Vert")) {
            if (verts.size() >= 3u) {
                const size_t i0 = (sel_.bpoly_vert_idx >= 0)
                    ? static_cast<size_t>(std::clamp(sel_.bpoly_vert_idx, 0, int(verts.size()) - 1))
                    : (verts.size() - 1u);
                const size_t i1 = (i0 + 1u) % verts.size();
                BPolyVertUI nv{};
                nv.x = 0.5f * (verts[i0].x + verts[i1].x);
                nv.y = 0.5f * (verts[i0].y + verts[i1].y);
                nv.r = 0.5f * (verts[i0].r + verts[i1].r);
                nv.smooth = (verts[i0].smooth && verts[i1].smooth);
                verts.insert(verts.begin() + static_cast<ptrdiff_t>(i0 + 1u), nv);
                sel_.bpoly_vert_idx = static_cast<int32_t>(i0 + 1u);
                write_bpoly_ui(op, verts);
                sync_document_to_engine("Add BPoly Vertex", true, false);
            }
        }
        ImGui::SameLine(0.0f, 3.0f);
        ImGui::BeginDisabled(verts.size() <= 3u || sel_.bpoly_vert_idx < 0);
        if (ImGui::SmallButton("-Vert") && verts.size() > 3u && sel_.bpoly_vert_idx >= 0) {
            const size_t i0 = static_cast<size_t>(std::clamp(sel_.bpoly_vert_idx, 0, int(verts.size()) - 1));
            verts.erase(verts.begin() + static_cast<ptrdiff_t>(i0));
            sel_.bpoly_vert_idx = std::clamp(sel_.bpoly_vert_idx, 0, int32_t(verts.size()) - 1);
            write_bpoly_ui(op, verts);
            sync_document_to_engine("Delete BPoly Vertex", true, false);
        }
        ImGui::EndDisabled();
        ImGui::SameLine(0.0f, 3.0f);
        if (ImGui::SmallButton("All Smooth")) {
            for (auto& vt : verts) vt.smooth = true;
            write_bpoly_ui(op, verts);
            sync_document_to_engine("BPoly All Smooth", true, false);
        }
        ImGui::SameLine(0.0f, 3.0f);
        if (ImGui::SmallButton("Sharp")) {
            for (auto& vt : verts) {
                vt.smooth = false;
                vt.hin_x = vt.hin_y = vt.hout_x = vt.hout_y = 0.0f;
            }
            write_bpoly_ui(op, verts);
            sync_document_to_engine("BPoly All Sharp", true, false);
        }
        if (ImGui::SmallButton("C-Bracket")) {
            verts = {{-9,-9,0,1.2f}, {9,-9,0,1.2f}, {9,-3,0,0.4f}, {0,-3,0,1.0f}, {0,3,0,1.0f}, {9,3,0,0.4f}, {9,9,0,1.2f}, {-9,9,0,1.2f}};
            sel_.bpoly_vert_idx = -1;
            write_bpoly_ui(op, verts);
            sync_document_to_engine("BPoly C-Bracket", true, false);
        }
        if (!verts.empty()) {
            if (sel_.bpoly_vert_idx >= static_cast<int32_t>(verts.size())) {
                sel_.bpoly_vert_idx = static_cast<int32_t>(verts.size()) - 1;
            }
            for (size_t i = 0; i < verts.size(); ++i) {
                if (i > 0 && (i % 5u) != 0u) ImGui::SameLine(0.0f, 3.0f);
                char b[16]{};
                std::snprintf(b, sizeof(b), "v%zu", i);
                const bool cur = (static_cast<int32_t>(i) == sel_.bpoly_vert_idx);
                if (cur) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.30f, 0.56f, 0.99f, 1.0f));
                if (ImGui::SmallButton(b)) {
                    sel_.bpoly_vert_idx = static_cast<int32_t>(i);
                    camera_dirty_ = true;
                }
                if (cur) ImGui::PopStyleColor();
            }
            if (sel_.bpoly_vert_idx >= 0 && static_cast<size_t>(sel_.bpoly_vert_idx) < verts.size()) {
                auto& vt = verts[static_cast<size_t>(sel_.bpoly_vert_idx)];
                bool chg = false;
                float xy[2]{vt.x, vt.y};
                if (ImGui::DragFloat2("Vert XY##bpvxy", xy, 0.1f, -500.0f, 500.0f, "%.2f")) {
                    vt.x = xy[0]; vt.y = xy[1]; chg = true;
                }
                if (ImGui::IsItemActivated()) history_.begin_drag("Edit BPoly XY", doc_, sel_);
                if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
                if (ImGui::Checkbox("Smooth Spline Corner##bpsm", &vt.smooth)) {
                    write_bpoly_ui(op, verts);
                    sync_document_to_engine("BPoly Smooth Corner", true, false);
                }
                if (ImGui::DragFloat("Fillet v_r##bpvr", &vt.r, 0.05f, 0.0f, 200.0f, "%.2f")) {
                    vt.r = std::max(0.0f, vt.r); chg = true;
                }
                if (ImGui::IsItemActivated()) history_.begin_drag("Edit BPoly v_r", doc_, sel_);
                if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
                if (vt.smooth) {
                    float hin[2]{vt.hin_x, vt.hin_y};
                    float hout[2]{vt.hout_x, vt.hout_y};
                    if (ImGui::DragFloat2("Handle In##bphin", hin, 0.1f, -250.0f, 250.0f, "%.2f")) {
                        vt.hin_x = hin[0]; vt.hin_y = hin[1]; chg = true;
                    }
                    if (ImGui::IsItemActivated()) history_.begin_drag("BPoly Handle In", doc_, sel_);
                    if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
                    if (ImGui::DragFloat2("Handle Out##bphout", hout, 0.1f, -250.0f, 250.0f, "%.2f")) {
                        vt.hout_x = hout[0]; vt.hout_y = hout[1]; chg = true;
                    }
                    if (ImGui::IsItemActivated()) history_.begin_drag("BPoly Handle Out", doc_, sel_);
                    if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
                    if (ImGui::SmallButton("Auto Tangent##bpautoh")) {
                        vt.hin_x = vt.hin_y = vt.hout_x = vt.hout_y = 0.0f;
                        write_bpoly_ui(op, verts);
                        sync_document_to_engine("BPoly Auto Tangent", true, false);
                    }
                }
                if (chg) {
                    write_bpoly_ui(op, verts);
                    sync_document_to_engine("", false, false);
                }
            } else {
                ImGui::TextDisabled("Whole Shape (-1) active. Click a dot or v#; Ctrl+Click edge inserts.");
            }
        }
    }
}

void StudioApp::draw_material_shader_controls(doc::ObjectNode* obj, bool show_quick_bar) {
    if (!obj) return;
    if (doc_.materials.empty()) doc_.materials.resize(1);
    const ImTextureID atlas = host_.icon_atlas_texture_id();
    const float aw = std::max(120.0f, ImGui::GetContentRegionAvail().x);
    const float sp = ImGui::GetStyle().ItemSpacing.x;

    if (show_quick_bar) {
        const bool is_shaded = (debug_view_ == sdf_engine::DebugView::Shaded);
        const float qb_w = std::max(45.0f, (aw - sp) * 0.5f);
        if (studio_icon_button(atlas, "##ShViewSh", StudioIconId::ViewRender, ImVec2(qb_w, 22.0f), 14.0f,
                               is_shaded ? "Shaded PBR" : "Clay -> Shd", is_shaded, ImVec4(0.227f, 0.494f, 0.941f, 1.0f))) {
            set_debug_view(is_shaded ? sdf_engine::DebugView::Clay : sdf_engine::DebugView::Shaded);
        }
        ImGui::SameLine(0.0f, sp);
        if (studio_icon_button(atlas, "##PickMatEye", StudioIconId::Eyedropper, ImVec2(qb_w, 22.0f), 14.0f,
                               eyedropper_armed_ ? "Click..." : "Pick Mat", eyedropper_armed_, ImVec4(0.180f, 0.722f, 0.541f, 1.0f))) {
            eyedropper_armed_ = !eyedropper_armed_;
            last_status_ = eyedropper_armed_ ? "Eyedropper: click surface in viewport to sample Material & Color" : "Eyedropper cancelled";
        }
    } else {
        if (studio_icon_button(atlas, "##PickMatEyeR", StudioIconId::Eyedropper, ImVec2(-1.0f, 22.0f), 14.0f,
                               eyedropper_armed_ ? "Click Surface..." : "Pick Material (Eyedropper)", eyedropper_armed_, ImVec4(0.180f, 0.722f, 0.541f, 1.0f))) {
            eyedropper_armed_ = !eyedropper_armed_;
            last_status_ = eyedropper_armed_ ? "Eyedropper: click surface in viewport to sample Material & Color" : "Eyedropper cancelled";
        }
    }

    doc::GroupDef* sh_grp = doc::find_group_by_cid(doc_, obj->cid);
    doc::CsgOpNode* sh_op = sh_grp ? doc::find_op_recursive(sh_grp->ops, sel_.op_id) : nullptr;
    int op_mtl_slot = -1;
    if (sh_op) {
        for (const auto& ef : sh_op->extra_fields) {
            if (ef.key == "mtl") { op_mtl_slot = std::atoi(ef.value.c_str()); break; }
        }
    }

    // Visual Material Slot Strip (Obj Material + Shape Override)
    const size_t strip_count = std::min<size_t>(6u, std::max<size_t>(4u, doc_.materials.size()));
    ImGui::TextColored(ImVec4(0.69f, 0.72f, 0.78f, 1.0f), "Obj Slot:");
    for (size_t si = 0; si < strip_count; ++si) {
        ImGui::SameLine(0.0f, 2.0f);
        ImGui::PushID(static_cast<int>(2000 + si));
        char sbuf[12];
        std::snprintf(sbuf, sizeof(sbuf), "#%zu", si);
        const bool cur = (obj->mid == si);
        if (cur) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.227f, 0.494f, 0.941f, 1.0f));
        if (ImGui::SmallButton(sbuf)) {
            history_.begin_drag("Object Material ID", doc_, sel_);
            obj->mid = static_cast<uint32_t>(si);
            if (obj->mid >= doc_.materials.size()) doc_.materials.resize(obj->mid + 1u);
            history_.commit_drag(doc_, sel_);
            sync_document_to_engine("", false, false);
        }
        if (cur) ImGui::PopStyleColor();
        ImGui::PopID();
    }
    ImGui::SameLine(0.0f, 4.0f);
    int mid_val = static_cast<int>(obj->mid);
    ImGui::SetNextItemWidth(52.0f);
    if (ImGui::InputInt("##ObjMid", &mid_val, 0, 0)) {
        history_.begin_drag("Object Material ID", doc_, sel_);
        obj->mid = static_cast<uint32_t>(std::clamp(mid_val, 0, 255));
        if (obj->mid >= doc_.materials.size()) doc_.materials.resize(obj->mid + 1u);
        history_.commit_drag(doc_, sel_);
        sync_document_to_engine("", false, false);
    }

    size_t active_mtl_idx = (obj->mid < doc_.materials.size()) ? obj->mid : 0u;
    if (sh_op) {
        int slot_ui = (op_mtl_slot >= 2) ? op_mtl_slot : ((op_mtl_slot == 1) ? static_cast<int>(obj->mid2) : -1);
        ImGui::TextColored(ImVec4(0.69f, 0.72f, 0.78f, 1.0f), "Shape Ovr:");
        ImGui::SameLine(0.0f, 3.0f);
        ImGui::SetNextItemWidth(56.0f);
        if (ImGui::InputInt("##ShapeSlot", &slot_ui, 0, 0)) {
            history_.begin_drag("Shape Material Slot", doc_, sel_);
            sh_op->extra_fields.erase(
                std::remove_if(sh_op->extra_fields.begin(), sh_op->extra_fields.end(),
                               [](const doc::ExtraField& ef) { return ef.key == "mtl"; }),
                sh_op->extra_fields.end());
            if (slot_ui >= 0) {
                const uint32_t uslot = static_cast<uint32_t>(std::min(slot_ui, 255));
                if (uslot >= doc_.materials.size()) doc_.materials.resize(uslot + 1u);
                sh_op->extra_fields.push_back({"mtl", std::to_string(uslot), false});
                if (uslot == 1u) obj->mid2 = std::max(obj->mid2, 1u);
            }
            history_.commit_drag(doc_, sel_);
            sync_document_to_engine("", false, false);
        }
        ImGui::SameLine(0.0f, 3.0f);
        if (ImGui::SmallButton("+New##SlotNew")) {
            if (doc_.materials.size() < 255u) {
                history_.begin_drag("New Shape Material Slot", doc_, sel_);
                const uint32_t nidx = static_cast<uint32_t>(std::max<size_t>(2u, doc_.materials.size()));
                if (nidx >= doc_.materials.size()) doc_.materials.resize(nidx + 1u);
                sh_op->extra_fields.erase(
                    std::remove_if(sh_op->extra_fields.begin(), sh_op->extra_fields.end(),
                                   [](const doc::ExtraField& ef) { return ef.key == "mtl"; }),
                    sh_op->extra_fields.end());
                sh_op->extra_fields.push_back({"mtl", std::to_string(nidx), false});
                history_.commit_drag(doc_, sel_);
                sync_document_to_engine("", false, false);
            }
        }
        ImGui::SameLine(0.0f, 3.0f);
        if (ImGui::SmallButton("Clr##SlotClr") && op_mtl_slot >= 0) {
            history_.begin_drag("Clear Shape Material Slot", doc_, sel_);
            sh_op->extra_fields.erase(
                std::remove_if(sh_op->extra_fields.begin(), sh_op->extra_fields.end(),
                               [](const doc::ExtraField& ef) { return ef.key == "mtl"; }),
                sh_op->extra_fields.end());
            history_.commit_drag(doc_, sel_);
            sync_document_to_engine("", false, false);
        }
        if (op_mtl_slot == 1 && obj->mid2 < doc_.materials.size()) active_mtl_idx = obj->mid2;
        else if (op_mtl_slot >= 2 && static_cast<size_t>(op_mtl_slot) < doc_.materials.size()) active_mtl_idx = static_cast<size_t>(op_mtl_slot);

        if (sh_op->mode == "sub" || sh_op->mode == "difference" ||
            sh_op->mode == "intersect" || sh_op->mode == "inset") {
            const bool has_pal = [&]() {
                for (const auto& ef : sh_op->extra_fields) {
                    if (ef.key == "pal") return true;
                }
                return false;
            }();
            bool paint_cut_ui = sh_op->has_paint_cut
                ? sh_op->paint_cut
                : (sh_op->has_rgb || op_mtl_slot >= 1 || has_pal);
            if (ImGui::Checkbox("Paint Cut Wall##PaintCut", &paint_cut_ui)) {
                sh_op->has_paint_cut = true;
                sh_op->paint_cut = paint_cut_ui;
                sync_document_to_engine("Toggle Paint Cut", true, false);
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Paint interior Sub/Intersect walls using Shape Color or Shape Ovr slot");
            }
        }
    }

    uint32_t used_ops = 0u;
    for (const auto& o : doc_.objects) {
        const doc::GroupDef* og = doc::find_group_by_cid(doc_, o.cid);
        if (!og) continue;
        auto count_slot_ops = [&](auto& self_fn, const std::vector<doc::CsgOpNode>& ops) -> void {
            for (const auto& nop : ops) {
                int nmtl = -1;
                for (const auto& ef : nop.extra_fields) {
                    if (ef.key == "mtl") { nmtl = std::atoi(ef.value.c_str()); break; }
                }
                size_t eff_slot = (o.mid < doc_.materials.size()) ? o.mid : 0u;
                if (nmtl == 1 && o.mid2 < doc_.materials.size()) eff_slot = o.mid2;
                else if (nmtl >= 2 && static_cast<size_t>(nmtl) < doc_.materials.size()) eff_slot = static_cast<size_t>(nmtl);
                if (eff_slot == active_mtl_idx) ++used_ops;
                self_fn(self_fn, nop.children);
            }
        };
        count_slot_ops(count_slot_ops, og->ops);
    }

    doc::MaterialDef& mdef = doc_.materials[active_mtl_idx];
    ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.38f, 1.0f), "Editing Slot #%zu%s (%u ops)",
                       active_mtl_idx, mdef.name.empty() ? "" : (" " + mdef.name).c_str(), used_ops);
    ImGui::TextDisabled("Priority: Shape Color > Shape Ovr > Obj Slot");

    // 12 PBR Material Presets with live swatch indicator dot
    const int pcols = (aw >= 220.0f) ? 3 : 2;
    const float pw = std::max(48.0f, (aw - float(pcols - 1) * 3.0f) / float(pcols));
    for (int pi = 0; pi < 12; ++pi) {
        const auto& pr = kMaterialPresets[pi];
        ImGui::PushID(100 + pi);
        const bool is_cur = (mdef.name == pr.label);
        if (is_cur) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.227f, 0.494f, 0.941f, 1.0f));
        else ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.155f, 0.172f, 0.212f, 1.0f));
        if (ImGui::Button("##mprb", ImVec2(pw, 20.0f))) {
            apply_material_preset(active_mtl_idx, pi);
        }
        ImGui::PopStyleColor();
        annotate_ui_item(pr.label, "Apply PBR material preset to active slot", is_cur ? "toggle_active" : "button", pr.label);
        const ImVec2 b0 = ImGui::GetItemRectMin();
        const ImVec2 b1 = ImGui::GetItemRectMax();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->PushClipRect(b0, b1, true);
        dl->AddRectFilled(ImVec2(b0.x + 4.0f, b0.y + 5.0f), ImVec2(b0.x + 13.0f, b0.y + 15.0f),
                          ImGui::ColorConvertFloat4ToU32(ImVec4(pr.alb[0], pr.alb[1], pr.alb[2], 1.0f)), 2.0f);
        dl->AddText(ImVec2(b0.x + 17.0f, b0.y + 2.5f), ImGui::GetColorU32(ImGuiCol_Text), pr.label);
        dl->PopClipRect();
        ImGui::PopID();
        if ((pi % pcols) != (pcols - 1) && pi + 1 < 12) ImGui::SameLine(0.0f, 3.0f);
    }

    bool mtl_chg = false;
    bool mtl_act = false;
    bool mtl_deact = false;
    auto track_edit = [&](bool chg) {
        if (chg) mtl_chg = true;
        if (ImGui::IsItemActivated()) mtl_act = true;
        if (ImGui::IsItemDeactivatedAfterEdit()) mtl_deact = true;
    };

    if (begin_prop_table("##MtlPropsTbl")) {
        auto mtl_row = [&](const char* lbl, const char* id, float* val, float lo, float hi) {
            prop_row_label(lbl);
            track_edit(ImGui::SliderFloat(id, val, lo, hi, "%.2f"));
        };

        prop_row_label("Shader Type");
        int sh_type_i = static_cast<int>(mdef.shader_type);
        if (ImGui::Combo("##ShaderType", &sh_type_i,
                         "Standard PBR\0Clearcoat\0Glass (IOR)\0Subsurface (SSS)\0Aniso Metal\0Emissive / Neon\0Cloud / Velvet\0Toon + Rim\0")) {
            history_.begin_drag("Shader Type", doc_, sel_);
            mdef.shader_type = static_cast<uint32_t>(std::clamp(sh_type_i, 0, 7));
            if (debug_view_ == sdf_engine::DebugView::Clay) set_debug_view(sdf_engine::DebugView::Shaded);
            history_.commit_drag(doc_, sel_);
            sync_materials_only_to_engine();
        }

        mtl_row("Roughness", "##mRgh", &mdef.rough, 0.01f, 1.0f);
        mtl_row("Metalness", "##mMet", &mdef.metal, 0.0f, 1.0f);
        mtl_row("Emission", "##mEmt", &mdef.emit, 0.0f, 6.0f);
        mtl_row("IOR", "##mIor", &mdef.ior, 1.0f, 3.0f);

        if (mdef.shader_type == 1u || mdef.shader_type == 4u) {
            mtl_row(mdef.shader_type == 4u ? "Aniso Streak" : "Clearcoat W", "##mCw", &mdef.coat_weight, 0.0f, 1.0f);
        }
        if (mdef.shader_type == 1u || mdef.shader_type == 2u) {
            mtl_row(mdef.shader_type == 2u ? "Glass Blur" : "Coat Rough", "##mCr", &mdef.coat_rough, 0.01f, 0.60f);
        }
        if (mdef.shader_type == 3u) {
            mtl_row("SSS Radius", "##mSss", &mdef.sss_radius, 0.2f, 12.0f);
        }
        if (mdef.shader_type == 2u || mdef.shader_type == 3u || mdef.shader_type == 6u || mdef.shader_type == 7u) {
            prop_row_label("Shader Tint");
            track_edit(ImGui::ColorEdit3("##mTint", mdef.tint_rgb.data()));
        }

        prop_row_label("Albedo Ovr");
        bool alb_ov_chk = (mdef.flags & sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE) != 0u;
        if (ImGui::Checkbox("Slot Override##AlbOv", &alb_ov_chk)) {
            history_.begin_drag("Slot Albedo Override", doc_, sel_);
            if (alb_ov_chk) mdef.flags |= sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
            else mdef.flags &= ~sdf_engine::SDF_MFLAG_ALBEDO_OVERRIDE;
            if (alb_ov_chk && mdef.albedo_override < 0.05f) mdef.albedo_override = 1.0f;
            history_.commit_drag(doc_, sel_);
            sync_materials_only_to_engine();
        }
        if (alb_ov_chk) {
            prop_row_label("Slot Albedo");
            track_edit(ImGui::ColorEdit3("##SlotAlbCol", mdef.albedo_rgb.data()));
            mtl_row("Override Mix", "##mOvmix", &mdef.albedo_override, 0.0f, 1.0f);
        }
        ImGui::EndTable();
    }

    const bool pat_wear_active = (mdef.proc_mode != 0u) ||
                                 ((mdef.flags & (sdf_engine::SDF_MFLAG_EDGE_WEAR | sdf_engine::SDF_MFLAG_CAVITY)) != 0u);
    const ImGuiTreeNodeFlags pat_flags = pat_wear_active ? ImGuiTreeNodeFlags_DefaultOpen : 0;
    if (ImGui::CollapsingHeader("Pattern, Wear & Cavity##shPat", pat_flags)) {
        if (begin_prop_table("##MtlPatTbl")) {
            auto mtl_row = [&](const char* lbl, const char* id, float* val, float lo, float hi) {
                prop_row_label(lbl);
                track_edit(ImGui::SliderFloat(id, val, lo, hi, "%.2f"));
            };
            prop_row_label("Pattern");
            int pm_i = static_cast<int>(mdef.proc_mode);
            if (ImGui::Combo("##ProcPat", &pm_i,
                             "None\0Noise FBM\0Checker\0Stripes\0Voronoi Cells\0Wood Rings\0Marble Veins\0")) {
                history_.begin_drag("Procedural Pattern", doc_, sel_);
                mdef.proc_mode = static_cast<uint32_t>(std::clamp(pm_i, 0, 6));
                if (debug_view_ == sdf_engine::DebugView::Clay) set_debug_view(sdf_engine::DebugView::Shaded);
                history_.commit_drag(doc_, sel_);
                sync_materials_only_to_engine();
            }
            if (mdef.proc_mode != 0u) {
                prop_row_label("Proc Scale");
                track_edit(ImGui::SliderFloat("##pSc", &mdef.proc_scale, 0.01f, 2.5f, "%.2f"));
                prop_row_label("Proc Strength");
                track_edit(ImGui::SliderFloat("##pSt", &mdef.proc_strength, 0.0f, 1.0f, "%.2f"));
                prop_row_label("Proc Detail");
                track_edit(ImGui::SliderFloat("##pDt", &mdef.proc_detail, 1.0f, 6.0f, "%.2f"));
                prop_row_label("Proc Warp");
                track_edit(ImGui::SliderFloat("##pWp", &mdef.proc_warp, 0.0f, 2.0f, "%.2f"));
                if ((mdef.flags & sdf_engine::SDF_MFLAG_BUMP) != 0u) {
                    mtl_row("Bump Strength", "##pBmp", &mdef.bump_strength, 0.0f, 1.5f);
                }
                if ((mdef.flags & sdf_engine::SDF_MFLAG_DUAL_COLOR) != 0u) {
                    prop_row_label("Secondary Col");
                    track_edit(ImGui::ColorEdit3("##pSecCol", mdef.secondary_rgb.data()));
                }
                mtl_row("Rough Delta", "##pRgd", &mdef.sec_rough_delta, -0.5f, 0.5f);
            }

            if ((mdef.flags & sdf_engine::SDF_MFLAG_EDGE_WEAR) != 0u) mtl_row("Wear Amount", "##eWr", &mdef.edge_wear, 0.0f, 1.0f);
            if ((mdef.flags & sdf_engine::SDF_MFLAG_CAVITY) != 0u) mtl_row("Cavity Amount", "##eCv", &mdef.cavity_strength, 0.0f, 1.0f);
            ImGui::EndTable();
        }

        if (mdef.proc_mode != 0u) {
            bool trip = (mdef.flags & sdf_engine::SDF_MFLAG_TRIPLANAR) != 0u;
            bool dual = (mdef.flags & sdf_engine::SDF_MFLAG_DUAL_COLOR) != 0u;
            bool bmp = (mdef.flags & sdf_engine::SDF_MFLAG_BUMP) != 0u;
            auto flag_chk = [&](const char* lbl, bool& b, uint32_t bit) {
                if (ImGui::Checkbox(lbl, &b)) {
                    history_.begin_drag(lbl, doc_, sel_);
                    if (b) mdef.flags |= bit; else mdef.flags &= ~bit;
                    history_.commit_drag(doc_, sel_);
                    sync_materials_only_to_engine();
                }
            };
            flag_chk("Triplanar", trip, sdf_engine::SDF_MFLAG_TRIPLANAR); ImGui::SameLine();
            flag_chk("Dual Col", dual, sdf_engine::SDF_MFLAG_DUAL_COLOR); ImGui::SameLine();
            flag_chk("Bump", bmp, sdf_engine::SDF_MFLAG_BUMP);
        }

        bool wear_on = (mdef.flags & sdf_engine::SDF_MFLAG_EDGE_WEAR) != 0u;
        bool cav_on = (mdef.flags & sdf_engine::SDF_MFLAG_CAVITY) != 0u;
        if (ImGui::Checkbox("Edge Wear", &wear_on)) {
            history_.begin_drag("Edge Wear Toggle", doc_, sel_);
            if (wear_on) { mdef.flags |= sdf_engine::SDF_MFLAG_EDGE_WEAR; if (mdef.edge_wear < 0.05f) mdef.edge_wear = 0.65f; }
            else mdef.flags &= ~sdf_engine::SDF_MFLAG_EDGE_WEAR;
            history_.commit_drag(doc_, sel_);
            sync_materials_only_to_engine();
        }
        ImGui::SameLine();
        if (ImGui::Checkbox("Cavity Darken", &cav_on)) {
            history_.begin_drag("Cavity Darken Toggle", doc_, sel_);
            if (cav_on) { mdef.flags |= sdf_engine::SDF_MFLAG_CAVITY; if (mdef.cavity_strength < 0.05f) mdef.cavity_strength = 0.55f; }
            else mdef.flags &= ~sdf_engine::SDF_MFLAG_CAVITY;
            history_.commit_drag(doc_, sel_);
            sync_materials_only_to_engine();
        }
    }

    if (mtl_act) history_.begin_drag("Edit Shader Material", doc_, sel_);
    if (mtl_chg) sync_materials_only_to_engine();
    if (mtl_deact) history_.commit_drag(doc_, sel_);

    if (sh_op) {
        ImGui::Separator();
        if (ImGui::Checkbox("Shape Color Active", &sh_op->has_rgb)) {
            sync_document_to_engine("Toggle Shape Color", true, false);
        }
        ImGui::SameLine();
        float rgb_f[3]{sh_op->rgb[0] / 255.0f, sh_op->rgb[1] / 255.0f, sh_op->rgb[2] / 255.0f};
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::ColorEdit3("##ShapeAlb", rgb_f)) {
            sh_op->rgb = {
                static_cast<uint8_t>(std::clamp(std::lround(rgb_f[0] * 255.0f), 0L, 255L)),
                static_cast<uint8_t>(std::clamp(std::lround(rgb_f[1] * 255.0f), 0L, 255L)),
                static_cast<uint8_t>(std::clamp(std::lround(rgb_f[2] * 255.0f), 0L, 255L)),
            };
            sh_op->has_rgb = true;
            sync_document_to_engine("", false, false);
        }
        if (ImGui::IsItemActivated()) history_.begin_drag("Shape Albedo", doc_, sel_);
        if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
    }

    if (ImGui::CollapsingHeader("Palette [256]##shPal")) {
        if (!doc_.has_palette) {
            if (ImGui::Button("Init Palette[256]", ImVec2(-1.0f, 0.0f))) {
                history_.begin_drag("Init Palette", doc_, sel_);
                init_default_palette(doc_);
                history_.commit_drag(doc_, sel_);
            }
        } else {
            ImGui::Text("Palette [256] (slot #%u)", static_cast<unsigned>(active_palette_idx_));
            float pcol[3]{
                doc_.palette[active_palette_idx_][0] / 255.0f,
                doc_.palette[active_palette_idx_][1] / 255.0f,
                doc_.palette[active_palette_idx_][2] / 255.0f,
            };
            if (ImGui::ColorEdit3("##PalEdit", pcol, ImGuiColorEditFlags_NoInputs)) {
                doc_.palette[active_palette_idx_] = {
                    static_cast<uint8_t>(std::clamp(std::lround(pcol[0] * 255.0f), 0L, 255L)),
                    static_cast<uint8_t>(std::clamp(std::lround(pcol[1] * 255.0f), 0L, 255L)),
                    static_cast<uint8_t>(std::clamp(std::lround(pcol[2] * 255.0f), 0L, 255L)),
                };
            }
            ImGui::SameLine();
            if (ImGui::Button("Apply Slot to Shape")) {
                if (auto* grp = doc::find_group_by_cid(doc_, obj->cid)) {
                    if (auto* op = doc::find_op_recursive(grp->ops, sel_.op_id)) {
                        op->rgb = doc_.palette[active_palette_idx_];
                        op->has_rgb = true;
                        sync_document_to_engine("Apply Palette Color", true, false);
                    }
                }
            }
            ImGui::BeginChild("##PalGrid", ImVec2(0.0f, 92.0f), true);
            const float pal_aw = std::max(100.0f, ImGui::GetContentRegionAvail().x);
            const uint32_t pal_cols = static_cast<uint32_t>(std::clamp(static_cast<int>(pal_aw / 16.0f), 8, 16));
            const float sw_sz = std::clamp((pal_aw - float(pal_cols - 1u) * 2.0f) / float(pal_cols), 10.0f, 15.0f);
            for (uint32_t pi = 0; pi < 256u; ++pi) {
                const auto& c = doc_.palette[pi];
                ImGui::PushID(static_cast<int>(pi));
                const ImVec4 col_v(c[0] / 255.0f, c[1] / 255.0f, c[2] / 255.0f, 1.0f);
                if (ImGui::ColorButton("##sw", col_v, ImGuiColorEditFlags_NoAlpha | ImGuiColorEditFlags_NoTooltip,
                                       ImVec2(sw_sz, sw_sz))) {
                    active_palette_idx_ = static_cast<uint8_t>(pi);
                    pen_machine_.config().brush_rgb = c;
                    if (auto* grp = doc::find_group_by_cid(doc_, obj->cid)) {
                        if (auto* op = doc::find_op_recursive(grp->ops, sel_.op_id)) {
                            op->rgb = c;
                            op->has_rgb = true;
                            sync_document_to_engine("Pick Palette Color", true, false);
                        }
                    }
                }
                if (pi == active_palette_idx_) {
                    ImGui::GetWindowDrawList()->AddRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                                                        IM_COL32(255, 200, 75, 255), 0.0f, 0, 1.5f);
                }
                ImGui::PopID();
                if ((pi % pal_cols) != (pal_cols - 1u) && pi + 1u < 256u) ImGui::SameLine(0.0f, 2.0f);
            }
            ImGui::EndChild();
        }
    }
}

void StudioApp::draw_render_right_panel(doc::ObjectNode* obj) {
    const ImVec4 hdr_col(0.47f, 0.78f, 0.65f, 1.0f);
    const ImVec4 act_col(0.227f, 0.494f, 0.941f, 1.0f);
    const float w = std::max(120.0f, ImGui::GetContentRegionAvail().x);
    const float sp = ImGui::GetStyle().ItemSpacing.x;
    const uint32_t cur_spp = host_.engine().path_sample_count();
    const uint32_t tgt_spp = std::clamp(render_env_.target_spp, 1u, 1024u);
    const auto st = host_.engine().stats();

    ImGui::TextColored(hdr_col, "RENDER STUDIO");
    ImGui::SameLine();
    if (ImGui::SmallButton("Model")) {
        set_debug_view(last_model_view_);
    }

    char prog_txt[64];
    std::snprintf(prog_txt, sizeof(prog_txt), "SPP %u / %u%s",
                  cur_spp, tgt_spp, st.oidn_applied ? " [OIDN]" : "");
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, st.oidn_applied ? ImVec4(0.24f, 0.70f, 0.45f, 1.0f) : act_col);
    ImGui::ProgressBar(std::clamp(float(cur_spp) / float(tgt_spp), 0.0f, 1.0f), ImVec2(-1.0f, 16.0f), prog_txt);
    ImGui::PopStyleColor();

    // Quick Action Pair: Restart Render & Save PNG accessible from all 4 Render tabs
    {
        const float bw2 = std::max(45.0f, (w - sp) * 0.5f);
        if (ImGui::Button("Restart Render", ImVec2(bw2, 21.0f))) {
            reset_render_accumulation();
        }
        ImGui::SameLine(0.0f, sp);
        if (ImGui::Button("Save PNG...", ImVec2(bw2, 21.0f))) {
            if (os_dialogs_disabled_) {
                trigger_path_modal(StudioPathAction::SavePng, "Save Render PNG", ".work/render_output.png");
            } else {
                std::filesystem::path spath;
                if (save_png_file_dialog(host_.hwnd(), spath, os_dialogs_disabled_, &os_dialog_blocked_count_, &last_status_)) {
                    std::string serr;
                    if (!save_render_png(spath, &serr)) last_status_ = "Save PNG failed: " + serr;
                }
            }
        }
    }

    // MagicaCSG 4-tab bar: Matter | Light | Camera | Image
    const float tw = std::max(34.0f, (w - 3.0f * sp) * 0.25f);
    const char* tabs[4]{"Matter", "Light", "Camera", "Image"};
    for (int ti = 0; ti < 4; ++ti) {
        if (ti > 0) ImGui::SameLine(0.0f, sp);
        const bool sel_t = (render_tab_idx_ == ti);
        if (sel_t) ImGui::PushStyleColor(ImGuiCol_Button, act_col);
        if (ImGui::Button(tabs[ti], ImVec2(tw, 24.0f))) {
            render_tab_idx_ = ti;
        }
        if (sel_t) ImGui::PopStyleColor();
    }
    ImGui::Separator();

    bool env_chg = false;
    if (render_tab_idx_ == 0) {
        if (obj) {
            draw_material_shader_controls(obj, false);
        } else {
            ImGui::TextDisabled("Select an object in Scene tree to edit shaders.");
        }
    } else if (render_tab_idx_ == 1) {
        ImGui::TextColored(hdr_col, "Environment & Sky");
        int em = static_cast<int>(render_env_.env_mode);
        if (ImGui::Combo("Mode", &em, "Sky + Sun\0HDRI IBL\0Studio Gradient\0")) {
            render_env_.env_mode = static_cast<uint32_t>(std::clamp(em, 0, 2));
            env_chg = true;
        }
        if (render_env_.env_mode == 1u) {
            const float bw = std::max(45.0f, (w - sp) * 0.5f);
            if (ImGui::Button("Venice Sunset", ImVec2(bw, 22.0f))) load_ibl_preset(1);
            ImGui::SameLine();
            if (ImGui::Button("River Road", ImVec2(bw, 22.0f))) load_ibl_preset(2);
            ImGui::Dummy(ImVec2(0.0f, 12.0f));
            ImGui::Separator();
            ImGui::Dummy(ImVec2(0.0f, 2.0f));
            if (ImGui::Button("Browse .hdr...", ImVec2(-1.0f, 22.0f))) {
                if (os_dialogs_disabled_) {
                    trigger_path_modal(StudioPathAction::OpenHdr, "Browse HDRI (.hdr)", ".work/env.hdr");
                } else {
                    std::filesystem::path hp;
                    if (open_hdr_file_dialog(host_.hwnd(), hp, os_dialogs_disabled_, &os_dialog_blocked_count_, &last_status_)) {
                        load_ibl_preset(3, hp);
                    }
                }
            }
            if (!custom_ibl_path_.empty()) {
                ImGui::TextDisabled("HDRI: %s", custom_ibl_path_.c_str());
            }
            env_chg |= ImGui::SliderFloat("IBL Intensity", &render_env_.ibl_intensity, 0.0f, 4.0f, "%.2f");
            env_chg |= ImGui::SliderFloat("IBL Rotation", &render_env_.ibl_rotation_deg, -180.0f, 180.0f, "%.0f deg");
        }
        if (render_env_.env_mode == 0u) {
            env_chg |= ImGui::SliderFloat("Sun Elevation", &render_env_.sun_elevation_deg, 2.0f, 88.0f, "%.1f deg");
            env_chg |= ImGui::SliderFloat("Sun Azimuth", &render_env_.sun_azimuth_deg, -180.0f, 180.0f, "%.1f deg");
            env_chg |= ImGui::SliderFloat("Sun Softness", &render_env_.sun_angular_deg, 0.3f, 20.0f, "%.1f deg");
            env_chg |= ImGui::SliderFloat("Sun Intensity", &render_env_.sun_intensity, 0.0f, 8.0f, "%.2f");
            env_chg |= ImGui::ColorEdit3("Sun Color", render_env_.sun_color.data());
        }
        env_chg |= ImGui::SliderFloat("Sky Intensity", &render_env_.sky_intensity, 0.0f, 4.0f, "%.2f");
        env_chg |= ImGui::ColorEdit3("Sky Zenith", render_env_.sky_zenith.data());
        env_chg |= ImGui::ColorEdit3("Sky Horizon", render_env_.sky_horizon.data());

        ImGui::Separator();
        ImGui::TextColored(hdr_col, "Studio Ground Plane");
        bool g_on = (render_env_.enable_ground != 0u);
        if (ImGui::Checkbox("Ground Enabled", &g_on)) { render_env_.enable_ground = g_on ? 1u : 0u; env_chg = true; }
        if (g_on) {
            bool ag = (render_env_.auto_ground_z != 0u);
            if (ImGui::Checkbox("Auto Floor Height", &ag)) { render_env_.auto_ground_z = ag ? 1u : 0u; env_chg = true; }
            if (!ag) env_chg |= ImGui::DragFloat("Ground Height (mm)", &render_env_.ground_z_mm, 0.5f, -500.0f, 500.0f, "%.1f");
            env_chg |= ImGui::SliderFloat("Ground Rough", &render_env_.ground_rough, 0.02f, 1.0f, "%.2f");
            env_chg |= ImGui::ColorEdit3("Ground Albedo", render_env_.ground_albedo.data());
        }
    } else if (render_tab_idx_ == 2) {
        ImGui::TextColored(hdr_col, "Depth of Field & Camera");
        env_chg |= ImGui::SliderFloat("Aperture (mm)", &render_env_.aperture_mm, 0.0f, 6.0f, "%.2f");
        env_chg |= ImGui::DragFloat("Focus Dist (mm)", &render_env_.focus_dist_mm, 0.5f, 5.0f, 1000.0f, "%.1f");
        const float bw = std::max(45.0f, (w - sp) * 0.5f);
        if (pick_focus_armed_) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.66f, 0.52f, 1.0f));
        if (ImGui::Button(pick_focus_armed_ ? "Click Surface..." : "Pick Focus", ImVec2(bw, 22.0f))) {
            pick_focus_armed_ = !pick_focus_armed_;
            last_status_ = pick_focus_armed_ ? "Click surface in viewport to set DOF focus" : "Pick Focus cancelled";
        }
        if (pick_focus_armed_) ImGui::PopStyleColor();
        ImGui::SameLine();
        if (ImGui::Button("Sharp (0)", ImVec2(bw, 22.0f))) {
            render_env_.aperture_mm = 0.0f;
            env_chg = true;
        }
        ui_fov_deg_ = camera_.fov_y_deg();
        if (ImGui::SliderFloat("Lens FOV", &ui_fov_deg_, 15.0f, 90.0f, "%.1f deg")) {
            camera_.set_fov_deg(ui_fov_deg_);
            camera_dirty_ = true;
        }

        ImGui::Separator();
        ImGui::TextColored(hdr_col, "Path Tracer Quality");
        int bnc = static_cast<int>(render_env_.max_bounces);
        if (ImGui::SliderInt("Max Bounces", &bnc, 1, 6)) {
            render_env_.max_bounces = static_cast<uint32_t>(std::clamp(bnc, 1, 6));
            env_chg = true;
        }
        env_chg |= ImGui::SliderFloat("GI Bounce", &render_env_.bounce_gi, 0.0f, 1.5f, "%.2f");
        int tspp = static_cast<int>(render_env_.target_spp);
        if (ImGui::SliderInt("Target SPP", &tspp, 1, 256)) {
            render_env_.target_spp = static_cast<uint32_t>(std::clamp(tspp, 1, 1024));
            env_chg = true;
        }
        if (ImGui::Button("Restart Render (Reset SPP)", ImVec2(-1.0f, 24.0f))) {
            reset_render_accumulation();
        }
    } else {
        ImGui::TextColored(hdr_col, "Tone Mapping & Post");
        env_chg |= ImGui::SliderFloat("Exposure (EV)", &render_env_.exposure_ev, -4.0f, 4.0f, "%.2f");
        bool aces = (render_env_.tone_map_aces != 0u);
        if (ImGui::Checkbox("ACES Filmic Tone Map", &aces)) {
            render_env_.tone_map_aces = aces ? 1u : 0u;
            env_chg = true;
        }
        env_chg |= ImGui::SliderFloat("Gamma", &render_env_.gamma, 1.0f, 3.0f, "%.2f");
        env_chg |= ImGui::SliderFloat("Bloom", &render_env_.bloom_intensity, 0.0f, 1.0f, "%.2f");
        env_chg |= ImGui::SliderFloat("Vignette", &render_env_.vignette, 0.0f, 1.0f, "%.2f");

        ImGui::Separator();
        ImGui::TextColored(hdr_col, "Denoising & Export");
        env_chg |= ImGui::SliderFloat("GPU Bilateral", &render_env_.denoise_strength, 0.0f, 1.0f, "%.2f");
        bool oidn_on = (render_env_.use_oidn != 0u);
        if (ImGui::Checkbox("Intel OIDN 1.x Auto", &oidn_on)) {
            render_env_.use_oidn = oidn_on ? 1u : 0u;
            oidn_last_attempted_spp_ = 0u;
            env_chg = true;
        }
        ImGui::TextWrapped("OIDN: %s", host_.engine().oidn_status().c_str());
        if (ImGui::Button("Run OIDN Denoise Now", ImVec2(-1.0f, 24.0f))) {
            std::string oerr;
            if (host_.engine().run_oidn_denoise(&oerr)) {
                oidn_last_attempted_spp_ = cur_spp;
                last_status_ = "OIDN denoised frame @ " + std::to_string(cur_spp) + " SPP";
            } else {
                last_status_ = "OIDN skipped: " + oerr;
            }
        }
        if (ImGui::Button("Save Render PNG...", ImVec2(-1.0f, 26.0f))) {
            if (os_dialogs_disabled_) {
                trigger_path_modal(StudioPathAction::SavePng, "Save Render PNG", ".work/render_output.png");
            } else {
                std::filesystem::path spath;
                if (save_png_file_dialog(host_.hwnd(), spath, os_dialogs_disabled_, &os_dialog_blocked_count_, &last_status_)) {
                    std::string serr;
                    if (!save_render_png(spath, &serr)) last_status_ = "Save PNG failed: " + serr;
                }
            }
        }
    }

    if (env_chg) {
        set_render_env(render_env_);
    }
}

void StudioApp::draw_inspector_panel(float body_h) {
    ImGui::BeginChild("##InspectorPane", ImVec2(right_panel_w_, body_h), true);
    if (ImGui::GetScrollX() != 0.0f) ImGui::SetScrollX(0.0f);
    if (debug_view_ == sdf_engine::DebugView::PathRender) {
        draw_render_right_panel(doc::find_object(doc_, sel_.object_id));
        ImGui::EndChild();
        return;
    }

    const ImVec4 amber_act(0.851f, 0.498f, 0.141f, 1.0f);
    const ImVec4 green_hdr(0.47f, 0.78f, 0.65f, 1.0f);
    const ImVec4 blue_act(0.227f, 0.494f, 0.941f, 1.0f);

    if (auto* obj = doc::find_object(doc_, sel_.object_id)) {
        const auto obj_roots = doc::filter_object_selection_roots(
            doc_, !sel_.selected_object_ids.empty() ? sel_.selected_object_ids : std::vector<uint32_t>{obj->id});
        const doc::GroupDef* hdr_grp = !obj->is_folder() ? doc::find_group_by_cid(doc_, obj->cid) : nullptr;
        const auto op_roots = (sel_.shape_mode && hdr_grp)
            ? doc::filter_op_selection_roots(*hdr_grp, !sel_.selected_op_ids.empty() ? sel_.selected_op_ids : std::vector<uint32_t>{sel_.op_id})
            : std::vector<uint32_t>{};
        const size_t multi_count = sel_.shape_mode ? op_roots.size() : obj_roots.size();
        const bool is_multi_sel = (multi_count > 1u);
        const bool is_folder_sel = !is_multi_sel && obj->is_folder();

        const float hdr_x0 = ImGui::GetCursorPosX();
        const float avail_w = std::max(120.0f, ImGui::GetContentRegionAvail().x);
        const float sp = ImGui::GetStyle().ItemSpacing.x;

        // Compact Header: Multi-selection / Folder Pivot / Object Name + World/Shape Pill + Res/LOD
        {
            ImGui::AlignTextToFramePadding();
            if (is_multi_sel) {
                ImGui::TextColored(amber_act, "Multi-selection (%zu %s)",
                                   multi_count, sel_.shape_mode ? "ops" : "items");
            } else if (is_folder_sel) {
                const std::string fld_short = truncate_utf8(obj->name, 14);
                ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.38f, 1.0f), "[F] %s", fld_short.c_str());
            } else {
                const std::string obj_short = truncate_utf8(obj->name, 18);
                ImGui::TextColored(ImVec4(0.92f, 0.94f, 0.97f, 1.0f), "%s", obj_short.c_str());
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Object: %s (id=%u, cid=%u)\nEffective LOD scale: %.2fx",
                                      obj->name.c_str(), obj->id, obj->cid, effective_lod_scale());
                }
                if (last_picked_array_index_ > 0u) {
                    ImGui::SameLine(0.0f, 4.0f);
                    ImGui::TextColored(ImVec4(0.45f, 0.85f, 1.0f, 1.0f), "[#%u]", last_picked_array_index_);
                }
            }
            if (!is_folder_sel) {
                const float mode_w = 56.0f;
                const float mx = hdr_x0 + std::max(0.0f, avail_w - mode_w);
                ImGui::SameLine();
                if (mx > ImGui::GetCursorPosX()) ImGui::SetCursorPosX(mx);
                ImGui::PushStyleColor(ImGuiCol_Button, sel_.shape_mode ? amber_act : ImVec4(0.180f, 0.340f, 0.540f, 1.0f));
                if (ImGui::Button(sel_.shape_mode ? "SHAPE##ih" : "WORLD##ih", ImVec2(mode_w, 19.0f))) {
                    toggle_shape_mode();
                }
                ImGui::PopStyleColor();
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Switch World / Shape mode (Tab)");
            }

            if (is_folder_sel) {
                const float bw2 = std::max(50.0f, (avail_w - sp) * 0.5f);
                if (ImGui::Button("Center Pivot", ImVec2(bw2, 19.0f))) center_selected_folder_pivot();
                ImGui::SameLine(0.0f, sp);
                if (ImGui::Button("Ungroup", ImVec2(bw2, 19.0f))) ungroup_selected_folder();
            } else {
                const float lod_bw = 54.0f;
                const float res_w = std::max(60.0f, avail_w - lod_bw - sp);
                int res_val = static_cast<int>(obj->res);
                ImGui::SetNextItemWidth(res_w);
                if (ImGui::SliderInt("##ObjRes", &res_val, 16, 128, "Res %d")) {
                    obj->res = static_cast<uint32_t>(res_val);
                    camera_dirty_ = true;
                }
                {
                    char rv[24];
                    std::snprintf(rv, sizeof(rv), "%u", obj->res);
                    annotate_ui_item("Object Resolution", "Object SDF voxel resolution (16..128)", "slider_int", rv, nullptr, obj->id);
                }
                if (ImGui::IsItemActivated()) history_.begin_drag("Object Res", doc_, sel_);
                if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
                ImGui::SameLine(0.0f, sp);
                if (ImGui::Button("LOD v##LodPopBtn", ImVec2(lod_bw, 19.0f))) {
                    ImGui::OpenPopup("##InspectorLodPopup");
                }
                annotate_ui_item("LOD Settings", "Open Object Res & LOD Settings popup", "button");
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("LOD Settings | Effective scale: %.2fx", effective_lod_scale());
                }
                if (ImGui::BeginPopup("##InspectorLodPopup")) {
                    ImGui::TextDisabled("Object Res & LOD Settings");
                    ImGui::Separator();
                    ImGui::Checkbox("Res drives LOD scale", &res_drives_lod_);
                    ImGui::Text("Effective LOD scale: %.2fx", effective_lod_scale());
                    ImGui::Separator();
                    auto rpre = [&](const char* l, uint32_t rv) {
                        if (ImGui::SmallButton(l)) {
                            history_.begin_drag("Object Res Preset", doc_, sel_);
                            obj->res = rv;
                            history_.commit_drag(doc_, sel_);
                            camera_dirty_ = true;
                        }
                    };
                    rpre("r64", 64u); ImGui::SameLine();
                    rpre("r96", 96u); ImGui::SameLine();
                    rpre("r128", 128u);
                    ImGui::EndPopup();
                }
            }
        }

        // Right Model 3 Tabs: Shape | Transform+ | Shader
        {
            const float tbw = std::max(36.0f, (avail_w - 2.0f * sp) / 3.0f);
            auto mtab_btn = [&](const char* lbl, RightModelTab tab) {
                const bool act = (right_model_tab_ == tab);
                if (act) ImGui::PushStyleColor(ImGuiCol_Button, amber_act);
                else ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.145f, 0.160f, 0.198f, 1.0f));
                if (ImGui::Button(lbl, ImVec2(tbw, 22.0f))) right_model_tab_ = tab;
                ImGui::PopStyleColor();
                annotate_ui_item(lbl, "Inspector Model Tab", act ? "tab_active" : "tab");
            };
            mtab_btn("Shape", RightModelTab::Shape);
            ImGui::SameLine(0.0f, sp);
            mtab_btn("Transform+", RightModelTab::Transform);
            ImGui::SameLine(0.0f, sp);
            mtab_btn("Shader", RightModelTab::Shader);
        }

        if (is_folder_sel && (right_model_tab_ == RightModelTab::Shape || right_model_tab_ == RightModelTab::Shader)) {
            ImGui::Separator();
            ImGui::TextWrapped("Folder Pivot groups child objects (UniformOnly scale). Select a child object in Scene to edit Shape / Shader, or switch to Transform+.");
        } else if (right_model_tab_ == RightModelTab::Shape && !sel_.shape_mode) {
            ImGui::Separator();
            ImGui::TextDisabled(is_multi_sel ? "Multi-selection World mode active." : "World/Object mode active.");
            if (!is_multi_sel && ImGui::Button("Enter Shape Mode (Tab)", ImVec2(-1.0f, 24.0f))) {
                set_shape_mode(true);
            }
        }

        if (right_model_tab_ == RightModelTab::Transform) {
            if (is_multi_sel) {
                ImGui::Separator();
                ImGui::TextColored(amber_act, "Batch Transform (Delta)");
                ImGui::SetNextItemWidth(-1.0f);
                const bool mv_chg = ImGui::DragFloat3("Move (mm)##md_t", multi_delta_t_.data(), 0.25f, -500.0f, 500.0f, "%.2f");
                if (ImGui::IsItemActivated()) {
                    history_.begin_drag("Batch Move", doc_, sel_);
                    multi_delta_base_doc_ = doc_;
                    multi_delta_active_ = true;
                }
                if (mv_chg && multi_delta_active_) {
                    doc_ = multi_delta_base_doc_;
                    apply_selection_world_translation(doc_, sel_, multi_delta_t_);
                    sync_document_to_engine("", false, false);
                }
                if (ImGui::IsItemDeactivatedAfterEdit()) {
                    if (multi_delta_active_) history_.commit_drag(doc_, sel_);
                    multi_delta_active_ = false;
                    multi_delta_t_ = {0.0f, 0.0f, 0.0f};
                }

                ImGui::SetNextItemWidth(-1.0f);
                const bool rt_chg = ImGui::DragFloat3("Rotate (deg)##md_r", multi_delta_r_deg_.data(), 0.5f, -360.0f, 360.0f, "%.1f");
                if (ImGui::IsItemActivated()) {
                    history_.begin_drag("Batch Rotate", doc_, sel_);
                    multi_delta_base_doc_ = doc_;
                    multi_delta_active_ = true;
                }
                if (rt_chg && multi_delta_active_) {
                    doc_ = multi_delta_base_doc_;
                    const GizmoFrame gf = compute_selection_world_frame(multi_delta_base_doc_, sel_, GizmoSpace::World, gizmo_.pivot_mode());
                    constexpr float kD2R = 3.14159265358979323846f / 180.0f;
                    const std::array<std::array<float, 3>, 3> axes{{{1,0,0},{0,1,0},{0,0,1}}};
                    for (int ax = 0; ax < 3; ++ax) {
                        if (std::abs(multi_delta_r_deg_[ax]) > 1e-4f) {
                            apply_selection_world_rotation(doc_, sel_, axes[ax], multi_delta_r_deg_[ax] * kD2R, &gf.origin_world);
                        }
                    }
                    sync_document_to_engine("", false, false);
                }
                if (ImGui::IsItemDeactivatedAfterEdit()) {
                    if (multi_delta_active_) history_.commit_drag(doc_, sel_);
                    multi_delta_active_ = false;
                    multi_delta_r_deg_ = {0.0f, 0.0f, 0.0f};
                }

                ImGui::SetNextItemWidth(-1.0f);
                const bool sc_chg = ImGui::DragFloat("Scale##md_s", &multi_delta_s_, 0.01f, 0.05f, 10.0f, "%.3fx");
                if (ImGui::IsItemActivated()) {
                    history_.begin_drag("Batch Scale", doc_, sel_);
                    multi_delta_base_doc_ = doc_;
                    multi_delta_active_ = true;
                }
                if (sc_chg && multi_delta_active_) {
                    doc_ = multi_delta_base_doc_;
                    const GizmoFrame gf = compute_selection_world_frame(multi_delta_base_doc_, sel_, GizmoSpace::World, gizmo_.pivot_mode());
                    apply_selection_axis_scale(doc_, sel_, -1, std::max(0.05f, multi_delta_s_), &gf.origin_world);
                    sync_document_to_engine("", false, false);
                }
                if (ImGui::IsItemDeactivatedAfterEdit()) {
                    if (multi_delta_active_) history_.commit_drag(doc_, sel_);
                    multi_delta_active_ = false;
                    multi_delta_s_ = 1.0f;
                }
            } else {
                draw_live_transform_fields(obj->transform, true, "ObjTr",
                                           is_folder_sel ? "Folder Pivot (UniformOnly)" : (obj->parent_id != 0u ? "Object Transform (Local)" : "Object Transform"),
                                           &obj->has_t, &obj->has_r, &obj->has_s, obj->id, 0u);
                if (!is_folder_sel) {
                    draw_array_inspector(obj->array, obj->has_array, true, obj->id, "ObjArr");
                }
            }
        }

        if (sel_.shape_mode && !is_multi_sel && !is_folder_sel) {
            if (auto* grp = doc::find_group_by_cid(doc_, obj->cid)) {
                if (auto* op = doc::find_op_recursive(grp->ops, sel_.op_id)) {
                    const ImTextureID atlas = host_.icon_atlas_texture_id();
                    const float insp_w = std::max(120.0f, ImGui::GetContentRegionAvail().x);
                    const float isp = ImGui::GetStyle().ItemSpacing.x;
                    const float ibw3 = std::max(32.0f, (insp_w - 2.0f * isp) / 3.0f);

                    if (right_model_tab_ == RightModelTab::Shape) {
                        ImGui::Separator();
                        // Compact Shape Title + Copy / Paste / Reset Attrs on right
                        {
                            const float sh_x0 = ImGui::GetCursorPosX();
                            const float act_w = 72.0f;
                            ImGui::AlignTextToFramePadding();
                            ImGui::TextColored(green_hdr, "%s (%s)%s%s%s",
                                               op->name.c_str(), op->type.c_str(),
                                               ((sel_.mirror_copy_mask & 1u) != 0u || sel_.mirror_x_side) ? " [-X]" : "",
                                               (sel_.mirror_copy_mask & 2u) != 0u ? " [-Y]" : "",
                                               (sel_.mirror_copy_mask & 4u) != 0u ? " [-Z]" : "");
                            const float ax = sh_x0 + std::max(0.0f, insp_w - act_w);
                            ImGui::SameLine();
                            if (ax > ImGui::GetCursorPosX()) ImGui::SetCursorPosX(ax);
                            if (studio_icon_button(atlas, "##CpAttr", StudioIconId::CopyAttr, ImVec2(22.0f, 19.0f), 12.0f, "Cp")) copy_shape_attrs(*op);
                            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Copy shape attributes");
                            ImGui::SameLine(0.0f, 2.0f);
                            ImGui::BeginDisabled(!copied_shape_attrs_.valid);
                            if (studio_icon_button(atlas, "##PsAttr", StudioIconId::PasteAttr, ImVec2(22.0f, 19.0f), 12.0f, "Ps")) paste_shape_attrs(*op);
                            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Paste shape attributes");
                            ImGui::EndDisabled();
                            ImGui::SameLine(0.0f, 2.0f);
                            if (studio_icon_button(atlas, "##RsAttr", StudioIconId::ResetAttr, ImVec2(22.0f, 19.0f), 12.0f, "Rs")) reset_shape_attrs(*op);
                            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Reset shape attributes");
                        }

                        // ConjureSDF Semantic CSG Boolean Mode (5 pills)
                        {
                            const float bw5 = std::max(26.0f, (insp_w - 4.0f * isp) / 5.0f);
                            auto csg_btn = [&](const char* sid, StudioIconId ic, const char* lbl, const char* mval, bool match_empty) {
                                const auto cinfo = csg_visual_info(mval);
                                const bool is_cur = match_empty ? (op->mode.empty() || op->mode == "union") : (op->mode == mval);
                                const ImVec4 ic_tint = is_cur
                                    ? ImVec4(1.0f, 1.0f, 1.0f, 1.0f)
                                    : ImVec4(0.42f + 0.58f * cinfo.color.x, 0.42f + 0.58f * cinfo.color.y, 0.42f + 0.58f * cinfo.color.z, 1.0f);
                                if (studio_icon_button(atlas, sid, ic, ImVec2(bw5, 22.0f), 13.0f, lbl,
                                                       is_cur, cinfo.color, ic_tint)) {
                                    if (!is_cur) {
                                        op->mode = mval;
                                        sync_document_to_engine("CSG Boolean Mode", true, false);
                                    }
                                }
                            };
                            csg_btn("##MUni", StudioIconId::CsgUnion, "Uni", "", true); ImGui::SameLine();
                            csg_btn("##MSub", StudioIconId::CsgSubtract, "Sub", "sub", false); ImGui::SameLine();
                            csg_btn("##MInt", StudioIconId::CsgIntersect, "Int", "intersect", false); ImGui::SameLine();
                            csg_btn("##MIns", StudioIconId::CsgInset, "Ins", "inset", false); ImGui::SameLine();
                            csg_btn("##MRep", StudioIconId::CsgReplace, "Rep", "rep", false);
                        }

                        // Blend Style & Blend k
                        {
                            const float bw4 = std::max(30.0f, (insp_w - 3.0f * isp) / 4.0f);
                            const bool is_hard = (!op->has_blend || op->blend <= 1e-4f);
                            if (studio_icon_button(atlas, "##BHrd", StudioIconId::BlendNone, ImVec2(bw4, 20.0f), 13.0f, "Hrd", is_hard, blue_act)) {
                                op->has_blend = false; op->blend = 0.0f; op->blend_style = 0u; op->blend_chamfer = false;
                                sync_document_to_engine("Blend Hard", true, false);
                            }
                            ImGui::SameLine();
                            if (studio_icon_button(atlas, "##BSmt", StudioIconId::BlendSmooth, ImVec2(bw4, 20.0f), 13.0f, "Smt",
                                                   (!is_hard && op->blend_style == 0u), blue_act)) {
                                op->has_blend = true; if (op->blend <= 1e-4f) op->blend = 3.0f; op->blend_style = 0u; op->blend_chamfer = false;
                                sync_document_to_engine("Blend Smooth", true, false);
                            }
                            ImGui::SameLine();
                            if (studio_icon_button(atlas, "##BChm", StudioIconId::BlendChamfer, ImVec2(bw4, 20.0f), 13.0f, "Chm",
                                                   (!is_hard && op->blend_style == 1u), blue_act)) {
                                op->has_blend = true; if (op->blend <= 1e-4f) op->blend = 3.0f; op->blend_style = 1u; op->blend_chamfer = true;
                                sync_document_to_engine("Blend Chamfer", true, false);
                            }
                            ImGui::SameLine();
                            if (studio_icon_button(atlas, "##BInv", StudioIconId::BlendInverted, ImVec2(bw4, 20.0f), 13.0f, "Inv",
                                                   (!is_hard && op->blend_style == 2u), blue_act)) {
                                op->has_blend = true; if (op->blend <= 1e-4f) op->blend = 3.0f; op->blend_style = 2u; op->blend_chamfer = false;
                                sync_document_to_engine("Blend Inverted", true, false);
                            }
                        }

                        // MODO 2-Column Shape Properties Table
                        if (begin_prop_table("##ShapeMainTbl")) {
                            prop_row_label("Blend k (mm)");
                            if (ImGui::SliderFloat("##BlendK", &op->blend, 0.0f, 32.0f, "%.2f")) {
                                op->has_blend = (op->blend > 1e-4f);
                                camera_dirty_ = true;
                                sync_document_to_engine("", false, false);
                            }
                            if (ImGui::IsItemActivated()) history_.begin_drag("Blend k", doc_, sel_);
                            if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);

                            // Profile Sweep Row
                            const bool supports_sweep =
                                (op->type == "cube" || op->type == "triangle" || op->type == "polygon" ||
                                 op->type == "rhombus" || op->type == "jt" || op->type == "cylinder" ||
                                 op->type == "bpoly" || op->type == "bezier" ||
                                 op->type == "chr" || op->type == "svg" || op->type == "circle");
                            if (supports_sweep) {
                                prop_row_label("Profile Sweep");
                                const float sw_avail = std::max(72.0f, ImGui::GetContentRegionAvail().x);
                                const float sw_w = std::max(22.0f, (sw_avail - 4.0f) / 3.0f);
                                auto sweep_btn = [&](const char* sid, const char* lbl, const char* op_val) {
                                    const bool is_cur = (op->op == op_val) || (op_val[0] == '\0' && op->op != "revolve" && op->op != "torus");
                                    if (is_cur) ImGui::PushStyleColor(ImGuiCol_Button, blue_act);
                                    if (ImGui::Button(lbl, ImVec2(sw_w, 19.0f))) {
                                        op->op = op_val;
                                        sync_document_to_engine("Profile Sweep Mode", true, false);
                                    }
                                    if (is_cur) ImGui::PopStyleColor();
                                    (void)sid;
                                };
                                sweep_btn("##swExt", "Ext", ""); ImGui::SameLine(0.0f, 2.0f);
                                sweep_btn("##swRev", "Rev", "revolve"); ImGui::SameLine(0.0f, 2.0f);
                                sweep_btn("##swTor", "Tor", "torus");
                            }

                            // Compact 3x3 Axis-Colored Matrix: Mirror / Local / Half Clip
                            {
                                const ImVec4 ax_c[3]{
                                    ImVec4(0.851f, 0.306f, 0.306f, 1.0f),
                                    ImVec4(0.220f, 0.659f, 0.424f, 1.0f),
                                    ImVec4(0.227f, 0.494f, 0.941f, 1.0f)
                                };
                                auto draw_ax3_pills = [&](const char* id_pfx, uint32_t mask, const std::function<void(uint32_t)>& on_change) {
                                    const float cw = std::max(20.0f, (ImGui::GetContentRegionAvail().x - 4.0f) / 3.0f);
                                    for (int a = 0; a < 3; ++a) {
                                        if (a > 0) ImGui::SameLine(0.0f, 2.0f);
                                        const uint32_t bit = (1u << a);
                                        const bool on = (mask & bit) != 0u;
                                        char bl[16];
                                        std::snprintf(bl, sizeof(bl), "%c##%s%d", "XYZ"[a], id_pfx, a);
                                        if (on) ImGui::PushStyleColor(ImGuiCol_Button, ax_c[a]);
                                        if (ImGui::Button(bl, ImVec2(cw, 19.0f))) {
                                            on_change(mask ^ bit);
                                        }
                                        if (on) ImGui::PopStyleColor();
                                    }
                                };

                                prop_row_label("Mirror (M)");
                                draw_ax3_pills("imr", op->has_m_flag ? static_cast<uint32_t>(op->m_flag & 7) : 0u, [&](uint32_t nm) {
                                    op->m_flag = static_cast<int32_t>(nm);
                                    op->has_m_flag = (nm != 0u);
                                    sel_.mirror_copy_mask &= static_cast<uint8_t>(nm);
                                    sel_.mirror_x_side = (sel_.mirror_copy_mask & 1u) != 0u;
                                    sync_document_to_engine("Object Mirror", true, false);
                                });

                                prop_row_label("Local Sym");
                                draw_ax3_pills("ilm", op->has_lm ? (op->lm_mask & 7u) : 0u, [&](uint32_t nl) {
                                    op->lm_mask = nl;
                                    op->has_lm = (nl != 0u);
                                    sync_document_to_engine("Local Symmetry", true, false);
                                });

                                prop_row_label("Half Clip");
                                draw_ax3_pills("ihl", op->half_mask & 7u, [&](uint32_t nh) {
                                    op->half_mask = nh;
                                    op->has_half = (nh != 0u);
                                    sync_document_to_engine("Half Clip", true, false);
                                });
                            }

                            // Dual % / mm Shape Rows
                            const float min_h_loc = std::max(0.05f, std::min({op->transform.s[0], op->transform.s[1], op->transform.s[2]}));
                            const float min_xy_loc = std::max(0.05f, std::min(op->transform.s[0], op->transform.s[1]));

                            auto pct_mm_row = [&](const char* lbl, const char* uid,
                                                  float& pct_val, bool& has_pct,
                                                  float& mm_val, bool& has_mm, bool& in_mm,
                                                  float max_mm_ref, float reserve_tail_w = 0.0f) {
                                prop_row_label(lbl);
                                const float cell_w = std::max(54.0f, ImGui::GetContentRegionAvail().x);
                                const float unit_w = 26.0f;
                                char btn_lbl[24];
                                std::snprintf(btn_lbl, sizeof(btn_lbl), "%s##%s_u", in_mm ? "mm" : "%", uid);
                                if (ImGui::Button(btn_lbl, ImVec2(unit_w, 19.0f))) {
                                    if (!in_mm) {
                                        mm_val = std::clamp(pct_val * max_mm_ref, 0.0f, max_mm_ref);
                                        has_mm = (mm_val > 1e-4f);
                                        in_mm = true;
                                    } else {
                                        pct_val = (max_mm_ref > 1e-4f) ? std::clamp(mm_val / max_mm_ref, 0.0f, 1.0f) : 0.0f;
                                        has_pct = (pct_val > 1e-4f);
                                        in_mm = false;
                                    }
                                    sync_document_to_engine(std::string("Unit ") + lbl, true, false);
                                }
                                ImGui::SameLine(0.0f, 3.0f);
                                ImGui::SetNextItemWidth(std::max(30.0f, cell_w - unit_w - 3.0f - reserve_tail_w));
                                char sid[24];
                                std::snprintf(sid, sizeof(sid), "##%s_sl", uid);
                                if (in_mm) {
                                    float v = mm_val;
                                    if (ImGui::SliderFloat(sid, &v, 0.0f, std::max(0.5f, max_mm_ref), "%.2f")) {
                                        mm_val = v;
                                        has_mm = (v > 1e-4f);
                                        pct_val = (max_mm_ref > 1e-4f) ? std::clamp(v / max_mm_ref, 0.0f, 1.0f) : 0.0f;
                                        has_pct = false;
                                        sync_document_to_engine("", false, false);
                                    }
                                    if (ImGui::IsItemActivated()) history_.begin_drag(lbl, doc_, sel_);
                                    if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
                                } else {
                                    float v = std::clamp(pct_val, 0.0f, 1.0f);
                                    if (ImGui::SliderFloat(sid, &v, 0.0f, 1.0f, "%.2f")) {
                                        pct_val = v;
                                        has_pct = (v > 1e-4f);
                                        sync_document_to_engine("", false, false);
                                    }
                                    if (ImGui::IsItemActivated()) history_.begin_drag(lbl, doc_, sel_);
                                    if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
                                }
                            };

                            const bool is_contour_t =
                                (op->type == "bpoly" || op->type == "chr" || op->type == "svg" || op->type == "circle");
                            if (op->type == "cube" || op->type == "cylinder" || op->type == "rhombus" ||
                                op->type == "jt" || op->type == "triangle" || op->type == "polygon" || is_contour_t) {
                                pct_mm_row("Round", "rnd", op->round_pct, op->has_round_pct,
                                           op->round_v, op->has_round_v, op->round_in_mm, min_xy_loc);
                                pct_mm_row("Bevel", "bvl", op->bevel_pct, op->has_bevel_pct,
                                           op->bevel, op->has_bevel, op->bevel_in_mm, min_h_loc);
                            }
                            if (op->type == "cube") {
                                float dummy_pct = op->edge_chamfer_pct;
                                pct_mm_row("Chamfer", "echm", op->edge_chamfer_pct, op->has_edge_chamfer,
                                           dummy_pct, op->has_edge_chamfer, op->edge_chamfer_in_mm, min_xy_loc);
                                if (op->edge_chamfer_in_mm) op->edge_chamfer_pct = dummy_pct;
                            }
                            if (op->type == "cube" || op->type == "sphere" || op->type == "ellipsoid" ||
                                op->type == "cylinder" || op->type == "rhombus" || op->type == "jt" ||
                                op->type == "triangle" || op->type == "polygon" || op->type == "hex_prism" || is_contour_t) {
                                pct_mm_row("Hole", "hole", op->hole_pct, op->has_hole_pct,
                                           op->hole_v, op->has_hole_v, op->hole_in_mm, min_xy_loc * 0.96f);
                            }
                            pct_mm_row("Shell", "shl", op->shell_pct, op->has_shell_pct,
                                       op->shell_v, op->has_shell_v, op->shell_in_mm, min_h_loc * 0.99f);

                            if (op->type == "cube" || op->type == "cylinder" || op->type == "rhombus" ||
                                op->type == "jt" || op->type == "triangle" || op->type == "polygon" ||
                                op->type == "bicapsule" || op->type == "round_cone" || is_contour_t) {
                                // Fixed right-edge fit for 45deg toggle pill inside Cone row!
                                pct_mm_row("Cone", "cone", op->cone_pct, op->has_cone_pct,
                                           op->cone_v, op->has_cone_v, op->cone_in_mm, min_xy_loc, 36.0f);
                                ImGui::SameLine(0.0f, 3.0f);
                                if (op->cone_iso) ImGui::PushStyleColor(ImGuiCol_Button, amber_act);
                                if (ImGui::Button("45°##cn45", ImVec2(33.0f, 19.0f))) {
                                    op->cone_iso = !op->cone_iso;
                                    sync_document_to_engine("45deg Cone Mode", true, false);
                                }
                                if (op->cone_iso) ImGui::PopStyleColor();
                                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Lock cone slope to 45 degrees");
                            }

                            if (op->type == "sphere" || op->type == "ellipsoid") {
                                prop_row_label("Power");
                                float pw = op->has_power ? std::clamp(op->power, 0.5f, 8.0f) : 2.0f;
                                if (ImGui::SliderFloat("##SphPow", &pw, 0.5f, 8.0f, "%.2f")) {
                                    op->power = pw;
                                    op->has_power = (std::abs(pw - 2.0f) > 0.01f);
                                    sync_document_to_engine("", false, false);
                                }
                                if (ImGui::IsItemActivated()) history_.begin_drag("Superellipsoid Power", doc_, sel_);
                                if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
                            }
                            if (op->type == "polygon") {
                                prop_row_label("Sides / Star");
                                const float cw = std::max(34.0f, (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f);
                                int sides = (op->has_n_sides && op->n_sides >= 3) ? op->n_sides : 6;
                                ImGui::SetNextItemWidth(cw);
                                if (ImGui::SliderInt("##PolyN", &sides, 3, 64, "N:%d")) {
                                    op->n_sides = sides; op->has_n_sides = true;
                                    sync_document_to_engine("Polygon Sides", true, false);
                                }
                                ImGui::SameLine(0.0f, 4.0f);
                                float sp_pct = std::clamp(op->star_pct, 0.0f, 0.92f);
                                ImGui::SetNextItemWidth(cw);
                                if (ImGui::SliderFloat("##PolyStar", &sp_pct, 0.0f, 0.92f, "*:%.2f")) {
                                    op->star_pct = sp_pct; op->has_star_pct = (sp_pct > 1e-4f);
                                    sync_document_to_engine("", false, false);
                                }
                                if (ImGui::IsItemActivated()) history_.begin_drag("Polygon Star", doc_, sel_);
                                if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
                            }
                            if (op->type == "triangle") {
                                prop_row_label("Top W / Skew");
                                const float cw = std::max(34.0f, (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f);
                                float tw = std::clamp(op->top_w_pct, 0.0f, 1.0f);
                                ImGui::SetNextItemWidth(cw);
                                if (ImGui::SliderFloat("##TriTW", &tw, 0.0f, 1.0f, "W:%.2f")) {
                                    op->top_w_pct = tw; op->has_top_w = (tw > 1e-4f);
                                    sync_document_to_engine("", false, false);
                                }
                                if (ImGui::IsItemActivated()) history_.begin_drag("Triangle Top W", doc_, sel_);
                                if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
                                ImGui::SameLine(0.0f, 4.0f);
                                float tv = std::clamp(op->top_v_pct, -1.0f, 1.0f);
                                ImGui::SetNextItemWidth(cw);
                                if (ImGui::SliderFloat("##TriTS", &tv, -1.0f, 1.0f, "S:%.2f")) {
                                    op->top_v_pct = tv; op->has_top_v = (std::abs(tv) > 1e-4f);
                                    sync_document_to_engine("", false, false);
                                }
                                if (ImGui::IsItemActivated()) history_.begin_drag("Triangle Top Skew", doc_, sel_);
                                if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
                            }
                            if (op->type == "rhombus" || op->type == "jt") {
                                prop_row_label("Belt / Curved");
                                float ym = op->rhombus_y_mid;
                                ImGui::SetNextItemWidth(std::max(44.0f, ImGui::GetContentRegionAvail().x - 54.0f));
                                if (ImGui::SliderFloat("##RhYm", &ym, -0.92f, 0.92f, "%.2f")) {
                                    op->rhombus_y_mid = ym;
                                    sync_document_to_engine("", false, false);
                                }
                                if (ImGui::IsItemActivated()) history_.begin_drag("Rhombus Belt Offset", doc_, sel_);
                                if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);
                                ImGui::SameLine(0.0f, 4.0f);
                                if (ImGui::Checkbox("Crv##jtc", &op->jt_curved)) {
                                    op->has_curved = true;
                                    sync_document_to_engine("Curved Joint", true, false);
                                }
                            }
                            ImGui::EndTable();
                        }

                        draw_contour_inspector(*op);

                        if (doc::is_curve_op_type(op->type)) {
                            draw_tube_profile_quick_controls(*op);
                            draw_curve_inspector(*op);
                        }

                        // Collapsible Modifiers (Kaleidoscope / Planar Slice / Bone) - open if active
                        ImGui::Separator();
                        const bool mod_active = (op->k_count > 1u || op->k_dihedral || op->slice_enabled || !op->bone_id.empty());
                        const ImGuiTreeNodeFlags mod_flags = (mod_active || show_secondary_modifiers_) ? ImGuiTreeNodeFlags_DefaultOpen : 0;
                        if (ImGui::CollapsingHeader("Modifiers (Kaleidoscope / Slice / Bone)", mod_flags)) {
                            if (begin_prop_table("##ModsTbl")) {
                                prop_row_label("Kaleidoscope");
                                int k_ui = static_cast<int>(std::clamp(op->k_count, 1u, 16u));
                                if (ImGui::SliderInt("##KalN", &k_ui, 1, 16)) {
                                    op->k_count = static_cast<uint32_t>(k_ui);
                                    sync_document_to_engine("Kaleidoscope Count", true, false);
                                }
                                if (op->k_count > 1u || op->k_dihedral) {
                                    prop_row_label("Rad Axis");
                                    for (int ka = 0; ka < 3; ++ka) {
                                        const char* lbls[3]{"X##kalax", "Y##kalax", "Z##kalax"};
                                        if (ka > 0) ImGui::SameLine(0.0f, 3.0f);
                                        if (ImGui::RadioButton(lbls[ka], op->k_axis == static_cast<uint32_t>(ka))) {
                                            op->k_axis = static_cast<uint32_t>(ka);
                                            sync_document_to_engine("Kaleidoscope Axis", true, false);
                                        }
                                    }
                                    ImGui::SameLine();
                                    if (ImGui::Checkbox("Dih##kdih", &op->k_dihedral)) {
                                        sync_document_to_engine("Kaleidoscope Dihedral", true, false);
                                    }
                                }
                                prop_row_label("Planar Slice");
                                if (ImGui::Checkbox("Enable##plsl", &op->slice_enabled)) {
                                    sync_document_to_engine("Toggle Planar Slice", true, false);
                                }
                                if (op->slice_enabled) {
                                    prop_row_label("Slice Offset");
                                    const bool off_chg = ImGui::DragFloat("##SlOff", &op->slice_offset, 0.25f, -500.0f, 500.0f, "%.2f");
                                    if (ImGui::IsItemActivated()) history_.begin_drag("Slice Offset", doc_, sel_);
                                    if (off_chg) sync_document_to_engine("", false, false);
                                    if (ImGui::IsItemDeactivatedAfterEdit()) history_.commit_drag(doc_, sel_);

                                    prop_row_label("Slice Normal");
                                    if (ImGui::SmallButton("Nx")) { op->slice_normal = {1.0f, 0.0f, 0.0f}; sync_document_to_engine("Slice Normal X", true, false); }
                                    ImGui::SameLine(0.0f, 3.0f);
                                    if (ImGui::SmallButton("Ny")) { op->slice_normal = {0.0f, 1.0f, 0.0f}; sync_document_to_engine("Slice Normal Y", true, false); }
                                    ImGui::SameLine(0.0f, 3.0f);
                                    if (ImGui::SmallButton("Nz")) { op->slice_normal = {0.0f, 0.0f, 1.0f}; sync_document_to_engine("Slice Normal Z", true, false); }
                                    ImGui::SameLine(0.0f, 4.0f);
                                    if (ImGui::Checkbox("Flip", &op->slice_flip)) {
                                        sync_document_to_engine("Flip Planar Slice", true, false);
                                    }
                                }
                                if (doc_.has_rig && !doc_.rig.nodes.empty()) {
                                    prop_row_label("Bone Bind");
                                    const char* cur_bone = op->bone_id.empty() ? "(None)" : op->bone_id.c_str();
                                    if (ImGui::BeginCombo("##BoneBind", cur_bone)) {
                                        if (ImGui::Selectable("(None)", op->bone_id.empty())) {
                                            op->bone_id.clear();
                                            sync_document_to_engine("Unbind Bone", true, false);
                                        }
                                        for (const auto& bn : doc_.rig.nodes) {
                                            if (ImGui::Selectable(bn.id.c_str(), op->bone_id == bn.id)) {
                                                op->bone_id = bn.id;
                                                sync_document_to_engine("Bind Bone", true, false);
                                            }
                                        }
                                        ImGui::EndCombo();
                                    }
                                }
                                ImGui::EndTable();
                            }
                        }
                    } // RightModelTab::Shape

                    if (right_model_tab_ == RightModelTab::Transform) {
                        ImGui::Separator();
                        draw_live_transform_fields(op->transform, false, "OpTr", "Shape Transform",
                                                   nullptr, nullptr, nullptr, obj->id, op->id);
                        draw_array_inspector(op->array, op->has_array, false, op->id, "OpArr");
                    }
                    (void)ibw3;
                }
            }
        }

        if (right_model_tab_ == RightModelTab::Transform) {
            ImGui::Separator();
            if (ImGui::CollapsingHeader("Micro-Rotate & Align", ImGuiTreeNodeFlags_DefaultOpen)) {
                ImGui::Text("Axis:"); ImGui::SameLine();
                if (ImGui::RadioButton("X##rotax", rot_step_axis_ == 0)) rot_step_axis_ = 0; ImGui::SameLine();
                if (ImGui::RadioButton("Y##rotax", rot_step_axis_ == 1)) rot_step_axis_ = 1; ImGui::SameLine();
                if (ImGui::RadioButton("Z##rotax", rot_step_axis_ == 2)) rot_step_axis_ = 2;

                const float avail = std::max(120.0f, ImGui::GetContentRegionAvail().x);
                const float bw4 = std::max(28.0f, (avail - 3.0f * sp) * 0.25f);
                auto step_btn = [&](const char* lbl, float deg) {
                    if (ImGui::Button(lbl, ImVec2(bw4, 0.0f))) {
                        micro_rotate_selected(rot_step_axis_, deg, std::string("Rotate ") + lbl);
                    }
                };
                step_btn("-90", -90.0f); ImGui::SameLine();
                step_btn("-15", -15.0f); ImGui::SameLine();
                step_btn("-5", -5.0f); ImGui::SameLine();
                step_btn("-1", -1.0f);
                step_btn("+1", +1.0f); ImGui::SameLine();
                step_btn("+5", +5.0f); ImGui::SameLine();
                step_btn("+15", +15.0f); ImGui::SameLine();
                step_btn("+90", +90.0f);

                const float bw2 = std::max(40.0f, (avail - sp) * 0.5f);
                const float bw3 = std::max(32.0f, (avail - 2.0f * sp) / 3.0f);
                if (ImGui::Button("Snap 90 (N)", ImVec2(bw2, 0.0f))) snap_selected_rotation_to_nearest_90();
                ImGui::SameLine();
                if (ImGui::Button("Reset Rot", ImVec2(bw2, 0.0f))) {
                    const std::array<float, 9> id_r{1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
                    if (sel_.shape_mode && hdr_grp) {
                        auto reset_tree = [&](const auto& self_fn, doc::CsgOpNode& op) -> void {
                            if (op.type == "group") { for (auto& ch : op.children) self_fn(self_fn, ch); return; }
                            op.transform.r = id_r;
                        };
                        for (uint32_t oid : op_roots) {
                            if (auto* op = doc::find_op_recursive(const_cast<std::vector<doc::CsgOpNode>&>(hdr_grp->ops), oid)) {
                                reset_tree(reset_tree, *op);
                            }
                        }
                    } else {
                        for (uint32_t rid : obj_roots) {
                            if (auto* ro = doc::find_object(doc_, rid)) {
                                ro->transform.r = id_r;
                                ro->has_r = false;
                            }
                        }
                    }
                    sync_document_to_engine("Reset Rotation", true, false);
                }
                if (ImGui::Button("Flip X", ImVec2(bw3, 0.0f))) flip_selected_axis(0); ImGui::SameLine();
                if (ImGui::Button("Flip Y", ImVec2(bw3, 0.0f))) flip_selected_axis(1); ImGui::SameLine();
                if (ImGui::Button("Flip Z", ImVec2(bw3, 0.0f))) flip_selected_axis(2);

                ImGui::Spacing();
                ImGui::TextUnformatted("Align & Ref Snap:");
                if (ImGui::RadioButton("Origin/Floor##alref", align_ref_mode_ == 0)) align_ref_mode_ = 0; ImGui::SameLine();
                if (ImGui::RadioButton("Target Obj##alref", align_ref_mode_ == 1)) align_ref_mode_ = 1;
                if (align_ref_mode_ == 1) {
                    std::string cur_tgt = "(None)";
                    for (const auto& o : doc_.objects) {
                        if (o.id == align_target_obj_id_) { cur_tgt = o.name + " #" + std::to_string(o.id); break; }
                    }
                    if (ImGui::BeginCombo("Target##altgt", cur_tgt.c_str())) {
                        for (const auto& o : doc_.objects) {
                            if (o.id == obj->id) continue;
                            const bool is_sel = (o.id == align_target_obj_id_);
                            const std::string lbl = o.name + " #" + std::to_string(o.id);
                            if (ImGui::Selectable(lbl.c_str(), is_sel)) align_target_obj_id_ = o.id;
                            if (is_sel) ImGui::SetItemDefaultFocus();
                        }
                        ImGui::EndCombo();
                    }
                }
                if (ImGui::Button("Cx##alcx", ImVec2(bw3, 0.0f))) align_selected(0, 0); ImGui::SameLine();
                if (ImGui::Button("Cy##alcy", ImVec2(bw3, 0.0f))) align_selected(1, 0); ImGui::SameLine();
                if (ImGui::Button("Cz##alcz", ImVec2(bw3, 0.0f))) align_selected(2, 0);
                if (ImGui::Button("Ax##alax", ImVec2(bw3, 0.0f))) align_selected(0, 1); ImGui::SameLine();
                if (ImGui::Button("Ay##alay", ImVec2(bw3, 0.0f))) align_selected(1, 1); ImGui::SameLine();
                if (ImGui::Button("Az##alaz", ImVec2(bw3, 0.0f))) align_selected(2, 1);
                if (ImGui::Button("Snap Object", ImVec2(avail, 0.0f))) snap_object_to_floor_or_target();
                if (ImGui::Button("Reset Pos (0,0,0)##alZeroPos", ImVec2(avail, 0.0f))) {
                    const GizmoFrame gf = compute_selection_world_frame(doc_, sel_, GizmoSpace::World);
                    if (gf.valid) {
                        history_.begin_drag("Reset Position (0,0,0)", doc_, sel_);
                        if (apply_selection_world_translation(
                                doc_, sel_, {-gf.origin_world[0], -gf.origin_world[1], -gf.origin_world[2]})) {
                            sync_document_to_engine("", false, false);
                            history_.commit_drag(doc_, sel_);
                        }
                    }
                }

                ImGui::Spacing();
                ImGui::TextUnformatted("Ref-D (Target Size mm):");
                if (ImGui::RadioButton("X##refd", ref_dim_axis_ == 0)) ref_dim_axis_ = 0; ImGui::SameLine();
                if (ImGui::RadioButton("Y##refd", ref_dim_axis_ == 1)) ref_dim_axis_ = 1; ImGui::SameLine();
                if (ImGui::RadioButton("Z##refd", ref_dim_axis_ == 2)) ref_dim_axis_ = 2; ImGui::SameLine();
                if (ImGui::SmallButton("Cur")) {
                    std::array<float, 3> bmin{}, bmax{};
                    if (compute_selection_world_bounds(doc_, sel_, bmin, bmax)) {
                        ref_dim_target_mm_ = std::max(0.1f, bmax[ref_dim_axis_] - bmin[ref_dim_axis_]);
                    }
                }
                ImGui::SetNextItemWidth(std::max(60.0f, avail - 72.0f));
                ImGui::InputFloat("##refd_mm", &ref_dim_target_mm_, 1.0f, 10.0f, "%.2f");
                ImGui::SameLine();
                if (ImGui::Button("Ref-D", ImVec2(64.0f, 0.0f))) apply_ref_dimension(ref_dim_axis_, ref_dim_target_mm_);
            }
        } // RightModelTab::Transform

        if (right_model_tab_ == RightModelTab::Shader && !is_folder_sel) {
            ImGui::Separator();
            if (ImGui::CollapsingHeader("Shader, Material & Palette (P5.4)", ImGuiTreeNodeFlags_DefaultOpen)) {
                draw_material_shader_controls(obj, true);
                ImGui::SliderFloat("OBJ Cell (mm)", &export_spacing_mm_, 0.1f, 2.0f, "%.2f");
            }
        }
    }

    if (right_model_tab_ == RightModelTab::Shader) {
        const auto st = host_.engine().stats();
        const uint32_t used_slots = (st.max_atlas_slots >= st.free_slots) ? (st.max_atlas_slots - st.free_slots) : 0u;
        const float atlas_frac = (st.max_atlas_slots > 0u) ? std::clamp(float(used_slots) / float(st.max_atlas_slots), 0.0f, 1.0f) : 0.0f;
        const uint32_t used_meta = (st.max_meta_pool >= st.free_meta) ? (st.max_meta_pool - st.free_meta) : 0u;
        const float meta_frac = (st.max_meta_pool > 0u) ? std::clamp(float(used_meta) / float(st.max_meta_pool), 0.0f, 1.0f) : 0.0f;

        ImGui::Separator();
        const ImGuiTreeNodeFlags mtr_flags = show_metrics_panel_ ? ImGuiTreeNodeFlags_DefaultOpen : 0;
        if (ImGui::CollapsingHeader("Metrics & Thermometer", mtr_flags)) {
            const ImVec4 bar_col = (atlas_frac > 0.88f) ? ImVec4(0.85f, 0.25f, 0.22f, 1.0f)
                                 : (atlas_frac > 0.70f ? ImVec4(0.88f, 0.62f, 0.18f, 1.0f)
                                                       : ImVec4(0.24f, 0.68f, 0.42f, 1.0f));
            char ov[48];
            std::snprintf(ov, sizeof(ov), "Atlas %.1f%% (%u free)", atlas_frac * 100.0f, st.free_slots);
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram, bar_col);
            ImGui::ProgressBar(atlas_frac, ImVec2(-1.0f, 14.0f), ov);
            ImGui::PopStyleColor();
            ImGui::Text("  Meta: %.1f%% (%u free | tomb %u)", meta_frac * 100.0f, st.free_meta, st.tombstones);
            ImGui::Text("  Sync CPU+GPU: %.2f ms | Coarse %u", last_sync_ms_, st.coarse_bricks);
            ImGui::Text("  Undo / Redo:  %zu / %zu", history_.undo_count(), history_.redo_count());
            ImGui::Text("  Edits / Grps: %u / %u (depth %u)", compiled_doc_.stats.emitted_edits,
                        compiled_doc_.stats.emitted_groups, compiled_doc_.stats.max_depth);
            if (!compiled_doc_.diagnostics.empty()) {
                ImGui::TextDisabled("Diagnostics: %zu (%u det<0, %u approx, %u depth, %u kal)",
                                    compiled_doc_.diagnostics.size(),
                                    compiled_doc_.stats.mirrored_matrices,
                                    compiled_doc_.stats.approximated_shapes,
                                    compiled_doc_.stats.depth_limit_warnings,
                                    compiled_doc_.stats.kaleidoscope_cap_warnings);
            }
        }
    }
    ImGui::EndChild();
}

bool StudioApp::tick_frame(
    bool force_render,
    bool force_immediate_resize,
    const std::function<void(const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h)>& capture_cb) {
    poll_export_completion();
    if (!host_.begin_ui_frame()) {
        return false;
    }

    const ImGuiViewport* main_vp = ImGui::GetMainViewport();
    const float status_h = 26.0f;
    const float splitter_w = 6.0f;

    ImGui::SetNextWindowPos(main_vp->Pos);
    ImGui::SetNextWindowSize(main_vp->Size);
    constexpr ImGuiWindowFlags kRootFlags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus |
        ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::Begin("##SDFStudioRoot", nullptr, kRootFlags);
    ImGui::PopStyleVar(2);

    draw_top_toolbar();
    const float menu_h = top_chrome_h_;

    const float item_pad_y = ImGui::GetStyle().ItemSpacing.y * 2.0f;
    const float body_h = std::max(64.0f, main_vp->Size.y - menu_h - status_h - item_pad_y);
    const float max_side = std::max(140.0f, 0.36f * main_vp->Size.x);
    left_panel_w_ = std::clamp(left_panel_w_, 140.0f, max_side);
    right_panel_w_ = std::clamp(right_panel_w_, 140.0f, max_side);
    const float center_w = std::max(64.0f, main_vp->Size.x - left_panel_w_ - right_panel_w_ - 2.0f * splitter_w);

    draw_outliner_panel(body_h);

    // Left splitter
    ImGui::SameLine(0.0f, 0.0f);
    ImGui::InvisibleButton("##LeftSplitter", ImVec2(splitter_w, body_h));
    if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    if (ImGui::IsItemActive()) {
        is_splitter_dragging_ = true;
        left_panel_w_ = std::clamp(left_panel_w_ + ImGui::GetIO().MouseDelta.x, 140.0f, max_side);
    }

    // Center Viewport (Zero-Copy ImGui::Image + 3D Gizmo + DPI Pick + Surface Micro-Rotation)
    ImGui::SameLine(0.0f, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::BeginChild("##ViewportPane", ImVec2(center_w, body_h), false,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGuiWindow* viewport_imgui_win = ImGui::GetCurrentWindow();
    ImGui::PopStyleVar();

    const ImVec2 vp_pos = ImGui::GetCursorScreenPos();
    const ImVec2 vp_avail = ImGui::GetContentRegionAvail();
    const uint32_t vp_w = (vp_avail.x > 16.0f) ? static_cast<uint32_t>(std::floor(vp_avail.x)) : 0u;
    const uint32_t vp_h = (vp_avail.y > 16.0f) ? static_cast<uint32_t>(std::floor(vp_avail.y)) : 0u;
    last_vp_rect_ = {vp_pos.x, vp_pos.y, vp_avail.x, vp_avail.y};

    const bool hovered_vp = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup);
    handle_viewport_fly(hovered_vp);

    if (hovered_vp && !gizmo_.is_dragging()) {
        const ImGuiIO& io = ImGui::GetIO();
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
            vp_rmb_dragged_ = false;
            vp_rmb_press_pos_ = {io.MousePos.x, io.MousePos.y};
            if (io.KeyAlt && vp_w > 0u && vp_h > 0u) {
                uint32_t apx = 0u, apy = 0u;
                const uint32_t ew = (host_.engine().output_width() > 0u) ? host_.engine().output_width() : vp_w;
                const uint32_t eh = (host_.engine().output_height() > 0u) ? host_.engine().output_height() : vp_h;
                if (viewport_to_engine_pixel(last_vp_rect_, ew, eh, io.MousePos.x, io.MousePos.y, apx, apy)) {
                    begin_alt_orbit_at_pixel(apx, apy);
                } else {
                    alt_orbit_active_ = false;
                }
            } else {
                alt_orbit_active_ = false;
            }
        }
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Right, 0.0f)) {
            const float rdist = std::hypot(io.MousePos.x - vp_rmb_press_pos_[0], io.MousePos.y - vp_rmb_press_pos_[1]);
            if (rdist >= 4.0f) {
                vp_rmb_dragged_ = true;
            }
            if (alt_orbit_active_) {
                camera_.orbit_around_point(alt_orbit_pivot_, io.MouseDelta.x, io.MouseDelta.y);
            } else {
                camera_.orbit(io.MouseDelta.x, io.MouseDelta.y);
            }
            camera_dirty_ = true;
        }
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Right) && !vp_rmb_dragged_ && !io.KeyAlt) {
            ImGui::OpenPopup("##ViewportCtx");
        }
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f)) {
            camera_.pan(io.MouseDelta.x, io.MouseDelta.y, std::max(1.0f, vp_avail.y));
            camera_dirty_ = true;
        }
        if (std::abs(io.MouseWheel) > 1e-4f && !surface_array_dragging_) {
            camera_.zoom(io.MouseWheel);
            camera_dirty_ = true;
        }
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
        alt_orbit_active_ = false;
    }

    const auto now = std::chrono::steady_clock::now();
    const auto resize_dt_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(now - last_vp_resize_tp_).count();
    const bool splitter_active = ImGui::IsMouseDown(ImGuiMouseButton_Left) && is_splitter_dragging_;
    const bool allow_resize_now = force_immediate_resize || !splitter_active || (resize_dt_ms >= 100);
    if (!splitter_active) {
        is_splitter_dragging_ = false;
    }

    if (vp_w > 0u && vp_h > 0u) {
        const uint32_t cam_w = (allow_resize_now || host_.active_viewport_width() == 0u)
                                   ? vp_w
                                   : host_.active_viewport_width();
        const uint32_t cam_h = (allow_resize_now || host_.active_viewport_height() == 0u)
                                   ? vp_h
                                   : host_.active_viewport_height();

        // SpaceNavigator HID 6DoF update (gated by window focus)
        const float dt_sec = host_.last_delta_time_sec();
        const auto nav = host_.space_nav().update(
            dt_sec, host_.qpc_now(), host_.qpc_freq(), host_.window_focused());
        if (nav.active) {
            if (camera_.apply_spacenav(nav.tx, nav.ty, nav.tz, nav.rx, nav.ry, nav.rz, dt_sec)) {
                camera_dirty_ = true;
            }
            if (nav.edge_left) {
                camera_.focus_bounds(scene_focus_min_, scene_focus_max_);
                camera_dirty_ = true;
            }
            if (nav.edge_right) {
                toggle_shape_mode();
            }
        }

        sdf_engine::CameraView cam_view = camera_.to_camera_view(cam_w, cam_h);
        cam_view.lod_scale = effective_lod_scale();
        cam_view.emit_depth_diag = true;
        cam_view.enable_ssao = enable_ssao_ &&
                               (debug_view_ == sdf_engine::DebugView::Clay ||
                                debug_view_ == sdf_engine::DebugView::Shaded);
        cam_view.ssao_radius_mm = ssao_radius_mm_;
        cam_view.ssao_strength = ssao_strength_;
        cam_view.enable_hq_shadows = enable_hq_shadows_;
        host_.engine().set_camera(cam_view);

        // Drain hardware WM_POINTER pen events BEFORE viewport render so stroke updates appear same-frame.
        const auto hw_pen = host_.drain_pen_events();
        const bool ui_blocking_pen =
            !hovered_vp ||
            ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup) ||
            ImGui::IsAnyItemActive() ||
            gizmo_.is_dragging() ||
            !host_.window_focused() ||
            !pen_machine_.config().enabled;
        if (!hw_pen.empty() || (pen_machine_.is_capturing() && ui_blocking_pen)) {
            process_pen_events(hw_pen, ui_blocking_pen);
        }

        if (render_env_dirty_ && debug_view_ == sdf_engine::DebugView::PathRender) {
            host_.engine().set_render_env(render_env_);
            render_env_dirty_ = false;
        }
        const uint32_t tgt_spp = std::clamp(render_env_.target_spp, 1u, 1024u);
        const bool want_progressive_step =
            (debug_view_ == sdf_engine::DebugView::PathRender) &&
            (host_.engine().path_sample_count() < tgt_spp);
        const bool force_pen_render = pen_machine_.is_capturing() || host_.engine().has_pending_edits();
        const uint64_t before_resizes = host_.viewport_resize_count();
        const ImTextureID tex_id = host_.ensure_viewport_rendered(
            vp_w, vp_h, allow_resize_now,
            force_render || continuous_render_ || camera_dirty_ || force_pen_render || want_progressive_step);
        camera_dirty_ = false;
        if (host_.viewport_resize_count() != before_resizes) {
            last_vp_resize_tp_ = now;
        }
        if (debug_view_ == sdf_engine::DebugView::PathRender) {
            const uint32_t cur_spp = host_.engine().path_sample_count();
            if (cur_spp < tgt_spp || cur_spp < oidn_last_attempted_spp_) {
                oidn_last_attempted_spp_ = 0u;
            }
            if (render_env_.use_oidn != 0u &&
                tex_id != 0 &&
                cur_spp >= tgt_spp &&
                !host_.engine().stats().oidn_applied &&
                oidn_last_attempted_spp_ != cur_spp &&
                host_.engine().oidn_available()) {
                oidn_last_attempted_spp_ = cur_spp;
                std::string oerr;
                if (host_.engine().run_oidn_denoise(&oerr)) {
                    last_status_ = "OIDN denoised render @ " + std::to_string(cur_spp) + " SPP";
                }
            }
        }

        if (tex_id != 0) {
            ImGui::Image(ImTextureRef(tex_id), ImVec2(static_cast<float>(vp_w), static_cast<float>(vp_h)));
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("STUDIO_PALETTE_PRIM")) {
                    if (payload->Data && payload->DataSize == static_cast<int>(sizeof(PaletteDropPayload))) {
                        const auto* drop = static_cast<const PaletteDropPayload*>(payload->Data);
                        const ImVec2 mpos = ImGui::GetIO().MousePos;
                        place_primitive_at_viewport_pos(drop->prim, drop->mode, mpos.x, mpos.y,
                                                        drop->round_box, drop->cone);
                    }
                }
                if (const ImGuiPayload* kpay = ImGui::AcceptDragDropPayload("STUDIO_KITBASH_ASSET")) {
                    if (kpay->Data && kpay->DataSize == static_cast<int>(sizeof(KitbashDropPayload))) {
                        const auto* drop = static_cast<const KitbashDropPayload*>(kpay->Data);
                        const ImVec2 mpos = ImGui::GetIO().MousePos;
                        if (drop->asset_idx >= 0) {
                            place_kitbash_asset_at_viewport_pos(static_cast<size_t>(drop->asset_idx), mpos.x, mpos.y);
                        }
                    }
                }
                ImGui::EndDragDropTarget();
            }
        }

        // Priority: View Cube -> 3D Gizmo intercept <= 10px -> Ruler -> Curve/BPoly -> Surface Pick / Micro-Rotation / Mouse-Sculpt
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const bool viewcube_consumed = draw_view_cube_and_handle_input(
            dl, cam_view, last_vp_rect_, hovered_vp);
        const bool is_path_render = (debug_view_ == sdf_engine::DebugView::PathRender);
        const ImGuiIO& gm_io = ImGui::GetIO();
        const ImVec2 gm_pos = gm_io.MousePos;
        const bool mouse_in_vp = last_vp_rect_.contains(gm_pos.x, gm_pos.y);
        const bool any_popup_open_vp = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
        const bool vp_click_or_hover = hovered_vp || (mouse_in_vp && !ImGui::IsAnyItemHovered());
        const bool point_overlay_busy =
            curve_pt_snap_dragging_ || curve_pt_free_dragging_ || curve_pt_press_armed_ ||
            bpoly_vert_dragging_ || bpoly_fillet_dragging_ || bpoly_vert_press_armed_ || bpoly_fillet_press_armed_ ||
            loft_vert_dragging_ || loft_vert_press_armed_;
        bool ctrl_overlay_chord = false;
        if (!is_path_render && gm_io.KeyCtrl && !gm_io.KeyShift && !gm_io.KeyAlt &&
            !gizmo_.is_dragging() && is_shape_target()) {
            if (const auto* obj = doc::find_object(doc_, sel_.object_id)) {
                if (const auto* grp = doc::find_group_by_cid(doc_, obj->cid)) {
                    if (const auto* aop = doc::find_op_recursive(grp->ops, sel_.op_id)) {
                        ctrl_overlay_chord = doc::is_curve_op_type(aop->type) || aop->type == "bpoly";
                    }
                }
            }
        }
        const bool suppress_gz_center = !is_path_render && vp_click_or_hover && !any_popup_open_vp && !viewcube_consumed &&
                                        is_unselected_overlay_point_hovered(cam_view, last_vp_rect_, gm_pos);
        const bool suppress_gz_for_loft_dot = suppress_gz_center && !gizmo_.is_dragging() &&
                                              sel_.loft_station_idx >= 0 && sel_.loft_vert_idx < 0;
        GizmoUpdateResult gz{};
        if (!is_path_render) {
            gz = gizmo_.update_and_draw(
                dl, cam_view, last_vp_rect_,
                vp_click_or_hover && !any_popup_open_vp && !viewcube_consumed && !pick_focus_armed_ && !eyedropper_armed_ && !point_overlay_busy && !ctrl_overlay_chord && !suppress_gz_for_loft_dot,
                doc_, sel_, suppress_gz_center);
        }
        if (gz.drag_started) {
            history_.begin_drag(gz.drag_label, doc_, sel_);
        }
        if (gz.drag_updated) {
            sync_document_to_engine("", false, false);
        }
        if (gz.drag_committed) {
            history_.commit_drag(doc_, sel_);
            sync_document_to_engine("", false, false);
            camera_dirty_ = true;
        }
        if (gz.drag_cancelled) {
            sync_document_to_engine("", false, false);
            camera_dirty_ = true;
            last_status_ = "Gizmo drag cancelled";
        }

        const bool giz_busy = viewcube_consumed || gz.hovered || gz.wants_mouse ||
                              surface_array_dragging_ || surface_snap_dragging_ || mouse_sculpt_active_;
        const bool ruler_consumed = draw_ruler_and_bounds_overlay(
            dl, cam_view, last_vp_rect_, hovered_vp && !viewcube_consumed, giz_busy);
        const bool curve_consumed = !is_path_render && draw_curve_overlay_and_handle_input(
            dl, cam_view, last_vp_rect_, hovered_vp && !viewcube_consumed && !ruler_consumed,
            giz_busy || ruler_consumed);
        const bool loft_consumed = !is_path_render && draw_loft_sections_overlay_and_handle_input(
            dl, cam_view, last_vp_rect_, hovered_vp && !viewcube_consumed && !ruler_consumed,
            giz_busy || ruler_consumed || curve_consumed);
        const bool bpoly_consumed = !is_path_render && draw_bpoly_overlay_and_handle_input(
            dl, cam_view, last_vp_rect_, hovered_vp && !viewcube_consumed && !ruler_consumed,
            giz_busy || ruler_consumed || curve_consumed || loft_consumed);
        const bool overlay_consumed = viewcube_consumed || ruler_consumed || curve_consumed || loft_consumed || bpoly_consumed;
        bool modal_click_consumed = false;

        if (!overlay_consumed && hovered_vp && !gz.wants_mouse && !gz.hovered &&
            ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
            (pick_focus_armed_ || eyedropper_armed_)) {
            const ImGuiIO& mio = ImGui::GetIO();
            if (pick_focus_armed_) {
                pick_focus_armed_ = false;
                uint32_t px = 0u, py = 0u;
                const uint32_t rw = (host_.engine().last_rendered_width() > 0u) ? host_.engine().last_rendered_width() : cam_w;
                const uint32_t rh = (host_.engine().last_rendered_height() > 0u) ? host_.engine().last_rendered_height() : cam_h;
                if (viewport_to_engine_pixel(last_vp_rect_, rw, rh, mio.MousePos.x, mio.MousePos.y, px, py)) {
                    const auto pk = host_.engine().pick(px, py);
                    if (pk.ok()) {
                        const float dist = std::hypot(
                            pk.value().point.x - cam_view.eye[0],
                            std::hypot(pk.value().point.y - cam_view.eye[1],
                                       pk.value().point.z - cam_view.eye[2]));
                        render_env_.focus_dist_mm = std::max(5.0f, dist);
                        set_render_env(render_env_);
                        last_status_ = "Focus distance set to " +
                                       std::to_string(static_cast<int>(std::lround(render_env_.focus_dist_mm))) + " mm";
                    } else {
                        last_status_ = "Pick Focus: missed surface";
                    }
                }
            } else if (eyedropper_armed_) {
                const doc::SelectionState dst_sel = sel_;
                const auto* pm_src = pick_at_viewport_pos(mio.MousePos.x, mio.MousePos.y);
                eyedropper_armed_ = false;
                if (pm_src != nullptr) {
                    const auto* src_obj = doc::find_object(doc_, pm_src->object_id);
                    const auto* src_grp = src_obj ? doc::find_group_by_cid(doc_, src_obj->cid) : nullptr;
                    const auto* src_op = src_grp ? doc::find_op_recursive(src_grp->ops, pm_src->op_id) : nullptr;
                    std::array<uint8_t, 3> picked_rgb{200u, 200u, 200u};
                    bool picked_has_rgb = false;
                    uint32_t picked_mtl = src_obj ? src_obj->mid : 0u;
                    if (src_op) {
                        picked_rgb = src_op->rgb;
                        picked_has_rgb = src_op->has_rgb;
                        for (const auto& ef : src_op->extra_fields) {
                            if (ef.key == "mtl") {
                                const int sl = std::atoi(ef.value.c_str());
                                if (sl == 1 && src_obj) picked_mtl = src_obj->mid2;
                                else if (sl >= 2) picked_mtl = static_cast<uint32_t>(sl);
                            }
                        }
                    }
                    sel_ = dst_sel;
                    if (auto* dst_obj = doc::find_object(doc_, dst_sel.object_id)) {
                        auto* dst_grp = doc::find_group_by_cid(doc_, dst_obj->cid);
                        auto* dst_op = dst_grp ? doc::find_op_recursive(dst_grp->ops, dst_sel.op_id) : nullptr;
                        if (dst_sel.shape_mode && dst_op) {
                            if (picked_has_rgb) {
                                dst_op->rgb = picked_rgb;
                                dst_op->has_rgb = true;
                            }
                            dst_op->extra_fields.erase(
                                std::remove_if(dst_op->extra_fields.begin(), dst_op->extra_fields.end(),
                                               [](const doc::ExtraField& ef) { return ef.key == "mtl"; }),
                                dst_op->extra_fields.end());
                            if (picked_mtl != dst_obj->mid) {
                                dst_op->extra_fields.push_back({"mtl", std::to_string(picked_mtl), false});
                            }
                        } else {
                            dst_obj->mid = picked_mtl;
                        }
                        sync_document_to_engine("Eyedropper Copy Material", true, false);
                        last_status_ = "Eyedropper: applied Mat #" + std::to_string(picked_mtl);
                    }
                } else {
                    sel_ = dst_sel;
                    last_status_ = "Eyedropper: missed surface";
                }
            }
            modal_click_consumed = true;
        }

        if (mouse_sculpt_active_ && (modal_click_consumed || !pen_machine_.config().enabled || !hw_pen.empty() || is_path_render)) {
            if (pen_machine_.is_capturing()) {
                const auto fin = pen_machine_.force_end(host_.engine(), doc_, history_, sel_);
                if (fin.committed) sync_document_to_engine("", false, false);
            }
            mouse_sculpt_active_ = false;
        }

        if (!modal_click_consumed && surface_snap_enabled_ && !overlay_consumed && !surface_array_dragging_) {
            const ImGuiIO& mio = ImGui::GetIO();
            surface_press_armed_ = false;
            if (hovered_vp && !gz.wants_mouse && !gz.hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                history_.begin_drag("Surface Snap", doc_, sel_);
                surface_snap_dragging_ = true;
                snap_selected_to_surface_at_viewport_pos(mio.MousePos.x, mio.MousePos.y, false);
            } else if (surface_snap_dragging_) {
                if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                    history_.commit_drag(doc_, sel_);
                    surface_snap_dragging_ = false;
                    camera_dirty_ = true;
                } else if (hovered_vp && (std::abs(mio.MouseDelta.x) > 0.1f || std::abs(mio.MouseDelta.y) > 0.1f)) {
                    snap_selected_to_surface_at_viewport_pos(mio.MousePos.x, mio.MousePos.y, false);
                }
            }
        } else if (!modal_click_consumed && pen_machine_.config().enabled && hw_pen.empty()) {
            surface_press_armed_ = false;
            surface_snap_dragging_ = false;
            const ImGuiIO& mio = ImGui::GetIO();
            if (!mouse_sculpt_active_) {
                if (vp_click_or_hover && !any_popup_open_vp && !gz.wants_mouse && !gz.hovered && !overlay_consumed &&
                    ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                    input::PenPointerEvent ev{input::PenPointerEvent::Kind::Down, 999u,
                                              mio.MousePos.x, mio.MousePos.y, 0.65f,
                                              false, mio.KeyAlt, host_.qpc_now()};
                    process_pen_events(std::span<const input::PenPointerEvent>(&ev, 1u), false);
                    mouse_sculpt_active_ = pen_machine_.is_capturing();
                }
            } else {
                const bool lmb_down = ImGui::IsMouseDown(ImGuiMouseButton_Left);
                if (lmb_down && !ui_blocking_pen) {
                    if (mio.MouseDelta.x != 0.0f || mio.MouseDelta.y != 0.0f) {
                        input::PenPointerEvent ev{input::PenPointerEvent::Kind::Move, 999u,
                                                  mio.MousePos.x, mio.MousePos.y, 0.65f,
                                                  false, mio.KeyAlt, host_.qpc_now()};
                        process_pen_events(std::span<const input::PenPointerEvent>(&ev, 1u), false);
                    }
                } else {
                    input::PenPointerEvent ev{
                        lmb_down ? input::PenPointerEvent::Kind::Cancel : input::PenPointerEvent::Kind::Up,
                        999u, mio.MousePos.x, mio.MousePos.y, 0.65f, false, mio.KeyAlt, host_.qpc_now()};
                    process_pen_events(std::span<const input::PenPointerEvent>(&ev, 1u), false);
                    mouse_sculpt_active_ = false;
                }
            }
        } else if (!modal_click_consumed && !pen_machine_.config().enabled && !overlay_consumed) {
            const ImGuiIO& mio = ImGui::GetIO();
            if (surface_array_dragging_) {
                if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                    history_.commit_drag(doc_, sel_);
                    surface_array_dragging_ = false;
                    camera_dirty_ = true;
                } else if (hovered_vp) {
                    bool wheel_chg = false;
                    if (std::abs(mio.MouseWheel) > 1e-4f) {
                        int step = static_cast<int>(std::lround(mio.MouseWheel));
                        if (step == 0) step = (mio.MouseWheel > 0.0f) ? 1 : -1;
                        surface_array_count_ = static_cast<uint32_t>(std::clamp(
                            int(surface_array_count_) + step, 2, int(doc::kMaxArrayInstancesPerNode)));
                        wheel_chg = true;
                    }
                    if (wheel_chg || std::abs(mio.MouseDelta.x) > 0.1f || std::abs(mio.MouseDelta.y) > 0.1f) {
                        uint32_t px = 0u, py = 0u;
                        const uint32_t ew = host_.engine().output_width();
                        const uint32_t eh = host_.engine().output_height();
                        if (viewport_to_engine_pixel(last_vp_rect_, ew, eh, mio.MousePos.x, mio.MousePos.y, px, py)) {
                            std::vector<sdf_engine::EditID> excluded;
                            const bool fop = sel_.shape_mode && (sel_.op_id != 0u);
                            for (const auto& pm : compiled_doc_.pick_map) {
                                if (pm.object_id != sel_.object_id) continue;
                                if (!fop || pm.op_id == sel_.op_id) excluded.push_back(pm.gpu_edit_id);
                            }
                            const auto hit_res = host_.engine().pick_surface_excluding(px, py, excluded);
                            if (hit_res.ok()) {
                                const auto& pt = hit_res.value().point;
                                const std::array<float, 3> dw{
                                    pt.x - surface_array_origin_[0],
                                    pt.y - surface_array_origin_[1],
                                    pt.z - surface_array_origin_[2],
                                };
                                const std::array<float, 3> dd = doc_.z_up_coords
                                    ? std::array<float, 3>{dw[0], -dw[2], dw[1]}
                                    : dw;
                                const uint32_t n = std::clamp(surface_array_count_, 2u, doc::kMaxArrayInstancesPerNode);
                                const float inv = 1.0f / static_cast<float>(n - 1u);
                                auto setup_arr = [&](doc::ArraySpec& arr, bool& has_arr) {
                                    has_arr = true;
                                    arr.enabled = true;
                                    arr.mode = doc::ArrayMode::Grid3D;
                                    arr.local_space = false;
                                    arr.centered = false;
                                    arr.vector_step = true;
                                    arr.count = {n, 1u, 1u};
                                    arr.spacing_mm = {dd[0] * inv, dd[1] * inv, dd[2] * inv};
                                };
                                if (auto* obj = doc::find_object(doc_, sel_.object_id)) {
                                    if (sel_.shape_mode && sel_.op_id != 0u) {
                                        if (auto* grp = doc::find_group_by_cid(doc_, obj->cid)) {
                                            if (auto* op = doc::find_op_recursive(grp->ops, sel_.op_id)) {
                                                setup_arr(op->array, op->has_array);
                                            }
                                        }
                                    } else {
                                        setup_arr(obj->array, obj->has_array);
                                    }
                                    sync_document_to_engine("", false, false);
                                    last_status_ = "Surface Array N=" + std::to_string(n);
                                }
                            }
                        }
                    }
                }
            } else {
                surface_snap_dragging_ = false;
                if (vp_click_or_hover && !any_popup_open_vp && !gz.wants_mouse && !gz.hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                    const uint32_t pre_click_op = sel_.op_id;
                    const bool had_pt_sel = sel_.shape_mode &&
                        (sel_.curve_point_idx >= 0 || sel_.bpoly_vert_idx >= 0 ||
                         sel_.loft_station_idx >= 0 || sel_.loft_vert_idx >= 0 ||
                         sel_.tube_sub_mode != doc::CurveEditSubMode::Whole);
                    const bool dbl = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
                    const auto* pm = pick_at_viewport_pos(mio.MousePos.x, mio.MousePos.y,
                                                           !dbl && mio.KeyShift, !dbl && mio.KeyCtrl);
                    if (dbl) {
                        vp_point_deselect_armed_ = false;
                        if (pm != nullptr) {
                            set_shape_mode(true);
                            sel_.curve_point_idx = -1;
                            sel_.bpoly_vert_idx = -1;
                            sel_.loft_station_idx = -1;
                            sel_.loft_vert_idx = -1;
                            sel_.tube_sub_mode = doc::CurveEditSubMode::Whole;
                        } else {
                            set_shape_mode(false);
                        }
                    } else if (had_pt_sel && !mio.KeyCtrl && !mio.KeyShift && !mio.KeyAlt &&
                               !ImGui::IsMouseDown(ImGuiMouseButton_Right) && !ImGui::IsMouseDown(ImGuiMouseButton_Middle) &&
                               (pm == nullptr || pm->op_id == pre_click_op)) {
                        vp_point_deselect_armed_ = true;
                        vp_point_deselect_press_pos_ = mio.MousePos;
                    } else {
                        vp_point_deselect_armed_ = false;
                    }
                    if (pm != nullptr) {
                        surface_press_armed_ = true;
                        surface_press_ctrl_ = mio.KeyCtrl;
                        surface_press_shift_ = mio.KeyShift;
                        surface_press_d_ = (!ImGui::IsMouseDown(ImGuiMouseButton_Right) && !freecam_enabled_ &&
                                            ImGui::IsKeyDown(ImGuiKey_D) && !mio.KeyCtrl && !mio.KeyAlt);
                        surface_press_pos_ = mio.MousePos;
                    } else {
                        surface_press_armed_ = false;
                    }
                }
                if (vp_point_deselect_armed_) {
                    if (ImGui::IsMouseDown(ImGuiMouseButton_Right) || ImGui::IsMouseDown(ImGuiMouseButton_Middle) ||
                        gizmo_.is_dragging() || curve_pt_free_dragging_ || curve_pt_snap_dragging_ ||
                        bpoly_vert_dragging_ || bpoly_fillet_dragging_ || loft_vert_dragging_) {
                        vp_point_deselect_armed_ = false;
                    } else if (std::hypot(mio.MousePos.x - vp_point_deselect_press_pos_.x,
                                          mio.MousePos.y - vp_point_deselect_press_pos_.y) >= 4.0f) {
                        vp_point_deselect_armed_ = false;
                    } else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                        vp_point_deselect_armed_ = false;
                        if (sel_.shape_mode && sel_.loft_vert_idx >= 0) {
                            sel_.loft_vert_idx = -1;
                            camera_dirty_ = true;
                            last_status_ = "Station Ring selected";
                        } else if (sel_.shape_mode &&
                                   (sel_.curve_point_idx >= 0 || sel_.bpoly_vert_idx >= 0 ||
                                    sel_.loft_station_idx >= 0 || sel_.tube_sub_mode != doc::CurveEditSubMode::Whole)) {
                            sel_.curve_point_idx = -1;
                            sel_.bpoly_vert_idx = -1;
                            sel_.loft_station_idx = -1;
                            sel_.loft_vert_idx = -1;
                            sel_.tube_sub_mode = doc::CurveEditSubMode::Whole;
                            camera_dirty_ = true;
                            last_status_ = "Whole Op gizmo active";
                        }
                    }
                }
                if (surface_press_armed_) {
                    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) || !hovered_vp) {
                        surface_press_armed_ = false;
                    } else {
                        const float dist_px = std::hypot(mio.MousePos.x - surface_press_pos_.x,
                                                         mio.MousePos.y - surface_press_pos_.y);
                        if (dist_px > 3.5f) {
                            if (surface_press_d_) {
                                if (gizmo_.begin_array_free_drag(cam_view, doc_, sel_, surface_press_pos_)) {
                                    history_.begin_drag("D+Drag Array", doc_, sel_);
                                }
                            } else if (surface_press_ctrl_ && surface_press_shift_) {
                                const GizmoFrame gf = compute_selection_world_frame(doc_, sel_, GizmoSpace::World);
                                if (gf.valid) {
                                    surface_array_origin_ = gf.origin_world;
                                    surface_array_count_ = 4u;
                                    surface_array_dragging_ = true;
                                    history_.begin_drag("Surface Array Drag", doc_, sel_);
                                }
                            } else {
                                const GizmoHandle surf_mode =
                                    surface_press_ctrl_ ? GizmoHandle::SurfaceFreeMove : GizmoHandle::SurfaceMicroRotate;
                                if (gizmo_.begin_surface_drag(surf_mode, cam_view, doc_, sel_, surface_press_pos_)) {
                                    history_.begin_drag(
                                        surf_mode == GizmoHandle::SurfaceFreeMove ? "Surface Free Move" : "Surface Micro Rotate",
                                        doc_, sel_);
                                }
                            }
                            surface_press_armed_ = false;
                        }
                    }
                }
            }
        }

        // Sync GPU Z-Overlay params (zero CPU raymarch on hover: Brush Ring reads diag_buf directly on GPU)
        {
            const ImGuiIO& oio = ImGui::GetIO();
            const auto& pc = pen_machine_.config();
            overlay_cfg_.show_brush_ring = pc.enabled && hovered_vp && !gizmo_.is_dragging();
            overlay_cfg_.pen_sub_mode = !pc.paint_only && (pc.default_subtract || oio.KeyAlt);
            overlay_cfg_.pen_paint_mode = pc.paint_only;
            overlay_cfg_.pen_allow_air = pc.allow_air_sculpt;
            overlay_cfg_.brush_radius_mm = pc.max_radius_mm;
            overlay_cfg_.brush_rgba = {pc.brush_rgb[0], pc.brush_rgb[1], pc.brush_rgb[2], 255u};
            if (pc.enabled && !is_path_render && vp_avail.x > 32.0f && vp_avail.y > 32.0f) {
                const ImU32 pen_bcol = overlay_cfg_.pen_paint_mode
                    ? IM_COL32(46, 184, 138, 210)
                    : (overlay_cfg_.pen_sub_mode ? IM_COL32(235, 92, 64, 210) : IM_COL32(64, 188, 240, 210));
                dl->AddRect(vp_pos, ImVec2(vp_pos.x + vp_avail.x, vp_pos.y + vp_avail.y), pen_bcol, 0.0f, 0, 2.0f);
            }
            if (overlay_cfg_.show_brush_ring) {
                const uint32_t ov_w = (host_.engine().last_rendered_width() > 0u) ? host_.engine().last_rendered_width() : cam_w;
                const uint32_t ov_h = (host_.engine().last_rendered_height() > 0u) ? host_.engine().last_rendered_height() : cam_h;
                uint32_t mpx = 0u, mpy = 0u;
                if (viewport_to_engine_pixel(last_vp_rect_, ov_w, ov_h, oio.MousePos.x, oio.MousePos.y, mpx, mpy)) {
                    overlay_cfg_.mouse_px = static_cast<float>(mpx);
                    overlay_cfg_.mouse_py = static_cast<float>(mpy);
                } else {
                    overlay_cfg_.show_brush_ring = false;
                }
            }
            const GizmoFrame gframe = compute_selection_world_frame(doc_, sel_, gizmo_.space());
            overlay_cfg_.show_gizmo_guides =
                gframe.valid && (debug_view_ != sdf_engine::DebugView::Normals) &&
                (debug_view_ != sdf_engine::DebugView::PathRender);
            if (gframe.valid) {
                overlay_cfg_.gizmo_origin_world = gframe.origin_world;
                overlay_cfg_.gizmo_axis_x = gframe.axes_world[0];
                overlay_cfg_.gizmo_axis_y = gframe.axes_world[1];
                overlay_cfg_.gizmo_axis_z = gframe.axes_world[2];
                const float gdist = std::hypot(
                    gframe.origin_world[0] - cam_view.eye[0],
                    std::hypot(gframe.origin_world[1] - cam_view.eye[1], gframe.origin_world[2] - cam_view.eye[2]));
                overlay_cfg_.gizmo_scale_mm = cam_view.ortho
                    ? std::max(4.0f, 0.24f * cam_view.proj_scale_y)
                    : std::max(4.0f, 0.24f * gdist * cam_view.proj_scale_y);
            }

            // Populate rm_mir active mirror symmetry planes from selected shape/object
            overlay_cfg_.mirror_mask = 0u;
            if (overlay_cfg_.show_mirror_planes && sel_.object_id != 0u &&
                debug_view_ != sdf_engine::DebugView::PathRender) {
                if (const auto* m_obj = doc::find_object(doc_, sel_.object_id)) {
                    const doc::GroupDef* m_grp = doc::find_group_by_cid(doc_, m_obj->cid);
                    const doc::CsgOpNode* m_op = (m_grp && sel_.op_id != 0u)
                        ? doc::find_op_recursive(m_grp->ops, sel_.op_id)
                        : (m_grp && !m_grp->ops.empty() ? &m_grp->ops[0] : nullptr);
                    uint32_t mmask = 0u;
                    doc::SelectionState m_sel = sel_;
                    if (m_op && m_op->has_lm && (m_op->lm_mask & 7u) != 0u && sel_.shape_mode) {
                        mmask = m_op->lm_mask & 7u;
                    } else if (m_op && m_op->has_m_flag && (m_op->m_flag & 7u) != 0u) {
                        mmask = static_cast<uint32_t>(m_op->m_flag) & 7u;
                        m_sel.shape_mode = false;
                        m_sel.op_id = 0u;
                    }
                    if (mmask != 0u) {
                        const GizmoFrame mf = compute_selection_world_frame(doc_, m_sel, GizmoSpace::Local);
                        if (mf.valid) {
                            overlay_cfg_.mirror_mask = mmask;
                            overlay_cfg_.mirror_origin_world = mf.origin_world;
                            overlay_cfg_.mirror_axis_x = mf.axes_world[0];
                            overlay_cfg_.mirror_axis_y = mf.axes_world[1];
                            overlay_cfg_.mirror_axis_z = mf.axes_world[2];
                            overlay_cfg_.mirror_extent_mm = std::clamp(camera_.distance_mm() * 0.28f, 18.0f, 96.0f);
                        }
                    }
                }
            }
            host_.set_overlay_params(overlay_cfg_);
        }
    }

    // Minimalist single-row HUD strip inside Viewport (<= 30px height, strictly above y+64 test margin)
    const auto st = host_.engine().stats();
    const uint32_t used_slots = (st.max_atlas_slots >= st.free_slots) ? (st.max_atlas_slots - st.free_slots) : 0u;
    const unsigned atlas_pct = (st.max_atlas_slots > 0u) ? static_cast<unsigned>(std::lround(100.0 * double(used_slots) / double(st.max_atlas_slots))) : 0u;
    ImGui::SetCursorScreenPos(ImVec2(vp_pos.x + 8.0f, vp_pos.y + 6.0f));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.06f, 0.07f, 0.09f, 0.72f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 5.0f));
    const float hud_w = std::max(120.0f, std::min(vp_avail.x - 104.0f, 620.0f));
    ImGui::BeginChild("##ViewportHud", ImVec2(hud_w, 28.0f), true, ImGuiWindowFlags_NoScrollbar);
    if (debug_view_ == sdf_engine::DebugView::PathRender) {
        ImGui::Text("Render %u/%u SPP%s | %ux%u | GPU %.2f ms | %s | Sync %.2f ms",
                    host_.engine().path_sample_count(),
                    std::clamp(render_env_.target_spp, 1u, 1024u),
                    st.oidn_applied ? " [OIDN]" : "",
                    host_.active_viewport_width(), host_.active_viewport_height(),
                    st.render_gpu_ms,
                    (render_env_.env_mode == 1u ? "HDRI" : (render_env_.env_mode == 2u ? "Studio" : "Sky")),
                    last_sync_ms_);
    } else {
        ImGui::Text("%s | %ux%u | GPU %.2f ms | Sync %.2f ms | %s | Atlas %u%% | Pend %u",
                    debug_view_name(debug_view_),
                    host_.active_viewport_width(), host_.active_viewport_height(),
                    st.render_gpu_ms, last_sync_ms_,
                    sel_.shape_mode ? "SHAPE" : "WORLD",
                    atlas_pct, st.has_pending);
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    // Bottom-left Render-Mode HUD Bar inside Viewport (rm_wire / rm_mir / rm_gd / rm_bo / 3D Ruler)
    if (vp_avail.x >= 380.0f && vp_avail.y >= 260.0f) {
        ImGui::SetCursorScreenPos(ImVec2(vp_pos.x + 8.0f, vp_pos.y + vp_avail.y - 34.0f));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.10f, 0.11f, 0.13f, 0.78f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4.0f, 3.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(3.0f, 2.0f));
        ImGui::BeginChild("##ViewportRenderModes", ImVec2(204.0f, 26.0f), true, ImGuiWindowFlags_NoScrollbar);
        const ImVec4 rm_blue(0.24f, 0.52f, 0.92f, 1.0f);
        const ImVec4 rm_green(0.20f, 0.56f, 0.42f, 1.0f);
        const ImVec4 rm_amber(0.76f, 0.48f, 0.14f, 1.0f);
        auto rm_chip = [&](const char* lbl, bool active, ImVec4 act_col, const char* tip) -> bool {
            if (active) ImGui::PushStyleColor(ImGuiCol_Button, act_col);
            const bool clicked = ImGui::Button(lbl, ImVec2(36.0f, 20.0f));
            if (active) ImGui::PopStyleColor();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
            return clicked;
        };
        if (rm_chip("Wire", overlay_cfg_.show_wireframe, rm_blue, "rm_wire: Surface Wireframe (Z)")) {
            overlay_cfg_.show_wireframe = !overlay_cfg_.show_wireframe;
        }
        ImGui::SameLine();
        if (rm_chip("Mir", overlay_cfg_.show_mirror_planes, rm_green, "rm_mir: Mirror Symmetry Planes")) {
            overlay_cfg_.show_mirror_planes = !overlay_cfg_.show_mirror_planes;
        }
        ImGui::SameLine();
        if (rm_chip("Grd", overlay_cfg_.show_grid, rm_green, "rm_gd: Ground Grid")) {
            overlay_cfg_.show_grid = !overlay_cfg_.show_grid;
        }
        ImGui::SameLine();
        if (rm_chip("Bnd", show_bounds_outline_, rm_amber, "rm_bo: 3D Bounds Outline")) {
            show_bounds_outline_ = !show_bounds_outline_;
        }
        ImGui::SameLine();
        if (rm_chip("Rul", ruler_active_, rm_amber, "3D Distance Ruler (M)")) {
            set_ruler_active(!ruler_active_);
        }
        ImGui::EndChild();
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor();
    }

    // Compact bottom-right Camera Bar inside Viewport (MagicaCSG quick cam icons)
    if (vp_avail.x >= 380.0f && vp_avail.y >= 260.0f) {
        const ImTextureID cam_atlas = host_.icon_atlas_texture_id();
        const float cam_w = 114.0f;
        ImGui::SetCursorScreenPos(ImVec2(vp_pos.x + vp_avail.x - cam_w - 8.0f, vp_pos.y + vp_avail.y - 34.0f));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.10f, 0.10f, 0.10f, 0.78f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4.0f, 3.0f));
        ImGui::BeginChild("##ViewportCamBar", ImVec2(cam_w, 26.0f), true, ImGuiWindowFlags_NoScrollbar);
        const ImVec4 c_act(0.302f, 0.565f, 0.996f, 1.0f);
        if (studio_icon_button(cam_atlas, "##vpPrs", camera_.is_ortho() ? StudioIconId::CamOrtho : StudioIconId::CamPersp,
                               ImVec2(22.0f, 20.0f), 14.0f, camera_.is_ortho() ? "O" : "P", camera_.is_ortho(), c_act)) {
            camera_.toggle_ortho();
            camera_dirty_ = true;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Persp / Ortho (O)");
        ImGui::SameLine(0.0f, 4.0f);
        if (studio_icon_button(cam_atlas, "##vpFre", StudioIconId::CamFree,
                               ImVec2(22.0f, 20.0f), 14.0f, "F", freecam_enabled_, c_act)) {
            freecam_enabled_ = !freecam_enabled_;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Toggle FreeCam WASDQE");
        ImGui::SameLine(0.0f, 4.0f);
        if (studio_icon_button(cam_atlas, "##vpFoc", StudioIconId::CamFocus,
                               ImVec2(22.0f, 20.0f), 14.0f, "+")) {
            camera_.focus_bounds(scene_focus_min_, scene_focus_max_);
            camera_dirty_ = true;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Focus Scene Bounds (F)");
        ImGui::SameLine(0.0f, 4.0f);
        if (studio_icon_button(cam_atlas, "##vpReo", StudioIconId::CamReorient,
                               ImVec2(22.0f, 20.0f), 14.0f, "R")) {
            camera_.set_pose(camera_.target(), 0.68f, 0.42f, camera_.distance_mm());
            camera_dirty_ = true;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Reorient Isometric Camera");
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    }

    draw_sculpt_quick_hud(last_vp_rect_);

    if (ImGui::BeginPopup("##ViewportCtx")) {
        const bool shape_tgt = is_shape_target();
        if (ImGui::MenuItem(shape_tgt ? "Copy Shape (Ctrl+C)" : "Copy Object (Ctrl+C)")) copy_selected();
        if (ImGui::MenuItem(shape_tgt ? "Cut Shape (Ctrl+X)" : "Cut Object (Ctrl+X)")) cut_selected();
        if (ImGui::MenuItem("Paste Unique (Ctrl+V)", nullptr, false, clipboard_.has_payload())) paste_clipboard(false, false);
        if (ImGui::MenuItem("Paste Instance (Ctrl+Shift+V)", nullptr, false, clipboard_.has_payload())) paste_clipboard(true, false);
        if (ImGui::MenuItem("Duplicate (Ctrl+D)")) duplicate_selected();
        ImGui::Separator();
        if (ImGui::MenuItem("Delete (Del)")) delete_selected();
        ImGui::EndPopup();
    }

    ImGui::EndChild();

    // Right splitter
    ImGui::SameLine(0.0f, 0.0f);
    ImGui::InvisibleButton("##RightSplitter", ImVec2(splitter_w, body_h));
    if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    if (ImGui::IsItemActive()) {
        is_splitter_dragging_ = true;
        right_panel_w_ = std::clamp(right_panel_w_ - ImGui::GetIO().MouseDelta.x, 140.0f, max_side);
    }

    ImGui::SameLine(0.0f, 0.0f);
    draw_inspector_panel(body_h);
    draw_profile_editor_window();
    draw_kitbash_library_window();

    // Unsaved changes confirmation modal (UI ##New only; programmatic new_blank_document() remains synchronous)
    if (confirm_new_doc_open_) {
        ImGui::OpenPopup("Discard Unsaved Changes?##ConfirmNewDoc");
        confirm_new_doc_open_ = false;
    }
    if (ImGui::BeginPopupModal("Discard Unsaved Changes?##ConfirmNewDoc", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Document '%s' has unsaved edits.\nDiscard changes and create a new blank scene?",
                    loaded_doc_name_.empty() ? "Untitled" : loaded_doc_name_.c_str());
        ImGui::Separator();
        if (ImGui::Button("Discard & New##ConfNewOk", ImVec2(140.0f, 0.0f))) {
            new_blank_document();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel##ConfNewCancel", ImVec2(100.0f, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (open_path_modal_pending_) {
        ImGui::OpenPopup("Enter File Path##StudioPathModal");
        open_path_modal_pending_ = false;
    }
    if (ImGui::BeginPopupModal("Enter File Path##StudioPathModal", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("%s", path_modal_title_.c_str());
        ImGui::SetNextItemWidth(420.0f);
        if (ImGui::IsWindowAppearing()) {
            ImGui::SetKeyboardFocusHere();
        }
        const bool enter_ok = ImGui::InputText("##StudioPathInput", path_modal_buf_, sizeof(path_modal_buf_),
                                               ImGuiInputTextFlags_EnterReturnsTrue);
        annotate_ui_item("File Path Input", path_modal_title_.c_str(), "text_input", path_modal_buf_);
        if (enter_ok || ImGui::Button("Confirm##PathOk", ImVec2(120.0f, 0.0f))) {
            const StudioPathAction act = pending_path_action_;
            pending_path_action_ = StudioPathAction::None;
            apply_path_modal_action(act, std::filesystem::path(path_modal_buf_));
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel##PathCancel", ImVec2(100.0f, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            pending_path_action_ = StudioPathAction::None;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // Return keyboard focus cleanly to viewport after finishing text edit or hovering viewport (never steals active InputText/Popup)
    {
        ImGuiContext* im_ctx = ImGui::GetCurrentContext();
        const ImGuiIO& im_io = ImGui::GetIO();
        const bool any_popup_open = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
        const bool text_editing_now = im_io.WantTextInput || (im_ctx && im_ctx->WantTextInputNextFrame > 0);
        const bool text_just_finished = prev_want_text_input_ && !text_editing_now;
        prev_want_text_input_ = text_editing_now;

        const bool esc_or_enter = ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
                                  ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false) ||
                                  ImGui::IsKeyPressed(ImGuiKey_Escape, false);
        if (!text_editing_now && !any_popup_open && renaming_obj_id_ == 0u && renaming_op_id_ == 0u && viewport_imgui_win != nullptr) {
            if (text_just_finished || (esc_or_enter && !ImGui::IsAnyItemActive() && im_ctx && im_ctx->NavWindow != viewport_imgui_win)) {
                ImGui::ClearActiveID();
                if (im_ctx) im_ctx->NavId = 0;
                ImGui::FocusWindow(viewport_imgui_win);
                focus_scope_ = FocusScope::Viewport;
            } else if (hovered_vp && !ImGui::IsAnyItemActive() &&
                       (std::abs(im_io.MouseDelta.x) > 0.25f || std::abs(im_io.MouseDelta.y) > 0.25f ||
                        ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))) {
                if (im_ctx && im_ctx->NavWindow != viewport_imgui_win) {
                    im_ctx->NavId = 0;
                    ImGui::FocusWindow(viewport_imgui_win);
                    focus_scope_ = FocusScope::Viewport;
                }
            }
        }
    }

    handle_global_shortcuts(hovered_vp);

    // Bottom 3-zone MODO status bar
    draw_status_bar(status_h);

    ImGui::End();

    host_.end_ui_frame_and_present(capture_cb);
    return true;
}

void StudioApp::draw_sculpt_quick_hud(const StudioViewportRect& vp) {
    if (!pen_machine_.config().enabled || debug_view_ == sdf_engine::DebugView::PathRender) return;
    if (vp.w < 580.0f || vp.h < 260.0f) return;

    auto& pc = pen_machine_.config();
    const float min_x = vp.x + 220.0f;
    const float max_r = vp.x + vp.w - 130.0f;
    const float max_w = max_r - min_x;
    if (max_w < 230.0f) return;

    const float hud_w = std::min(380.0f, max_w);
    const float hud_x = std::clamp(vp.x + 0.5f * (vp.w - hud_w), min_x, max_r - hud_w);
    const float hud_y = vp.y + vp.h - 36.0f;

    ImGui::SetCursorScreenPos(ImVec2(hud_x, hud_y));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.082f, 0.094f, 0.118f, 0.86f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 3.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f, 2.0f));
    ImGui::BeginChild("##SculptQuickHud", ImVec2(hud_w, 28.0f), true, ImGuiWindowFlags_NoScrollbar);

    const ImVec4 c_add(0.227f, 0.494f, 0.941f, 1.0f);
    const ImVec4 c_sub(0.851f, 0.306f, 0.306f, 1.0f);
    const ImVec4 c_pnt(0.180f, 0.722f, 0.541f, 1.0f);
    auto mb = [&](const char* lbl, bool act, ImVec4 col) -> bool {
        if (act) ImGui::PushStyleColor(ImGuiCol_Button, col);
        const bool clk = ImGui::Button(lbl, ImVec2(32.0f, 20.0f));
        if (act) ImGui::PopStyleColor();
        return clk;
    };
    if (mb("Add##sqh", !pc.paint_only && !pc.default_subtract, c_add)) { pc.paint_only = false; pc.default_subtract = false; }
    ImGui::SameLine();
    if (mb("Sub##sqh", !pc.paint_only && pc.default_subtract, c_sub)) { pc.paint_only = false; pc.default_subtract = true; }
    ImGui::SameLine();
    if (mb("Pnt##sqh", pc.paint_only, c_pnt)) { pc.paint_only = true; pc.default_subtract = false; }

    ImGui::SameLine(0.0f, 6.0f);
    ImGui::SetNextItemWidth(64.0f);
    if (ImGui::DragFloat("##sqhR", &pc.max_radius_mm, 0.1f, 0.25f, 24.0f, "R %.1f")) {
        pc.min_radius_mm = std::min(pc.min_radius_mm, pc.max_radius_mm);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Max Brush Radius ([ / ])");

    ImGui::SameLine();
    ImGui::SetNextItemWidth(58.0f);
    if (pc.paint_only) {
        ImGui::DragFloat("##sqhOp", &pc.paint_opacity, 0.02f, 0.05f, 1.0f, "Op %.2f");
    } else {
        ImGui::DragFloat("##sqhK", &pc.blend_k_mm, 0.1f, 0.0f, 8.0f, "k %.1f");
    }

    if (hud_w >= 305.0f) {
        ImGui::SameLine();
        float bcol[3]{pc.brush_rgb[0] / 255.0f, pc.brush_rgb[1] / 255.0f, pc.brush_rgb[2] / 255.0f};
        if (ImGui::ColorEdit3("##sqhRgb", bcol, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel)) {
            pc.brush_rgb = {
                static_cast<uint8_t>(std::clamp(std::lround(bcol[0] * 255.0f), 0L, 255L)),
                static_cast<uint8_t>(std::clamp(std::lround(bcol[1] * 255.0f), 0L, 255L)),
                static_cast<uint8_t>(std::clamp(std::lround(bcol[2] * 255.0f), 0L, 255L)),
            };
        }
        ImGui::SameLine();
        if (!pc.paint_only) {
            if (pc.lock_hit_plane) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.851f, 0.498f, 0.141f, 1.0f));
            if (ImGui::Button("Lck##sqh", ImVec2(32.0f, 20.0f))) pc.lock_hit_plane = !pc.lock_hit_plane;
            if (pc.lock_hit_plane) ImGui::PopStyleColor();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Lock Stroke Plane");
            if (hud_w >= 372.0f) {
                ImGui::SameLine();
                if (pc.allow_air_sculpt) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.851f, 0.498f, 0.141f, 1.0f));
                if (ImGui::Button("Air##sqh", ImVec2(32.0f, 20.0f))) pc.allow_air_sculpt = !pc.allow_air_sculpt;
                if (pc.allow_air_sculpt) ImGui::PopStyleColor();
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Allow Air Sculpt (draw in empty space)");
            }
        }
    }

    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

void StudioApp::draw_status_bar(float status_h) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.071f, 0.078f, 0.098f, 1.0f));
    ImGui::BeginChild("##StatusBar", ImVec2(0.0f, status_h), false, ImGuiWindowFlags_NoScrollbar);
    const ImGuiIO& io = ImGui::GetIO();
    const float bar_w = std::max(320.0f, ImGui::GetWindowWidth());
    ImGui::SetCursorPos(ImVec2(8.0f, 4.0f));

    if (is_exporting_obj()) {
        const float pct = 100.0f * export_state_->fraction.load(std::memory_order_relaxed);
        const uint64_t tris = export_state_->triangles.load(std::memory_order_relaxed);
        std::string stg;
        {
            std::lock_guard<std::mutex> lk(export_state_->msg_mutex);
            stg = export_state_->stage;
        }
        ImGui::Text("Export OBJ | %.0f%% [%s] %llu tris | UI %.0f FPS",
                    pct, stg.c_str(), static_cast<unsigned long long>(tris), io.Framerate);
        ImGui::SameLine();
        if (ImGui::SmallButton("Cancel")) cancel_export_obj();
        ImGui::EndChild();
        ImGui::PopStyleColor();
        return;
    }

    // Zone 1: Active mode pill (never overwritten by last_status_)
    const char* tool_str = (gizmo_.tool() == GizmoTool::Composite) ? "All(Q)"
                         : (gizmo_.tool() == GizmoTool::Translate ? "Move(W)"
                         : (gizmo_.tool() == GizmoTool::Rotate ? "Rot(E)" : "Scale(R)"));
    const char* sp_str = (gizmo_.space() == GizmoSpace::World) ? "Wld"
                       : (gizmo_.space() == GizmoSpace::Local ? "Loc" : "Scr");

    if (pen_machine_.config().enabled) {
        const auto& pc = pen_machine_.config();
        const char* pmode = pc.paint_only ? "Paint" : (pc.default_subtract ? "Sub" : "Add");
        ImGui::TextColored(ImVec4(0.32f, 0.85f, 0.65f, 1.0f), "[Sculpt:%s R%.1f]", pmode, pc.max_radius_mm);
    } else if (debug_view_ == sdf_engine::DebugView::PathRender) {
        ImGui::TextColored(ImVec4(0.45f, 0.78f, 1.0f, 1.0f), "[Render %u/%u SPP]",
                           host_.engine().path_sample_count(), std::clamp(render_env_.target_spp, 1u, 1024u));
    } else {
        ImGui::TextColored(sel_.shape_mode ? ImVec4(0.95f, 0.65f, 0.28f, 1.0f) : ImVec4(0.45f, 0.75f, 0.98f, 1.0f),
                           "[%s %s %s]", tool_str, sp_str, sel_.shape_mode ? "SHAPE" : "WORLD");
    }

    // Zone 2: Persistent MODO dynamic modifier keybind strip
    const char* hints = "LMB:Pick+Rot | Ctrl+Drag:Move | Alt+Drag:Snap | Shift:Fine | RMB:Orbit/Fly";
    doc::ObjectNode* sobj = doc::find_object(doc_, sel_.object_id);
    doc::GroupDef* sgrp = sobj ? doc::find_group_by_cid(doc_, sobj->cid) : nullptr;
    doc::CsgOpNode* sop = (sgrp && sel_.shape_mode) ? doc::find_op_recursive(sgrp->ops, sel_.op_id) : nullptr;
    if (pick_focus_armed_) {
        hints = "LMB:Click surface to pick DOF focus  |  Esc/Switch view to cancel";
    } else if (eyedropper_armed_) {
        hints = "LMB:Click surface to copy Material & Color onto selection";
    } else if (ruler_active_) {
        hints = "LMB:Place P0->P1 3D Ruler point  |  M / Esc:Exit Ruler";
    } else if (pen_machine_.config().enabled) {
        hints = "LMB/Pen:Stroke | Alt:Invert Sub/Add | [ ]:Brush R | B:Exit Pen | RMB:Orbit";
    } else if (freecam_enabled_) {
        hints = "WASD+Q/E:FreeCam Fly | Shift:Fast | RMB:Look";
    } else if (sop && doc::is_curve_op_type(sop->type)) {
        hints = "Drag Pt:Move | Ctrl+LMB:Insert Pt | Del:Remove | Tab:World | RMB:Orbit";
    }
    if (bar_w >= 860.0f) {
        ImGui::SameLine(0.0f, 12.0f);
        ImGui::TextColored(ImVec4(0.60f, 0.64f, 0.72f, 1.0f), "%s", hints);
    }

    // Zone 3: Right-aligned status + telemetry
    char rbuf[160];
    std::snprintf(rbuf, sizeof(rbuf), "%s%sEdits %zu | %.0f FPS",
                  last_status_.empty() ? "" : last_status_.c_str(),
                  last_status_.empty() ? "" : " | ",
                  host_.engine().edit_count(),
                  io.Framerate);
    const float rw = ImGui::CalcTextSize(rbuf).x;
    const float rx = std::max(ImGui::GetCursorPosX() + 10.0f, bar_w - rw - 10.0f);
    ImGui::SameLine();
    if (rx > ImGui::GetCursorPosX()) ImGui::SetCursorPosX(rx);
    ImGui::TextColored(ImVec4(0.75f, 0.80f, 0.88f, 1.0f), "%s", rbuf);

    ImGui::EndChild();
    ImGui::PopStyleColor();
}

bool StudioApp::insert_kitbash_asset(size_t asset_idx,
                                     bool as_new_object,
                                     float scale_val,
                                     bool scale_is_target_mm,
                                     bool has_surface_hit,
                                     std::array<float, 3> world_pos_yup,
                                     std::array<float, 3> world_normal_yup) {
    kitbash::KitbashInsertParams kp{};
    kp.as_new_object = as_new_object || (sel_.object_id == 0u);
    kp.scale_is_target_mm = scale_is_target_mm;
    kp.scale_value = std::max(0.01f, scale_val);
    kp.bake_scale = true;
    kp.has_surface_hit = has_surface_hit;
    kp.world_pos_yup = world_pos_yup;
    kp.world_normal_yup = world_normal_yup;
    kp.target_object_id = sel_.object_id;
    kp.after_op_id = sel_.op_id;

    uint32_t active_obj_res = 56u;
    if (const auto* act_o = doc::find_object(doc_, sel_.object_id)) {
        active_obj_res = act_o->res;
    }

    uint32_t new_oid = 0u, new_opid = 0u;
    std::string err;
    if (!kitbash_.insert_asset(asset_idx, doc_, kp, &new_oid, &new_opid, &err)) {
        last_status_ = err.empty() ? "Kitbash insert failed" : err;
        return false;
    }
    if (kp.as_new_object && kitbash_match_active_res_) {
        if (auto* new_o = doc::find_object(doc_, new_oid)) {
            new_o->res = active_obj_res;
        }
    }
    sel_.object_id = new_oid;
    sel_.selected_object_ids = {new_oid};
    obj_sel_anchor_id_ = new_oid;
    sel_.op_id = new_opid;
    sel_.selected_op_ids = {new_opid};
    op_sel_anchor_id_ = new_opid;
    sel_.shape_mode = !kp.as_new_object;
    sel_.mirror_x_side = false;
    sel_.mirror_copy_mask = 0u;
    if (!sync_document_to_engine("Insert Kitbash Asset", true, false)) {
        return false;
    }
    if (asset_idx < kitbash_.assets().size()) {
        last_status_ = "Inserted kitbash: " + kitbash_.assets()[asset_idx].meta.name;
    }
    return true;
}

bool StudioApp::place_kitbash_asset_at_surface_pixel(size_t asset_idx, uint32_t px, uint32_t py) {
    std::array<float, 3> hp{0.0f, 0.0f, 0.0f};
    std::array<float, 3> hn{0.0f, 1.0f, 0.0f};
    bool hit_surf = false;
    const auto hit_res = host_.engine().pick_surface_fast(px, py);
    if (hit_res.ok()) {
        const auto& h = hit_res.value();
        hp = {h.point.x, h.point.y, h.point.z};
        const float nl = std::hypot(h.normal.x, std::hypot(h.normal.y, h.normal.z));
        if (nl > 1e-5f) hn = {h.normal.x / nl, h.normal.y / nl, h.normal.z / nl};
        hit_surf = true;
    } else {
        hp = camera_.target();
    }
    return insert_kitbash_asset(asset_idx, kitbash_as_new_object_, kitbash_insert_scale_,
                                kitbash_scale_target_mm_, hit_surf, hp, hn);
}

bool StudioApp::place_kitbash_asset_at_viewport_pos(size_t asset_idx, float mouse_x, float mouse_y) {
    uint32_t px = 0u, py = 0u;
    const uint32_t ew = host_.engine().output_width();
    const uint32_t eh = host_.engine().output_height();
    if (!viewport_to_engine_pixel(last_vp_rect_, ew, eh, mouse_x, mouse_y, px, py)) {
        return false;
    }
    return place_kitbash_asset_at_surface_pixel(asset_idx, px, py);
}

bool StudioApp::save_selection_to_kitbash(const doc::KitbashMeta& meta,
                                           bool single_op_mode,
                                           std::string* out_id) {
    std::string err;
    std::string sid;
    if (!kitbash_.save_selection_as_asset(doc_, sel_, single_op_mode, meta, &sid, &err)) {
        last_status_ = err.empty() ? "Save Kitbash failed" : err;
        return false;
    }
    kitbash_selected_idx_ = kitbash_.find_index_by_id(sid);
    last_status_ = "Saved to Kitbash: " + meta.name;
    if (out_id) *out_id = sid;
    return true;
}

void StudioApp::draw_kitbash_library_window() {
    if (!kitbash_open_) return;
    kitbash_.tick_thumbnails(host_, 2u);

    const float kb_def_w = (last_vp_rect_.w >= 540.0f) ? std::min(760.0f, last_vp_rect_.w - 18.0f) : 720.0f;
    clamp_next_floating_window(top_chrome_h_, 26.0f, kb_def_w, 540.0f);
    if (!ImGui::Begin("Kitbash Asset Library (Ctrl+K)##KitbashLibWindow", &kitbash_open_)) {
        ImGui::End();
        return;
    }
    keep_current_floating_window_in_bounds(top_chrome_h_, 26.0f);

    const auto& assets = kitbash_.assets();

    // Left Category Tree Column
    ImGui::BeginChild("##KbTreePane", ImVec2(210.0f, 0.0f), true);
    {
        char sbuf[128]{};
        std::snprintf(sbuf, sizeof(sbuf), "%s", kitbash_search_.c_str());
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::InputTextWithHint("##KbSearch", "Search / tags...", sbuf, sizeof(sbuf))) {
            kitbash_search_ = sbuf;
        }
        ImGui::Spacing();
        const bool all_sel = kitbash_selected_cat_.empty();
        if (all_sel) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.24f, 0.50f, 0.85f, 1.0f));
        char all_lbl[48]{};
        std::snprintf(all_lbl, sizeof(all_lbl), "All Assets (%zu)##KbAll", assets.size());
        if (ImGui::Button(all_lbl, ImVec2(-1.0f, 24.0f))) {
            kitbash_selected_cat_.clear();
        }
        if (all_sel) ImGui::PopStyleColor();
        ImGui::Separator();

        auto draw_node = [&](const auto& self_fn, const kitbash::KitbashFolderNode& fn) -> void {
            for (const auto& sub : fn.subfolders) {
                ImGui::PushID(sub.full_path.c_str());
                ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_DefaultOpen;
                if (sub.subfolders.empty()) flags |= ImGuiTreeNodeFlags_Leaf;
                if (kitbash_selected_cat_ == sub.full_path) flags |= ImGuiTreeNodeFlags_Selected;
                const bool opened = ImGui::TreeNodeEx(sub.name.c_str(), flags);
                if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) {
                    kitbash_selected_cat_ = sub.full_path;
                }
                if (opened) {
                    self_fn(self_fn, sub);
                    ImGui::TreePop();
                }
                ImGui::PopID();
            }
        };
        draw_node(draw_node, kitbash_.root_folder());
    }
    ImGui::EndChild();

    ImGui::SameLine();

    // Right Content & Grid Pane
    ImGui::BeginChild("##KbRightPane", ImVec2(0.0f, 0.0f), false);
    {
        // Insert & Save Controls Header
        ImGui::AlignTextToFramePadding();
        if (ImGui::RadioButton("New Object##KbNew", kitbash_as_new_object_)) kitbash_as_new_object_ = true;
        ImGui::SameLine();
        if (ImGui::RadioButton("Merge Active##KbMrg", !kitbash_as_new_object_)) kitbash_as_new_object_ = false;
        ImGui::SameLine(0.0f, 12.0f);
        int sm = kitbash_scale_target_mm_ ? 1 : 0;
        ImGui::SetNextItemWidth(96.0f);
        if (ImGui::Combo("##KbSclMode", &sm, "Factor (x)\0Target mm\0")) {
            kitbash_scale_target_mm_ = (sm != 0);
            kitbash_insert_scale_ = kitbash_scale_target_mm_ ? 24.0f : 1.0f;
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(70.0f);
        ImGui::DragFloat("##KbSclVal", &kitbash_insert_scale_,
                         kitbash_scale_target_mm_ ? 0.5f : 0.05f,
                         kitbash_scale_target_mm_ ? 1.0f : 0.05f,
                         kitbash_scale_target_mm_ ? 800.0f : 50.0f,
                         kitbash_scale_target_mm_ ? "%.1f mm" : "%.2fx");
        ImGui::SameLine(0.0f, 8.0f);
        ImGui::Checkbox("Match Res##KbMatchRes", &kitbash_match_active_res_);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Match active object grid resolution when inserting as New Object");
        ImGui::SameLine(0.0f, 8.0f);
        if (ImGui::Button("+ Save Selected...##KbSaveOpen")) {
            kitbash_save_popup_open_ = !kitbash_save_popup_open_;
            if (const auto* o = doc::find_object(doc_, sel_.object_id)) {
                std::snprintf(kitbash_save_name_, sizeof(kitbash_save_name_), "%s", o->name.c_str());
            }
        }

        if (kitbash_save_popup_open_) {
            ImGui::BeginChild("##KbSaveDlg", ImVec2(0.0f, 124.0f), true);
            ImGui::InputText("Name##KbSvNm", kitbash_save_name_, sizeof(kitbash_save_name_));
            ImGui::SameLine();
            ImGui::Checkbox("Shape Op Only##KbSvOp", &kitbash_save_single_op_);
            ImGui::InputText("Category##KbSvCat", kitbash_save_cat_, sizeof(kitbash_save_cat_));
            ImGui::InputText("Tags##KbSvTag", kitbash_save_tags_, sizeof(kitbash_save_tags_));
            ImGui::SetNextItemWidth(115.0f);
            ImGui::Combo("Scale##KbSvPol", &kitbash_save_policy_, "Free Axis\0Uniform Only\0");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(115.0f);
            ImGui::Combo("Pivot##KbSvPiv", &kitbash_save_pivot_, "Base Center\0Bounds Center\0");
            ImGui::SameLine();
            if (ImGui::Button("Save Asset##KbSvDo")) {
                doc::KitbashMeta m{};
                m.name = kitbash_save_name_;
                m.category_path = kitbash_save_cat_;
                m.scale_policy = (kitbash_save_policy_ == 1) ? doc::KitbashScalePolicy::UniformOnly : doc::KitbashScalePolicy::Free;
                m.pivot_kind = (kitbash_save_pivot_ == 1) ? doc::KitbashPivotKind::BoundsCenter : doc::KitbashPivotKind::BaseCenter;
                std::istringstream iss(kitbash_save_tags_);
                std::string tok;
                while (std::getline(iss, tok, ',')) {
                    while (!tok.empty() && tok.front() == ' ') tok.erase(tok.begin());
                    while (!tok.empty() && tok.back() == ' ') tok.pop_back();
                    if (!tok.empty()) m.tags.push_back(tok);
                }
                if (save_selection_to_kitbash(m, kitbash_save_single_op_ && sel_.shape_mode && sel_.op_id != 0u)) {
                    kitbash_save_popup_open_ = false;
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel##KbSvCn")) kitbash_save_popup_open_ = false;
            ImGui::EndChild();
        }

        ImGui::Separator();

        // Filter assets by selected category prefix and search text
        auto to_low = [](std::string_view sv) {
            std::string r;
            r.reserve(sv.size());
            for (unsigned char c : sv) r.push_back(static_cast<char>(std::tolower(c)));
            return r;
        };
        const std::string qlow = to_low(kitbash_search_);
        std::vector<size_t> visible;
        visible.reserve(assets.size());
        for (size_t i = 0; i < assets.size(); ++i) {
            const auto& m = assets[i].meta;
            if (!kitbash_selected_cat_.empty()) {
                if (m.category_path.rfind(kitbash_selected_cat_, 0) != 0) continue;
            }
            if (!qlow.empty()) {
                bool match = to_low(m.name).find(qlow) != std::string::npos ||
                             to_low(m.category_path).find(qlow) != std::string::npos ||
                             to_low(m.description).find(qlow) != std::string::npos;
                if (!match) {
                    for (const auto& t : m.tags) {
                        if (to_low(t).find(qlow) != std::string::npos) { match = true; break; }
                    }
                }
                if (!match) continue;
            }
            visible.push_back(i);
        }

        // Scrollable Thumbnail Card Grid
        const float grid_h = std::max(140.0f, ImGui::GetContentRegionAvail().y - 36.0f);
        ImGui::BeginChild("##KbGridPane", ImVec2(0.0f, grid_h), true);
        {
            const float card_w = 112.0f;
            const float card_h = 142.0f;
            const float pad_x = 8.0f;
            const float avail_w = std::max(card_w, ImGui::GetContentRegionAvail().x);
            const int cols = std::max(1, static_cast<int>((avail_w + pad_x) / (card_w + pad_x)));

            for (size_t vi = 0; vi < visible.size(); ++vi) {
                const size_t idx = visible[vi];
                const auto& a = assets[idx];
                if (vi > 0 && (static_cast<int>(vi) % cols) != 0) {
                    ImGui::SameLine(0.0f, pad_x);
                }
                ImGui::PushID(static_cast<int>(idx));
                const bool is_sel = (kitbash_selected_idx_ == static_cast<int>(idx));
                if (is_sel) ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.18f, 0.30f, 0.46f, 1.0f));
                else ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.13f, 0.14f, 0.17f, 1.0f));

                ImGui::BeginChild("##KbCard", ImVec2(card_w, card_h), true, ImGuiWindowFlags_NoScrollbar);
                const ImVec2 cp0 = ImGui::GetCursorScreenPos();
                if (a.thumb_ready && a.thumb_tex != 0) {
                    ImGui::Image(ImTextureRef(static_cast<ImTextureID>(a.thumb_tex)), ImVec2(96.0f, 96.0f),
                                 ImVec2(a.thumb_uv[0], a.thumb_uv[1]),
                                 ImVec2(a.thumb_uv[2], a.thumb_uv[3]));
                } else {
                    ImGui::Button("Rendering...", ImVec2(96.0f, 96.0f));
                }
                ImGui::SetCursorScreenPos(cp0);
                if (ImGui::InvisibleButton("##KbHit", ImVec2(card_w - 14.0f, card_h - 14.0f))) {
                    kitbash_selected_idx_ = static_cast<int>(idx);
                }
                annotate_ui_item(a.meta.name.c_str(), a.meta.category_path.c_str(),
                                 is_sel ? "kitbash_card_selected" : "kitbash_card",
                                 a.meta.is_builtin ? "builtin" : "user", a.meta.id.c_str());
                if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) {
                    const uint32_t cx = host_.engine().output_width() / 2u;
                    const uint32_t cy = host_.engine().output_height() / 2u;
                    place_kitbash_asset_at_surface_pixel(idx, cx, cy);
                }
                if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
                    KitbashDropPayload kp{static_cast<int>(idx)};
                    ImGui::SetDragDropPayload("STUDIO_KITBASH_ASSET", &kp, sizeof(kp));
                    if (a.thumb_ready && a.thumb_tex != 0) {
                        ImGui::Image(ImTextureRef(static_cast<ImTextureID>(a.thumb_tex)), ImVec2(52.0f, 52.0f),
                                     ImVec2(a.thumb_uv[0], a.thumb_uv[1]),
                                     ImVec2(a.thumb_uv[2], a.thumb_uv[3]));
                        ImGui::SameLine();
                    }
                    ImGui::Text("%s\nDrop onto 3D surface", a.meta.name.c_str());
                    ImGui::EndDragDropSource();
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s\n[%s]\n%s\nScale: %s | Double-click or Drag to Viewport",
                                      a.meta.name.c_str(), a.meta.category_path.c_str(),
                                      a.meta.description.c_str(),
                                      a.meta.scale_policy == doc::KitbashScalePolicy::UniformOnly ? "UniformOnly" : "Free");
                }
                ImGui::SetCursorScreenPos(ImVec2(cp0.x, cp0.y + 98.0f));
                ImGui::TextWrapped("%s%s", a.meta.is_builtin ? "" : "[U] ", a.meta.name.c_str());
                ImGui::EndChild();
                ImGui::PopStyleColor();
                ImGui::PopID();
            }
        }
        ImGui::EndChild();

        // Bottom Action Footer
        const bool has_sel = (kitbash_selected_idx_ >= 0 && kitbash_selected_idx_ < static_cast<int>(assets.size()));
        ImGui::BeginDisabled(!has_sel);
        if (ImGui::Button("Place on Surface##KbPlaceSurf") && has_sel) {
            const uint32_t cx = host_.engine().output_width() / 2u;
            const uint32_t cy = host_.engine().output_height() / 2u;
            place_kitbash_asset_at_surface_pixel(static_cast<size_t>(kitbash_selected_idx_), cx, cy);
        }
        ImGui::SameLine();
        if (ImGui::Button("Insert at Origin##KbInsOrig") && has_sel) {
            insert_kitbash_asset(static_cast<size_t>(kitbash_selected_idx_), kitbash_as_new_object_,
                                 kitbash_insert_scale_, kitbash_scale_target_mm_, false);
        }
        if (has_sel && !assets[static_cast<size_t>(kitbash_selected_idx_)].meta.is_builtin) {
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.65f, 0.20f, 0.20f, 1.0f));
            if (ImGui::Button("Delete User Asset##KbDelUsr")) {
                std::string derr;
                if (kitbash_.delete_user_asset(assets[static_cast<size_t>(kitbash_selected_idx_)].meta.id, &derr)) {
                    kitbash_selected_idx_ = -1;
                    last_status_ = "Deleted user kitbash asset";
                } else {
                    last_status_ = derr;
                }
            }
            ImGui::PopStyleColor();
        }
        ImGui::EndDisabled();
        if (has_sel) {
            ImGui::SameLine();
            ImGui::TextDisabled("| %s", assets[static_cast<size_t>(kitbash_selected_idx_)].meta.category_path.c_str());
        }
    }
    ImGui::EndChild();

    ImGui::End();
}

} // namespace sdf_studio
