#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#pragma comment(lib, "ws2_32.lib")

#include "studio_app.h"
#include "studio_host.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_test_hooks.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

// ---------------------------------------------------------------------------
// Minimal zero-dependency JSON parser/emitter
// ---------------------------------------------------------------------------
struct JsonVal {
    enum Type { Null, Bool, Num, Str, Arr, Obj } type = Null;
    bool b = false;
    double n = 0.0;
    std::string s;
    std::vector<JsonVal> a;
    std::map<std::string, JsonVal> o;

    const JsonVal* get(const std::string& k) const {
        if (type != Obj) return nullptr;
        auto it = o.find(k);
        return (it == o.end()) ? nullptr : &it->second;
    }
    std::string str(const std::string& k, const std::string& def = {}) const {
        const auto* v = get(k);
        return (v && v->type == Str) ? v->s : def;
    }
    double num(const std::string& k, double def = 0.0) const {
        const auto* v = get(k);
        return (v && v->type == Num) ? v->n : def;
    }
    int integer(const std::string& k, int def = 0) const {
        return static_cast<int>(std::llround(num(k, double(def))));
    }
    bool flag(const std::string& k, bool def = false) const {
        const auto* v = get(k);
        return (v && v->type == Bool) ? v->b : def;
    }
};

struct JsonParser {
    const std::string& src;
    size_t i = 0;

    void skip_ws() {
        while (i < src.size() && std::isspace(static_cast<unsigned char>(src[i]))) ++i;
    }
    bool parse(JsonVal& out, std::string& err) {
        skip_ws();
        if (i >= src.size()) { err = "Empty JSON"; return false; }
        const char c = src[i];
        if (c == '{') return parse_obj(out, err);
        if (c == '[') return parse_arr(out, err);
        if (c == '"') { out = JsonVal{JsonVal::Str}; return parse_str(out.s, err); }
        if (c == 't' && src.compare(i, 4, "true") == 0) { i += 4; out = JsonVal{JsonVal::Bool, true}; return true; }
        if (c == 'f' && src.compare(i, 5, "false") == 0) { i += 5; out = JsonVal{JsonVal::Bool, false}; return true; }
        if (c == 'n' && src.compare(i, 4, "null") == 0) { i += 4; out = JsonVal{JsonVal::Null}; return true; }
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
            char* endp = nullptr;
            double v = std::strtod(src.c_str() + i, &endp);
            if (endp == src.c_str() + i) { err = "Bad number"; return false; }
            i = static_cast<size_t>(endp - src.c_str());
            out = JsonVal{JsonVal::Num, false, v};
            return true;
        }
        err = std::string("Unexpected char: ") + c;
        return false;
    }
    bool parse_str(std::string& out, std::string& err) {
        if (src[i] != '"') { err = "Expected string"; return false; }
        ++i;
        out.clear();
        while (i < src.size()) {
            const char c = src[i++];
            if (c == '"') return true;
            if (c == '\\') {
                if (i >= src.size()) { err = "Bad escape"; return false; }
                const char e = src[i++];
                switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    if (i + 4 > src.size()) { err = "Short \\u"; return false; }
                    unsigned cp = static_cast<unsigned>(std::strtoul(src.substr(i, 4).c_str(), nullptr, 16));
                    i += 4;
                    if (cp < 0x80) out.push_back(static_cast<char>(cp));
                    else if (cp < 0x800) {
                        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    } else {
                        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    }
                    break;
                }
                default: out.push_back(e); break;
                }
            } else {
                out.push_back(c);
            }
        }
        err = "Unterminated string";
        return false;
    }
    bool parse_arr(JsonVal& out, std::string& err) {
        ++i;
        out = JsonVal{JsonVal::Arr};
        skip_ws();
        if (i < src.size() && src[i] == ']') { ++i; return true; }
        while (true) {
            JsonVal elem;
            if (!parse(elem, err)) return false;
            out.a.push_back(std::move(elem));
            skip_ws();
            if (i < src.size() && src[i] == ',') { ++i; continue; }
            if (i < src.size() && src[i] == ']') { ++i; return true; }
            err = "Expected ',' or ']'";
            return false;
        }
    }
    bool parse_obj(JsonVal& out, std::string& err) {
        ++i;
        out = JsonVal{JsonVal::Obj};
        skip_ws();
        if (i < src.size() && src[i] == '}') { ++i; return true; }
        while (true) {
            skip_ws();
            std::string k;
            if (!parse_str(k, err)) return false;
            skip_ws();
            if (i >= src.size() || src[i] != ':') { err = "Expected ':'"; return false; }
            ++i;
            JsonVal v;
            if (!parse(v, err)) return false;
            out.o.emplace(std::move(k), std::move(v));
            skip_ws();
            if (i < src.size() && src[i] == ',') { ++i; continue; }
            if (i < src.size() && src[i] == '}') { ++i; return true; }
            err = "Expected ',' or '}'";
            return false;
        }
    }
};

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c == '\b') out += "\\b";
        else if (c == '\f') out += "\\f";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\u%04x", c);
            out += buf;
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// Live ImGui Widget Capture (via ImGui TestEngine callbacks)
// ---------------------------------------------------------------------------
struct CapturedWidget {
    ImGuiID id = 0;
    std::string window;
    std::string label;
    std::string display_label;
    std::string hint;
    std::string role;
    std::string value;
    std::string asset_id;
    uint32_t object_id = 0u;
    uint32_t op_id = 0u;
    float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
    float vx0 = 0.0f, vy0 = 0.0f, vx1 = 0.0f, vy1 = 0.0f;
    bool visible = false;
    bool disabled = false;
    ImGuiItemStatusFlags status_flags = 0;
};

struct WidgetCaptureState {
    std::vector<CapturedWidget> items;
    std::unordered_map<ImGuiID, size_t> id_to_idx;

    void reset() {
        items.clear();
        id_to_idx.clear();
    }
};

WidgetCaptureState g_cap;

void on_imgui_item_add(ImGuiContext* ctx, ImGuiID id, const ImRect& bb, const ImGuiLastItemData* item_data, void* /*ud*/) {
    if (!ctx) return;
    ImGuiWindow* w = ctx->CurrentWindow;
    if (!w || w->SkipItems) return;
    const ImRect& clip = w->ClipRect;
    const float vx0 = std::max(bb.Min.x, clip.Min.x);
    const float vy0 = std::max(bb.Min.y, clip.Min.y);
    const float vx1 = std::min(bb.Max.x, clip.Max.x);
    const float vy1 = std::min(bb.Max.y, clip.Max.y);
    const bool vis = (vx1 - vx0 >= 2.0f) && (vy1 - vy0 >= 2.0f);
    const bool dis = (item_data != nullptr && ((item_data->ItemFlags & ImGuiItemFlags_Disabled) != 0)) ||
                     ((ctx->CurrentItemFlags & ImGuiItemFlags_Disabled) != 0);

    CapturedWidget cw;
    cw.id = id;
    cw.window = w->Name ? w->Name : "";
    cw.x0 = bb.Min.x;
    cw.y0 = bb.Min.y;
    cw.x1 = bb.Max.x;
    cw.y1 = bb.Max.y;
    cw.vx0 = vx0;
    cw.vy0 = vy0;
    cw.vx1 = vx1;
    cw.vy1 = vy1;
    cw.visible = vis;
    cw.disabled = dis;
    if (auto it = g_cap.id_to_idx.find(id); it != g_cap.id_to_idx.end()) {
        auto& prev = g_cap.items[it->second];
        prev.window = std::move(cw.window);
        prev.x0 = cw.x0; prev.y0 = cw.y0; prev.x1 = cw.x1; prev.y1 = cw.y1;
        prev.vx0 = cw.vx0; prev.vy0 = cw.vy0; prev.vx1 = cw.vx1; prev.vy1 = cw.vy1;
        prev.visible = cw.visible;
        prev.disabled = cw.disabled;
    } else {
        g_cap.id_to_idx[id] = g_cap.items.size();
        g_cap.items.push_back(std::move(cw));
    }
}

void on_imgui_item_info(ImGuiContext* ctx, ImGuiID id, const char* label, ImGuiItemStatusFlags flags, void* /*ud*/) {
    auto it = g_cap.id_to_idx.find(id);
    if (it != g_cap.id_to_idx.end()) {
        auto& item = g_cap.items[it->second];
        if (label) item.label = label;
        item.status_flags = flags;
    } else if (ctx && ctx->CurrentWindow && !ctx->CurrentWindow->SkipItems) {
        // Fallback when ItemInfo is emitted for custom items
        CapturedWidget cw;
        cw.id = id;
        cw.window = ctx->CurrentWindow->Name ? ctx->CurrentWindow->Name : "";
        if (label) cw.label = label;
        cw.status_flags = flags;
        cw.disabled = ((ctx->CurrentItemFlags & ImGuiItemFlags_Disabled) != 0);
        g_cap.id_to_idx[id] = g_cap.items.size();
        g_cap.items.push_back(std::move(cw));
    }
}

void on_imgui_item_semantics(ImGuiContext* ctx, ImGuiID id, const sdf_imgui_hooks::ItemSemantics& sem, void* /*ud*/) {
    if (!ctx || id == 0) return;
    auto it = g_cap.id_to_idx.find(id);
    if (it == g_cap.id_to_idx.end()) {
        if (!ctx->CurrentWindow || ctx->CurrentWindow->SkipItems) return;
        CapturedWidget cw;
        cw.id = id;
        cw.window = ctx->CurrentWindow->Name ? ctx->CurrentWindow->Name : "";
        g_cap.id_to_idx[id] = g_cap.items.size();
        g_cap.items.push_back(std::move(cw));
        it = g_cap.id_to_idx.find(id);
    }
    auto& item = g_cap.items[it->second];
    if (sem.display_label && sem.display_label[0] != '\0') item.display_label = sem.display_label;
    if (sem.hint && sem.hint[0] != '\0') item.hint = sem.hint;
    if (sem.role && sem.role[0] != '\0') item.role = sem.role;
    if (sem.value && sem.value[0] != '\0') item.value = sem.value;
    if (sem.asset_id && sem.asset_id[0] != '\0') item.asset_id = sem.asset_id;
    if (sem.object_id != 0u) item.object_id = sem.object_id;
    if (sem.op_id != 0u) item.op_id = sem.op_id;
}

std::string visible_label_part(const std::string& raw) {
    const size_t pos = raw.find("##");
    if (pos == 0) return raw; // keep "##New" exact
    if (pos != std::string::npos) return raw.substr(0, pos);
    return raw;
}

std::string to_lower_ascii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

ImGuiKey parse_imgui_key(const std::string& raw) {
    const std::string k = to_lower_ascii(raw);
    if (k == "tab") return ImGuiKey_Tab;
    if (k == "f1") return ImGuiKey_F1;
    if (k == "f2") return ImGuiKey_F2;
    if (k == "f3") return ImGuiKey_F3;
    if (k == "f4") return ImGuiKey_F4;
    if (k == "f5") return ImGuiKey_F5;
    if (k == "f6") return ImGuiKey_F6;
    if (k == "f7") return ImGuiKey_F7;
    if (k == "f8") return ImGuiKey_F8;
    if (k == "f9") return ImGuiKey_F9;
    if (k == "f10") return ImGuiKey_F10;
    if (k == "f11") return ImGuiKey_F11;
    if (k == "f12") return ImGuiKey_F12;
    if (k == "left" || k == "leftarrow") return ImGuiKey_LeftArrow;
    if (k == "right" || k == "rightarrow") return ImGuiKey_RightArrow;
    if (k == "up" || k == "uparrow") return ImGuiKey_UpArrow;
    if (k == "down" || k == "downarrow") return ImGuiKey_DownArrow;
    if (k == "pgup" || k == "pageup") return ImGuiKey_PageUp;
    if (k == "pgdn" || k == "pagedown") return ImGuiKey_PageDown;
    if (k == "home") return ImGuiKey_Home;
    if (k == "end") return ImGuiKey_End;
    if (k == "insert") return ImGuiKey_Insert;
    if (k == "del" || k == "delete") return ImGuiKey_Delete;
    if (k == "backspace") return ImGuiKey_Backspace;
    if (k == "space") return ImGuiKey_Space;
    if (k == "enter" || k == "return") return ImGuiKey_Enter;
    if (k == "esc" || k == "escape") return ImGuiKey_Escape;
    if (k == "lbracket" || k == "[") return ImGuiKey_LeftBracket;
    if (k == "rbracket" || k == "]") return ImGuiKey_RightBracket;
    if (k == "minus" || k == "-") return ImGuiKey_Minus;
    if (k == "equal" || k == "=") return ImGuiKey_Equal;
    if (k == "comma" || k == ",") return ImGuiKey_Comma;
    if (k == "period" || k == ".") return ImGuiKey_Period;
    if (k == "slash" || k == "/") return ImGuiKey_Slash;
    if (k.size() == 1 && k[0] >= '0' && k[0] <= '9') {
        return static_cast<ImGuiKey>(ImGuiKey_0 + (k[0] - '0'));
    }
    if (k.size() == 1 && k[0] >= 'a' && k[0] <= 'z') {
        return static_cast<ImGuiKey>(ImGuiKey_A + (k[0] - 'a'));
    }
    return ImGuiKey_None;
}

const char* workspace_name(sdf_studio::StudioWorkspace ws) {
    switch (ws) {
    case sdf_studio::StudioWorkspace::Model: return "Model";
    case sdf_studio::StudioWorkspace::Sculpt: return "Sculpt";
    case sdf_studio::StudioWorkspace::Rig: return "Rig";
    case sdf_studio::StudioWorkspace::Render: return "Render";
    }
    return "Unknown";
}

const char* debug_view_name(sdf_engine::DebugView v) {
    switch (v) {
    case sdf_engine::DebugView::Clay: return "Clay";
    case sdf_engine::DebugView::Normals: return "Normals";
    case sdf_engine::DebugView::Bricks: return "Bricks";
    case sdf_engine::DebugView::Levels: return "Levels";
    case sdf_engine::DebugView::Steps: return "Steps";
    case sdf_engine::DebugView::FrameBricks: return "FrameBricks";
    case sdf_engine::DebugView::ErrorVsOracle: return "ErrorVsOracle";
    case sdf_engine::DebugView::Shaded: return "Shaded";
    case sdf_engine::DebugView::PathRender: return "PathRender";
    }
    return "Unknown";
}

const char* gizmo_tool_name(sdf_studio::GizmoTool t) {
    switch (t) {
    case sdf_studio::GizmoTool::Composite: return "All";
    case sdf_studio::GizmoTool::Translate: return "Move";
    case sdf_studio::GizmoTool::Rotate: return "Rotate";
    case sdf_studio::GizmoTool::Scale: return "Scale";
    }
    return "Unknown";
}

const char* gizmo_space_name(sdf_studio::GizmoSpace s) {
    switch (s) {
    case sdf_studio::GizmoSpace::World: return "World";
    case sdf_studio::GizmoSpace::Local: return "Local";
    case sdf_studio::GizmoSpace::Screen: return "Screen";
    }
    return "Unknown";
}

bool tick_captured(sdf_studio::StudioApp& app, bool render, bool force_resize,
                   std::vector<uint8_t>* out_rgba = nullptr, uint32_t* out_w = nullptr, uint32_t* out_h = nullptr) {
    g_cap.reset();
    if (out_rgba) {
        return app.tick_frame(render, force_resize, [&](const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h) {
            *out_rgba = rgba;
            if (out_w) *out_w = w;
            if (out_h) *out_h = h;
        });
    }
    return app.tick_frame(render, force_resize);
}

const char* left_tab_name(sdf_studio::LeftPanelTab t) {
    switch (t) {
    case sdf_studio::LeftPanelTab::Scene: return "Scene";
    case sdf_studio::LeftPanelTab::Create: return "+Add";
    case sdf_studio::LeftPanelTab::Sculpt: return "Sculpt";
    case sdf_studio::LeftPanelTab::View: return "View";
    case sdf_studio::LeftPanelTab::Browser: return "Files";
    case sdf_studio::LeftPanelTab::Rig: return "Rig";
    }
    return "Scene";
}

const char* right_model_tab_name(sdf_studio::RightModelTab t) {
    switch (t) {
    case sdf_studio::RightModelTab::Shape: return "Shape";
    case sdf_studio::RightModelTab::Transform: return "Transform";
    case sdf_studio::RightModelTab::Shader: return "Shader";
    }
    return "Shape";
}

const char* render_tab_name(int idx) {
    switch (idx) {
    case 0: return "Matter";
    case 1: return "Light";
    case 2: return "Camera";
    case 3: return "Image";
    }
    return "Matter";
}

void append_stack_ops_json(std::ostringstream& os,
                           const std::vector<sdf_studio::doc::CsgOpNode>& ops,
                           int depth,
                           uint32_t sel_op_id,
                           bool& first) {
    for (const auto& op : ops) {
        if (!first) os << ",";
        first = false;
        const char* m = op.mode.empty() ? "union" : op.mode.c_str();
        os << "{"
           << "\"id\":" << op.id << ","
           << "\"name\":\"" << json_escape(op.name) << "\","
           << "\"type\":\"" << json_escape(op.type) << "\","
           << "\"mode\":\"" << json_escape(m) << "\","
           << "\"depth\":" << depth << ","
           << "\"is_group\":" << (op.type == "group" ? "true" : "false") << ","
           << "\"is_csg_scope\":" << (sdf_studio::doc::is_csg_scope_group(op) ? "true" : "false") << ","
           << "\"has_blend\":" << (op.has_blend ? "true" : "false") << ","
           << "\"blend\":" << op.blend << ","
           << "\"blend_style\":" << static_cast<int>(op.blend_style) << ","
           << "\"mirror_mask\":" << (op.has_m_flag ? (op.m_flag & 7) : 0) << ","
           << "\"selected\":" << (op.id == sel_op_id ? "true" : "false")
           << "}";
        if (!op.children.empty()) {
            append_stack_ops_json(os, op.children, depth + 1, sel_op_id, first);
        }
    }
}

std::string build_state_json(sdf_studio::StudioHost& host, sdf_studio::StudioApp& app) {
    const auto vp = app.last_viewport_rect();
    const auto sel = app.selection();
    const auto& doc = app.document();
    std::string sel_obj_name;
    const sdf_studio::doc::GroupDef* sel_grp = nullptr;
    if (const auto* o = sdf_studio::doc::find_object(doc, sel.object_id)) {
        sel_obj_name = o->name;
        sel_grp = sdf_studio::doc::find_group_by_cid(doc, o->cid);
    }
    const auto cam_pose = app.camera();
    const auto tgt = cam_pose.target();

    std::string active_popup;
    if (ImGuiContext* ctx = ImGui::GetCurrentContext()) {
        if (!ctx->OpenPopupStack.empty()) {
            const auto& back_p = ctx->OpenPopupStack.back();
            if (back_p.Window && back_p.Window->Name) {
                active_popup = back_p.Window->Name;
            }
        }
    }

    std::ostringstream os;
    os << "{";
    os << "\"ok\":true,";
    os << "\"win_w\":" << host.window_width() << ",\"win_h\":" << host.window_height() << ",";
    os << "\"viewport\":[" << vp.x << "," << vp.y << "," << vp.w << "," << vp.h << "],";
    os << "\"workspace\":\"" << workspace_name(app.workspace()) << "\",";
    os << "\"left_tab\":\"" << left_tab_name(app.left_tab()) << "\",";
    os << "\"right_model_tab\":\"" << right_model_tab_name(app.right_model_tab()) << "\",";
    os << "\"render_tab\":" << app.render_tab() << ",";
    os << "\"render_tab_name\":\"" << render_tab_name(app.render_tab()) << "\",";
    os << "\"debug_view\":\"" << debug_view_name(host.engine().debug_view()) << "\",";
    os << "\"shape_mode\":" << (sel.shape_mode ? "true" : "false") << ",";
    os << "\"pen_enabled\":" << (app.pen_machine().config().enabled ? "true" : "false") << ",";
    os << "\"brush_radius_mm\":" << app.pen_machine().config().max_radius_mm << ",";
    os << "\"gizmo_tool\":\"" << gizmo_tool_name(app.gizmo().tool()) << "\",";
    os << "\"gizmo_space\":\"" << gizmo_space_name(app.gizmo().space()) << "\",";
    os << "\"gizmo_pivot_mode\":\"" << (app.gizmo().pivot_mode() == sdf_studio::GizmoPivotMode::ActiveItem ? "Active" : "Center") << "\",";
    os << "\"object_count\":" << doc.objects.size() << ",";
    os << "\"selected_object\":\"" << json_escape(sel_obj_name) << "\",";
    os << "\"selected_object_id\":" << sel.object_id << ",";
    os << "\"selected_op_id\":" << sel.op_id << ",";
    os << "\"selected_curve_point\":" << sel.curve_point_idx << ",";
    os << "\"selected_bpoly_vert\":" << sel.bpoly_vert_idx << ",";
    os << "\"tube_sub_mode\":" << static_cast<int>(sel.tube_sub_mode) << ",";
    os << "\"selected_loft_station\":" << sel.loft_station_idx << ",";
    os << "\"selected_loft_vert\":" << sel.loft_vert_idx << ",";
    {
        int loft_cnt = 0;
        if (const auto* o = sdf_studio::doc::find_object(doc, sel.object_id)) {
            if (const auto* g = sdf_studio::doc::find_group_by_cid(doc, o->cid)) {
                if (const auto* op = sdf_studio::doc::find_op_recursive(g->ops, sel.op_id)) {
                    loft_cnt = static_cast<int>(op->tube_loft_stations.size());
                }
            }
        }
        os << "\"loft_station_count\":" << loft_cnt << ",";
    }
    os << "\"selected_object_ids\":[";
    for (size_t i = 0; i < sel.selected_object_ids.size(); ++i) {
        if (i > 0) os << ",";
        os << sel.selected_object_ids[i];
    }
    os << "],";
    os << "\"selected_op_ids\":[";
    for (size_t i = 0; i < sel.selected_op_ids.size(); ++i) {
        if (i > 0) os << ",";
        os << sel.selected_op_ids[i];
    }
    os << "],";
    os << "\"current_doc_path\":\"" << json_escape(app.current_doc_path().string()) << "\",";
    os << "\"loaded_doc_name\":\"" << json_escape(app.loaded_doc_name()) << "\",";
    os << "\"dirty\":" << (app.is_dirty() ? "true" : "false") << ",";
    os << "\"os_dialog_blocked_count\":" << app.os_dialog_blocked_count() << ",";
    os << "\"active_popup\":\"" << json_escape(active_popup) << "\",";
    os << "\"kitbash_count\":" << app.kitbash().assets().size() << ",";
    os << "\"undo_count\":" << app.history().undo_count() << ",";
    os << "\"redo_count\":" << app.history().redo_count() << ",";
    os << "\"render_spp\":" << host.engine().stats().path_spp << ",";
    os << "\"oidn_applied\":" << (host.engine().stats().oidn_applied ? "true" : "false") << ",";
    os << "\"has_pending\":" << host.engine().stats().has_pending << ",";
    os << "\"last_gpu_ms\":" << host.engine().stats().render_gpu_ms << ",";
    os << "\"last_sync_ms\":" << app.last_sync_ms() << ",";
    os << "\"kitbash_open\":" << (app.kitbash_library_open() ? "true" : "false") << ",";
    os << "\"profile_editor_open\":" << (app.profile_editor_open() ? "true" : "false") << ",";
    os << "\"project_browser_open\":" << (app.project_browser_open() ? "true" : "false") << ",";
    os << "\"camera\":{\"target\":[" << tgt[0] << "," << tgt[1] << "," << tgt[2] << "],\"yaw_rad\":" << cam_pose.yaw_rad()
       << ",\"pitch_rad\":" << cam_pose.pitch_rad() << ",\"dist_mm\":" << cam_pose.distance_mm() << "},";
    os << "\"status\":\"" << json_escape(app.last_status_message()) << "\",";
    const auto hierarchy = sdf_studio::doc::resolve_object_hierarchy(doc);
    os << "\"objects\":[";
    for (size_t oi = 0; oi < doc.objects.size(); ++oi) {
        if (oi > 0) os << ",";
        const auto& ob = doc.objects[oi];
        const auto* og = ob.is_folder() ? nullptr : sdf_studio::doc::find_group_by_cid(doc, ob.cid);
        const bool eff_v = (oi < hierarchy.size()) ? hierarchy[oi].eff_visible : ob.visible;
        const bool eff_l = (oi < hierarchy.size()) ? hierarchy[oi].eff_locked : ob.locked;
        os << "{"
           << "\"id\":" << ob.id << ","
           << "\"parent_id\":" << ob.parent_id << ","
           << "\"type\":\"" << json_escape(ob.type) << "\","
           << "\"is_folder\":" << (ob.is_folder() ? "true" : "false") << ","
           << "\"cid\":" << ob.cid << ","
           << "\"name\":\"" << json_escape(ob.name) << "\","
           << "\"visible\":" << (ob.visible ? "true" : "false") << ","
           << "\"eff_visible\":" << (eff_v ? "true" : "false") << ","
           << "\"locked\":" << (ob.locked ? "true" : "false") << ","
           << "\"eff_locked\":" << (eff_l ? "true" : "false") << ","
           << "\"res\":" << ob.res << ","
           << "\"op_count\":" << (og ? og->ops.size() : 0u)
           << "}";
    }
    os << "],";
    os << "\"active_stack\":[";
    if (sel_grp) {
        bool first_op = true;
        append_stack_ops_json(os, sel_grp->ops, 0, sel.op_id, first_op);
    }
    os << "],";
    os << "\"windows\":[";
    bool first_w = true;
    if (ImGuiContext* ctx = ImGui::GetCurrentContext()) {
        for (int wi = 0; wi < ctx->Windows.Size; ++wi) {
            const ImGuiWindow* w = ctx->Windows[wi];
            if (!w || !w->WasActive || w->Hidden) continue;
            if (!first_w) os << ",";
            first_w = false;
            os << "{\"name\":\"" << json_escape(w->Name ? w->Name : "") << "\","
               << "\"x\":" << w->Pos.x << ",\"y\":" << w->Pos.y
               << ",\"w\":" << w->Size.x << ",\"h\":" << w->Size.y
               << ",\"scroll_y\":" << w->Scroll.y << ",\"scroll_max_y\":" << w->ScrollMax.y << "}";
        }
    }
    os << "]}";
    return os.str();
}

std::string build_ui_json(const std::string& filter_q, bool include_clipped) {
    const std::string fq = to_lower_ascii(filter_q);
    std::ostringstream os;
    os << "{\"ok\":true,\"widgets\":[";
    bool first = true;
    for (const auto& w : g_cap.items) {
        if (!include_clipped && !w.visible) continue;
        if (w.label.empty() && w.display_label.empty()) continue;
        const std::string vis_lbl = w.label.empty() ? w.display_label : visible_label_part(w.label);
        const std::string disp = w.display_label.empty() ? vis_lbl : w.display_label;
        if (!fq.empty()) {
            const std::string low_raw = to_lower_ascii(w.label);
            const std::string low_vis = to_lower_ascii(vis_lbl);
            const std::string low_disp = to_lower_ascii(disp);
            const std::string low_hint = to_lower_ascii(w.hint);
            const std::string low_role = to_lower_ascii(w.role);
            const std::string low_aid = to_lower_ascii(w.asset_id);
            const std::string low_win = to_lower_ascii(w.window);
            if (low_raw.find(fq) == std::string::npos &&
                low_vis.find(fq) == std::string::npos &&
                low_disp.find(fq) == std::string::npos &&
                low_hint.find(fq) == std::string::npos &&
                low_role.find(fq) == std::string::npos &&
                low_aid.find(fq) == std::string::npos &&
                low_win.find(fq) == std::string::npos) {
                continue;
            }
        }
        const float cx = 0.5f * (w.vx0 + w.vx1);
        const float cy = 0.5f * (w.vy0 + w.vy1);
        if (!first) os << ",";
        first = false;
        os << "{"
           << "\"id\":" << w.id << ","
           << "\"label\":\"" << json_escape(vis_lbl) << "\","
           << "\"display_label\":\"" << json_escape(disp) << "\","
           << "\"raw\":\"" << json_escape(w.label) << "\","
           << "\"hint\":\"" << json_escape(w.hint) << "\","
           << "\"role\":\"" << json_escape(w.role) << "\","
           << "\"value\":\"" << json_escape(w.value) << "\","
           << "\"asset_id\":\"" << json_escape(w.asset_id) << "\","
           << "\"object_id\":" << w.object_id << ","
           << "\"op_id\":" << w.op_id << ","
           << "\"window\":\"" << json_escape(w.window) << "\","
           << "\"rect\":[" << w.vx0 << "," << w.vy0 << "," << w.vx1 << "," << w.vy1 << "],"
           << "\"cx\":" << cx << ",\"cy\":" << cy << ","
           << "\"visible\":" << (w.visible ? "true" : "false") << ","
           << "\"disabled\":" << (w.disabled ? "true" : "false") << ","
           << "\"checked\":" << ((w.status_flags & ImGuiItemStatusFlags_Checked) ? "true" : "false")
           << "}";
    }
    os << "]}";
    return os.str();
}

bool find_widget_center(const std::string& label_q, const std::string& win_q, bool exact, int target_idx,
                        float& out_x, float& out_y, std::string& out_matched, std::string& err) {
    const std::string lq = to_lower_ascii(label_q);
    const std::string wq = to_lower_ascii(win_q);
    std::vector<const CapturedWidget*> exact_matches;
    std::vector<const CapturedWidget*> partial_matches;
    for (const auto& w : g_cap.items) {
        if (!w.visible || (w.label.empty() && w.display_label.empty())) continue;
        if (!wq.empty() && to_lower_ascii(w.window).find(wq) == std::string::npos) continue;
        const std::string vis = w.label.empty() ? w.display_label : visible_label_part(w.label);
        const std::string disp = w.display_label.empty() ? vis : w.display_label;
        const bool is_exact = (vis == label_q || w.label == label_q || disp == label_q || w.asset_id == label_q);
        if (is_exact) {
            exact_matches.push_back(&w);
        } else if (!exact) {
            if (to_lower_ascii(vis).find(lq) != std::string::npos ||
                to_lower_ascii(w.label).find(lq) != std::string::npos ||
                to_lower_ascii(disp).find(lq) != std::string::npos ||
                to_lower_ascii(w.hint).find(lq) != std::string::npos ||
                to_lower_ascii(w.asset_id).find(lq) != std::string::npos) {
                partial_matches.push_back(&w);
            }
        }
    }
    std::vector<const CapturedWidget*> matches;
    matches.reserve(exact_matches.size() + partial_matches.size());
    matches.insert(matches.end(), exact_matches.begin(), exact_matches.end());
    if (!exact) {
        matches.insert(matches.end(), partial_matches.begin(), partial_matches.end());
    }
    if (matches.empty()) {
        err = "Widget not visible on screen: '" + label_q + "'";
        return false;
    }
    if (target_idx < 0 || target_idx >= static_cast<int>(matches.size())) {
        err = "Widget index out of range (" + std::to_string(matches.size()) + " matches)";
        return false;
    }
    const auto* m = matches[static_cast<size_t>(target_idx)];
    out_x = 0.5f * (m->vx0 + m->vx1);
    out_y = 0.5f * (m->vy0 + m->vy1);
    out_matched = m->display_label.empty() ? m->label : (m->display_label + " [" + m->label + "]");
    return true;
}

bool execute_step(const JsonVal& step, sdf_studio::StudioHost& host, sdf_studio::StudioApp& app,
                  bool& want_quit, std::ostringstream& log_os, std::string& err) {
    const std::string op = step.str("op");
    ImGuiIO& io = ImGui::GetIO();

    if (op == "move") {
        const float x = static_cast<float>(step.num("x"));
        const float y = static_cast<float>(step.num("y"));
        host.set_test_mouse_pos(x, y);
        tick_captured(app, false, false);
        return true;
    }
    if (op == "click" || op == "click_widget") {
        float x = static_cast<float>(step.num("x"));
        float y = static_cast<float>(step.num("y"));
        if (op == "click_widget") {
            std::string matched;
            if (!find_widget_center(step.str("label"), step.str("window"),
                                    step.flag("exact", false), step.integer("index", 0),
                                    x, y, matched, err)) {
                return false;
            }
            log_os << "clicked(" << matched << "@" << int(x) << "," << int(y) << ");";
        }
        const int btn = std::clamp(step.integer("button", 0), 0, 2);
        const bool ctrl = step.flag("ctrl", false);
        const bool shift = step.flag("shift", false);
        const bool alt = step.flag("alt", false);
        const bool dbl = step.flag("double", false);

        host.set_test_mouse_pos(x, y);
        if (ctrl || shift || alt) host.set_test_key_modifiers(ctrl, shift, alt);
        tick_captured(app, false, false);

        io.AddMouseButtonEvent(btn, true);
        tick_captured(app, false, false);
        io.AddMouseButtonEvent(btn, false);
        tick_captured(app, true, false);

        if (dbl) {
            io.AddMouseButtonEvent(btn, true);
            tick_captured(app, false, false);
            io.AddMouseButtonEvent(btn, false);
            tick_captured(app, true, false);
        }
        host.clear_test_key_modifiers();
        tick_captured(app, true, false);
        return true;
    }
    if (op == "drag") {
        const float x0 = static_cast<float>(step.num("x0"));
        const float y0 = static_cast<float>(step.num("y0"));
        const float x1 = static_cast<float>(step.num("x1"));
        const float y1 = static_cast<float>(step.num("y1"));
        const int btn = std::clamp(step.integer("button", 0), 0, 2);
        const int steps = std::clamp(step.integer("steps", 14), 2, 120);
        const bool ctrl = step.flag("ctrl", false);
        const bool shift = step.flag("shift", false);
        const bool alt = step.flag("alt", false);

        host.set_test_mouse_pos(x0, y0);
        if (ctrl || shift || alt) host.set_test_key_modifiers(ctrl, shift, alt);
        tick_captured(app, false, false);

        io.AddMouseButtonEvent(btn, true);
        tick_captured(app, false, false);
        for (int s = 1; s <= steps; ++s) {
            const float t = float(s) / float(steps);
            host.set_test_mouse_pos(x0 + (x1 - x0) * t, y0 + (y1 - y0) * t);
            tick_captured(app, (s == steps) || (s % 4 == 0), false);
        }
        io.AddMouseButtonEvent(btn, false);
        tick_captured(app, true, false);
        host.clear_test_key_modifiers();
        tick_captured(app, true, false);
        return true;
    }
    if (op == "wheel") {
        const float x = static_cast<float>(step.num("x", 800.0));
        const float y = static_cast<float>(step.num("y", 450.0));
        const float delta = static_cast<float>(step.num("delta", 1.0));
        const bool ctrl = step.flag("ctrl", false);
        const bool shift = step.flag("shift", false);
        host.set_test_mouse_pos(x, y);
        if (ctrl || shift) host.set_test_key_modifiers(ctrl, shift, false);
        tick_captured(app, false, false);
        io.AddMouseWheelEvent(0.0f, delta);
        tick_captured(app, true, false);
        host.clear_test_key_modifiers();
        tick_captured(app, true, false);
        return true;
    }
    if (op == "key") {
        const std::string kname = step.str("key");
        const ImGuiKey ik = parse_imgui_key(kname);
        if (ik == ImGuiKey_None) {
            err = "Unknown key: " + kname;
            return false;
        }
        const bool ctrl = step.flag("ctrl", false);
        const bool shift = step.flag("shift", false);
        const bool alt = step.flag("alt", false);
        const int hold = std::clamp(step.integer("hold_frames", 1), 1, 60);
        if (ctrl || shift || alt) host.set_test_key_modifiers(ctrl, shift, alt);
        io.AddKeyEvent(ik, true);
        for (int h = 0; h < hold; ++h) tick_captured(app, h == hold - 1, false);
        io.AddKeyEvent(ik, false);
        host.clear_test_key_modifiers();
        tick_captured(app, true, false);
        return true;
    }
    if (op == "type") {
        const std::string txt = step.str("text");
        if (step.flag("select_all", false)) {
            host.set_test_key_modifiers(true, false, false);
            io.AddKeyEvent(ImGuiKey_A, true);
            tick_captured(app, false, false);
            io.AddKeyEvent(ImGuiKey_A, false);
            host.clear_test_key_modifiers();
            tick_captured(app, false, false);
        }
        if (!txt.empty()) {
            io.AddInputCharactersUTF8(txt.c_str());
            tick_captured(app, false, false);
        }
        if (step.flag("enter", true)) {
            io.AddKeyEvent(ImGuiKey_Enter, true);
            tick_captured(app, false, false);
            io.AddKeyEvent(ImGuiKey_Enter, false);
            tick_captured(app, true, false);
        }
        return true;
    }
    if (op == "pen_stroke") {
        const auto* pts = step.get("points");
        if (!pts || pts->type != JsonVal::Arr || pts->a.size() < 2) {
            err = "pen_stroke requires >= 2 points";
            return false;
        }
        const bool barrel = step.flag("barrel", false);
        const bool eraser = step.flag("eraser", false);
        const bool alt = step.flag("alt", false);
        if (alt) host.set_test_key_modifiers(false, false, true);
        std::vector<sdf_studio::input::PenPointerEvent> evs;
        evs.reserve(pts->a.size());
        const uint64_t t0 = host.qpc_now();
        for (size_t idx = 0; idx < pts->a.size(); ++idx) {
            const auto& p = pts->a[idx];
            if (p.type != JsonVal::Arr || p.a.size() < 2) {
                host.clear_test_key_modifiers();
                err = "Each pen point must be [x, y] or [x, y, pressure]";
                return false;
            }
            const float px = static_cast<float>(p.a[0].n);
            const float py = static_cast<float>(p.a[1].n);
            const float pr = (p.a.size() >= 3) ? std::clamp(static_cast<float>(p.a[2].n), 0.05f, 1.0f) : 0.72f;
            const auto kind = (idx == 0)
                ? sdf_studio::input::PenPointerEvent::Kind::Down
                : ((idx + 1 == pts->a.size())
                    ? sdf_studio::input::PenPointerEvent::Kind::Up
                    : sdf_studio::input::PenPointerEvent::Kind::Move);
            evs.push_back({kind, 88u, px, py, pr, barrel, eraser, t0 + uint64_t(idx) * 2000ull});
        }
        const auto res = app.process_pen_events(evs, false);
        host.clear_test_key_modifiers();
        for (int k = 0; k < 4; ++k) tick_captured(app, true, false);
        log_os << "pen_committed(" << (res.committed ? "yes" : "no") << ",segs=" << res.engine_segments << ");";
        return true;
    }
    if (op == "wait") {
        const int frames = std::clamp(step.integer("frames", 6), 1, 240);
        const bool r = step.flag("render", true);
        for (int k = 0; k < frames; ++k) tick_captured(app, r, false);
        return true;
    }
    if (op == "screenshot") {
        const std::string path = step.str("path");
        if (path.empty()) { err = "screenshot needs path"; return false; }
        const int wf = std::clamp(step.integer("wait_frames", 3), 1, 64);
        for (int k = 0; k < wf - 1; ++k) tick_captured(app, true, false);
        std::vector<uint8_t> rgba;
        uint32_t w = 0, h = 0;
        tick_captured(app, true, false, &rgba, &w, &h);
        std::filesystem::create_directories(std::filesystem::path(path).parent_path());
        if (!sdf_studio::StudioHost::save_png_rgba(path, w, h, rgba, &err)) return false;
        log_os << "shot(" << path << ");";
        return true;
    }
    if (op == "wait_idle") {
        const int max_frames = std::clamp(step.integer("max_frames", 64), 1, 256);
        const bool r = step.flag("render", true);
        int ran = 0;
        for (int k = 0; k < max_frames; ++k) {
            tick_captured(app, r, false);
            ++ran;
            if (!host.engine().stats().has_pending && k >= 1) break;
        }
        log_os << "wait_idle(" << ran << ",pend=" << host.engine().stats().has_pending << ");";
        return true;
    }
    if (op == "scroll_widget") {
        const std::string target_lbl = step.str("label");
        std::string win_q = step.str("window");
        const bool exact = step.flag("exact", false);
        const int target_idx = step.integer("index", 0);
        const float raw_delta = static_cast<float>(step.num("delta", -3.0));
        const int max_steps = std::clamp(step.integer("max_steps", 24), 1, 80);

        float found_x = 0.0f, found_y = 0.0f;
        std::string matched, dummy_err;
        if (!target_lbl.empty() && find_widget_center(target_lbl, win_q, exact, target_idx, found_x, found_y, matched, dummy_err)) {
            log_os << "scroll_noop_visible(" << matched << ");";
            return true;
        }
        if (win_q.empty() && !target_lbl.empty()) {
            const std::string lq = to_lower_ascii(target_lbl);
            for (const auto& w : g_cap.items) {
                const std::string vis = w.label.empty() ? w.display_label : visible_label_part(w.label);
                const std::string disp = w.display_label.empty() ? vis : w.display_label;
                if (vis == target_lbl || w.label == target_lbl || disp == target_lbl ||
                    (!exact && (to_lower_ascii(vis).find(lq) != std::string::npos ||
                                to_lower_ascii(disp).find(lq) != std::string::npos))) {
                    win_q = w.window;
                    break;
                }
            }
        }
        const ImGuiWindow* scroll_win = nullptr;
        if (ImGuiContext* ctx = ImGui::GetCurrentContext()) {
            const std::string wq_low = to_lower_ascii(win_q);
            for (int wi = ctx->Windows.Size - 1; wi >= 0; --wi) {
                const ImGuiWindow* w = ctx->Windows[wi];
                if (!w || !w->WasActive || w->Hidden) continue;
                const std::string wname = w->Name ? w->Name : "";
                if (!wq_low.empty()) {
                    if (to_lower_ascii(wname).find(wq_low) != std::string::npos) {
                        scroll_win = w;
                        break;
                    }
                } else if (w->ScrollMax.y > 1.0f) {
                    scroll_win = w;
                    break;
                }
            }
        }
        if (!scroll_win) {
            err = "scroll_widget could not locate target window: '" + win_q + "'";
            return false;
        }
        const float wx = scroll_win->Pos.x + 0.5f * scroll_win->Size.x;
        const float wy = scroll_win->Pos.y + 0.5f * scroll_win->Size.y;
        host.set_test_mouse_pos(wx, wy);
        tick_captured(app, false, false);
        for (int s = 0; s < max_steps; ++s) {
            io.AddMouseWheelEvent(0.0f, raw_delta);
            tick_captured(app, true, false);
            if (!target_lbl.empty() &&
                find_widget_center(target_lbl, step.str("window"), exact, target_idx, found_x, found_y, matched, dummy_err)) {
                log_os << "scrolled_to(" << matched << ",steps=" << (s + 1) << ");";
                return true;
            }
        }
        if (!target_lbl.empty()) {
            // Try scrolling the opposite direction back toward top
            for (int s = 0; s < max_steps * 2; ++s) {
                io.AddMouseWheelEvent(0.0f, -raw_delta);
                tick_captured(app, true, false);
                if (find_widget_center(target_lbl, step.str("window"), exact, target_idx, found_x, found_y, matched, dummy_err)) {
                    log_os << "scrolled_to_rev(" << matched << ",steps=" << (s + 1) << ");";
                    return true;
                }
            }
            err = "scroll_widget could not bring '" + target_lbl + "' into view";
            return false;
        }
        log_os << "scrolled_win(" << (scroll_win->Name ? scroll_win->Name : "") << ",steps=" << max_steps << ");";
        return true;
    }
    if (op == "set_numeric_widget") {
        const std::string lbl = step.str("label");
        if (lbl.empty()) { err = "set_numeric_widget requires label"; return false; }
        std::string val_str = step.str("value");
        if (val_str.empty()) {
            const auto* vn = step.get("value");
            if (vn && vn->type == JsonVal::Num) {
                std::ostringstream vs;
                vs << vn->n;
                val_str = vs.str();
            }
        }
        if (val_str.empty()) { err = "set_numeric_widget requires value"; return false; }
        float x = 0.0f, y = 0.0f;
        std::string matched;
        if (!find_widget_center(lbl, step.str("window"), step.flag("exact", false), step.integer("index", 0), x, y, matched, err)) {
            return false;
        }
        host.set_test_mouse_pos(x, y);
        host.set_test_key_modifiers(true, false, false);
        tick_captured(app, false, false);
        io.AddMouseButtonEvent(0, true);
        tick_captured(app, false, false);
        io.AddMouseButtonEvent(0, false);
        host.clear_test_key_modifiers();
        tick_captured(app, false, false);

        host.set_test_key_modifiers(true, false, false);
        io.AddKeyEvent(ImGuiKey_A, true);
        tick_captured(app, false, false);
        io.AddKeyEvent(ImGuiKey_A, false);
        host.clear_test_key_modifiers();
        tick_captured(app, false, false);

        io.AddInputCharactersUTF8(val_str.c_str());
        tick_captured(app, false, false);
        io.AddKeyEvent(ImGuiKey_Enter, true);
        tick_captured(app, false, false);
        io.AddKeyEvent(ImGuiKey_Enter, false);
        tick_captured(app, true, false);
        tick_captured(app, true, false);
        log_os << "set_num(" << matched << "=" << val_str << ");";
        return true;
    }
    if (op == "save_doc") {
        const std::string path = step.str("path");
        if (path.empty()) { err = "save_doc needs path"; return false; }
        std::filesystem::create_directories(std::filesystem::path(path).parent_path());
        const bool is_sdf = (std::filesystem::path(path).extension() != ".mcsg");
        if (!app.save_document_file(path, is_sdf, &err)) return false;
        log_os << "saved_doc(" << path << ");";
        return true;
    }
    if (op == "save_render_png") {
        const std::string path = step.str("path");
        if (path.empty()) { err = "save_render_png needs path"; return false; }
        const int target_spp = std::clamp(step.integer("target_spp", 0), 0, 2048);
        const int max_loops = std::max(target_spp * 4, 64);
        for (int k = 0; k < max_loops && target_spp > 0; ++k) {
            tick_captured(app, true, false);
            if (host.engine().stats().path_spp >= static_cast<uint32_t>(target_spp)) break;
        }
        std::filesystem::create_directories(std::filesystem::path(path).parent_path());
        if (!app.save_render_png(path, &err)) return false;
        log_os << "saved_render(" << path << ",spp=" << host.engine().stats().path_spp << ");";
        return true;
    }
    if (op == "export_obj") {
        const std::string path = step.str("path");
        if (path.empty()) { err = "export_obj needs path"; return false; }
        const float spacing = std::clamp(static_cast<float>(step.num("spacing_mm", 0.35)), 0.08f, 2.0f);
        const int timeout_ms = std::clamp(step.integer("timeout_ms", 120000), 1000, 600000);
        const int max_spins = std::max(1, timeout_ms / 15);
        std::filesystem::create_directories(std::filesystem::path(path).parent_path());
        if (!app.start_async_export_obj(path, spacing)) {
            err = "Failed to start export_obj";
            return false;
        }
        int spins = 0;
        while (app.is_exporting_obj() && spins < max_spins) {
            tick_captured(app, false, false);
            Sleep(15);
            ++spins;
        }
        if (app.is_exporting_obj()) {
            app.cancel_export_obj();
            tick_captured(app, false, false);
            err = "export_obj timed out after " + std::to_string(timeout_ms) + " ms";
            return false;
        }
        tick_captured(app, true, false);
        const auto st = app.last_export_stats();
        if (!app.has_completed_export_obj() || st.vertex_count == 0u || !std::filesystem::exists(path)) {
            err = "export_obj produced empty mesh or failed: " + app.last_status_message();
            return false;
        }
        log_os << "exported_obj(v=" << st.vertex_count << ",t=" << st.triangle_count << ");";
        return true;
    }
    if (op == "shutdown") {
        want_quit = true;
        return true;
    }

    err = "Unknown op: " + op;
    return false;
}

bool read_http_request(SOCKET client, std::string& out_method, std::string& out_path, std::string& out_body) {
    std::string raw;
    char buf[4096];
    size_t hdr_end = std::string::npos;
    size_t content_len = 0;

    for (;;) {
        const int n = recv(client, buf, sizeof(buf), 0);
        if (n <= 0) break;
        raw.append(buf, static_cast<size_t>(n));
        if (hdr_end == std::string::npos) {
            hdr_end = raw.find("\r\n\r\n");
            if (hdr_end != std::string::npos) {
                const std::string hdrs = to_lower_ascii(raw.substr(0, hdr_end));
                const size_t cl_pos = hdrs.find("content-length:");
                if (cl_pos != std::string::npos) {
                    content_len = static_cast<size_t>(std::strtoull(hdrs.c_str() + cl_pos + 15, nullptr, 10));
                }
            }
        }
        if (hdr_end != std::string::npos && raw.size() >= hdr_end + 4 + content_len) {
            break;
        }
    }
    if (hdr_end == std::string::npos) return false;
    const size_t line_end = raw.find("\r\n");
    const std::string req_line = raw.substr(0, line_end);
    std::istringstream ls(req_line);
    ls >> out_method >> out_path;
    out_body = raw.substr(hdr_end + 4, content_len);
    return !out_method.empty() && !out_path.empty();
}

void send_http_json(SOCKET client, int status_code, const std::string& json_body) {
    std::ostringstream hs;
    hs << "HTTP/1.1 " << status_code << (status_code == 200 ? " OK" : " Bad Request") << "\r\n"
       << "Content-Type: application/json; charset=utf-8\r\n"
       << "Content-Length: " << json_body.size() << "\r\n"
       << "Connection: close\r\n\r\n"
       << json_body;
    const std::string pkt = hs.str();
    size_t sent = 0;
    while (sent < pkt.size()) {
        const int n = send(client, pkt.data() + sent, static_cast<int>(pkt.size() - sent), 0);
        if (n <= 0) break;
        sent += static_cast<size_t>(n);
    }
}

std::string query_param(const std::string& path, const std::string& key) {
    const size_t qm = path.find('?');
    if (qm == std::string::npos) return {};
    std::istringstream ss(path.substr(qm + 1));
    std::string kv;
    while (std::getline(ss, kv, '&')) {
        const size_t eq = kv.find('=');
        if (eq == std::string::npos) continue;
        if (kv.substr(0, eq) == key) {
            std::string val = kv.substr(eq + 1);
            std::string dec;
            for (size_t i = 0; i < val.size(); ++i) {
                if (val[i] == '+') dec.push_back(' ');
                else if (val[i] == '%' && i + 2 < val.size()) {
                    dec.push_back(static_cast<char>(std::strtoul(val.substr(i + 1, 2).c_str(), nullptr, 16)));
                    i += 2;
                } else {
                    dec.push_back(val[i]);
                }
            }
            return dec;
        }
    }
    return {};
}

} // namespace

int main(int argc, char** argv) {
    int port = 8792;
    std::string init_doc;
    bool blank_init = false;
    bool debug_d3d = false;
    uint32_t win_w = 1600;
    uint32_t win_h = 900;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--port" && i + 1 < argc) port = std::atoi(argv[++i]);
        else if (a == "--doc" && i + 1 < argc) init_doc = argv[++i];
        else if (a == "--blank") blank_init = true;
        else if (a == "--debug-d3d") debug_d3d = true;
        else if (a == "--width" && i + 1 < argc) win_w = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        else if (a == "--height" && i + 1 < argc) win_h = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
    }

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::fprintf(stderr, "WSAStartup failed\n");
        return 1;
    }

    SOCKET listen_sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listen_sock == INVALID_SOCKET) {
        std::fprintf(stderr, "socket() failed\n");
        return 1;
    }
    int yes = 1;
    setsockopt(listen_sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<u_short>(port));
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    if (bind(listen_sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR ||
        listen(listen_sock, 8) == SOCKET_ERROR) {
        std::fprintf(stderr, "bind/listen on 127.0.0.1:%d failed\n", port);
        closesocket(listen_sock);
        WSACleanup();
        return 1;
    }

    try {
        sdf_studio::StudioHostOptions opts{};
        opts.width = win_w;
        opts.height = win_h;
        opts.visible = false;
        opts.vsync = false;
        opts.enable_debug_layer = debug_d3d;

        sdf_studio::StudioHost host(opts);
        sdf_studio::StudioApp app(host);
        app.set_os_dialogs_disabled(true);

        sdf_imgui_hooks::set_callbacks(on_imgui_item_add, on_imgui_item_info, nullptr);
        sdf_imgui_hooks::set_semantics_callback(on_imgui_item_semantics, nullptr);
        if (ImGuiContext* ctx = ImGui::GetCurrentContext()) {
            ctx->TestEngineHookItems = true;
        }

        if (!init_doc.empty() && std::filesystem::exists(init_doc)) {
            std::string err;
            app.load_document_file(init_doc, &err);
        } else {
            if (blank_init) app.new_blank_document();
            if (!init_doc.empty()) {
                std::filesystem::create_directories(std::filesystem::path(init_doc).parent_path());
                std::string err;
                app.save_document_file(init_doc, true, &err);
                app.load_document_file(init_doc, &err);
            }
        }

        for (int k = 0; k < 5; ++k) tick_captured(app, true, k == 0);
        std::printf("SDF_STUDIO_SESSION_READY port=%d size=%ux%u\n", port, win_w, win_h);
        std::fflush(stdout);

        bool want_quit = false;
        while (!want_quit && host.poll_events()) {
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(listen_sock, &rfds);
            timeval tv{0, 16000};
            const int ready = select(0, &rfds, nullptr, nullptr, &tv);
            if (ready > 0 && FD_ISSET(listen_sock, &rfds)) {
                SOCKET client = accept(listen_sock, nullptr, nullptr);
                if (client != INVALID_SOCKET) {
                    DWORD rcv_to = 5000;
                    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcv_to), sizeof(rcv_to));
                    std::string method, path, body;
                    if (read_http_request(client, method, path, body)) {
                        const std::string route = path.substr(0, path.find('?'));
                        if (method == "GET" && route == "/ping") {
                            send_http_json(client, 200, "{\"ok\":true}");
                        } else if (method == "GET" && route == "/state") {
                            send_http_json(client, 200, build_state_json(host, app));
                        } else if (method == "GET" && route == "/ui") {
                            const std::string q = query_param(path, "q");
                            const bool all = (query_param(path, "all") == "1");
                            send_http_json(client, 200, build_ui_json(q, all));
                        } else if (method == "POST" && route == "/act") {
                            JsonVal root;
                            std::string perr;
                            JsonParser jp{body};
                            if (!jp.parse(root, perr)) {
                                send_http_json(client, 400, "{\"ok\":false,\"error\":\"" + json_escape(perr) + "\"}");
                            } else {
                                std::vector<const JsonVal*> steps;
                                if (const auto* st = root.get("steps"); st && st->type == JsonVal::Arr) {
                                    for (const auto& el : st->a) steps.push_back(&el);
                                } else {
                                    steps.push_back(&root);
                                }
                                std::ostringstream log_os;
                                std::string serr;
                                bool all_ok = true;
                                for (size_t si = 0; si < steps.size(); ++si) {
                                    if (!execute_step(*steps[si], host, app, want_quit, log_os, serr)) {
                                        all_ok = false;
                                        serr = "step[" + std::to_string(si) + "]: " + serr;
                                        break;
                                    }
                                }
                                if (all_ok) {
                                    std::ostringstream resp;
                                    resp << "{\"ok\":true,\"log\":\"" << json_escape(log_os.str()) << "\","
                                         << "\"state\":" << build_state_json(host, app) << "}";
                                    send_http_json(client, 200, resp.str());
                                } else {
                                    std::ostringstream resp;
                                    resp << "{\"ok\":false,\"error\":\"" << json_escape(serr) << "\","
                                         << "\"log\":\"" << json_escape(log_os.str()) << "\","
                                         << "\"state\":" << build_state_json(host, app) << "}";
                                    send_http_json(client, 400, resp.str());
                                }
                            }
                        } else {
                            send_http_json(client, 404, "{\"ok\":false,\"error\":\"Not found\"}");
                        }
                    }
                    closesocket(client);
                }
            } else {
                // Keep idle UI responsive without excessive GPU burn
                tick_captured(app, false, false);
            }
        }

        sdf_imgui_hooks::set_callbacks(nullptr, nullptr, nullptr);
        host.wait_gpu_idle();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Session fatal: %s\n", e.what());
        closesocket(listen_sock);
        WSACleanup();
        return 2;
    }

    closesocket(listen_sock);
    WSACleanup();
    return 0;
}
