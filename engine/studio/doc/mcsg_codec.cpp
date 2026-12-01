#include "mcsg_codec.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace sdf_studio::doc {

namespace {

enum class TokKind {
    LBrace,
    RBrace,
    LBracket,
    RBracket,
    Colon,
    Comma,
    String,
    Bare,
};

struct Token {
    TokKind kind = TokKind::Bare;
    std::string text;
    size_t line = 1;
};

struct JsonVal {
    enum class Type { Null, Bool, Number, String, Array, Object } type = Type::Null;
    std::string str;
    double num = 0.0;
    bool boolean = false;
    std::vector<JsonVal> arr;
    std::vector<std::pair<std::string, JsonVal>> obj; // preserves key order!
};

bool tokenize(std::string_view input, std::vector<Token>& out, std::string* err) {
    size_t i = 0;
    size_t line = 1;
    const size_t n = input.size();
    while (i < n) {
        const unsigned char ch = static_cast<unsigned char>(input[i]);
        if (ch == '\r') {
            ++i;
            continue;
        }
        if (ch == '\n') {
            ++line;
            ++i;
            continue;
        }
        if (ch <= ' ') {
            ++i;
            continue;
        }
        // Skip C++ single-line comments //
        if (ch == '/' && i + 1 < n && input[i + 1] == '/') {
            i += 2;
            while (i < n && input[i] != '\n') ++i;
            continue;
        }
        // Skip BOM if present
        if (i == 0 && ch == 0xEF && i + 2 < n &&
            static_cast<unsigned char>(input[i + 1]) == 0xBB &&
            static_cast<unsigned char>(input[i + 2]) == 0xBF) {
            i += 3;
            continue;
        }
        switch (ch) {
        case '{': out.push_back({TokKind::LBrace, "{", line}); ++i; break;
        case '}': out.push_back({TokKind::RBrace, "}", line}); ++i; break;
        case '[': out.push_back({TokKind::LBracket, "[", line}); ++i; break;
        case ']': out.push_back({TokKind::RBracket, "]", line}); ++i; break;
        case ':': out.push_back({TokKind::Colon, ":", line}); ++i; break;
        case ',': out.push_back({TokKind::Comma, ",", line}); ++i; break;
        case '"': {
            ++i;
            std::string s;
            bool closed = false;
            while (i < n) {
                const char c = input[i++];
                if (c == '"') {
                    closed = true;
                    break;
                }
                if (c == '\\') {
                    if (i >= n) {
                        if (err) *err = "Unterminated escape at line " + std::to_string(line);
                        return false;
                    }
                    const char esc = input[i++];
                    switch (esc) {
                    case '"': s.push_back('"'); break;
                    case '\\': s.push_back('\\'); break;
                    case '/': s.push_back('/'); break;
                    case 'n': s.push_back('\n'); break;
                    case 'r': s.push_back('\r'); break;
                    case 't': s.push_back('\t'); break;
                    default: s.push_back(esc); break;
                    }
                } else {
                    if (c == '\n') ++line;
                    s.push_back(c);
                }
            }
            if (!closed) {
                if (err) *err = "Unterminated string literal at line " + std::to_string(line);
                return false;
            }
            out.push_back({TokKind::String, std::move(s), line});
            break;
        }
        default: {
            const size_t start = i;
            while (i < n) {
                const unsigned char c = static_cast<unsigned char>(input[i]);
                if (c <= ' ' || c == '{' || c == '}' || c == '[' || c == ']' ||
                    c == ':' || c == ',' || c == '"' ||
                    (c == '/' && i + 1 < n && input[i + 1] == '/')) {
                    break;
                }
                ++i;
            }
            out.push_back({TokKind::Bare, std::string(input.substr(start, i - start)), line});
            break;
        }
        }
    }
    return true;
}

class Parser {
public:
    explicit Parser(const std::vector<Token>& toks) : toks_(toks) {}

    bool parse_root_object(JsonVal& out, std::string* err) {
        out.type = JsonVal::Type::Object;
        if (pos_ < toks_.size() && toks_[pos_].kind == TokKind::LBrace) {
            ++pos_;
            return parse_object_body(out, true, err);
        }
        return parse_object_body(out, false, err);
    }

private:
    const std::vector<Token>& toks_;
    size_t pos_ = 0;

    void skip_commas() {
        while (pos_ < toks_.size() && toks_[pos_].kind == TokKind::Comma) ++pos_;
    }

    bool parse_value(JsonVal& out, std::string* err) {
        if (pos_ >= toks_.size()) {
            if (err) *err = "Unexpected EOF while expecting value";
            return false;
        }
        const Token& t = toks_[pos_];
        if (t.kind == TokKind::LBrace) {
            ++pos_;
            out = JsonVal{};
            out.type = JsonVal::Type::Object;
            return parse_object_body(out, true, err);
        }
        if (t.kind == TokKind::LBracket) {
            ++pos_;
            out = JsonVal{};
            out.type = JsonVal::Type::Array;
            return parse_array_body(out, err);
        }
        if (t.kind == TokKind::String) {
            out = JsonVal{};
            out.type = JsonVal::Type::String;
            out.str = t.text;
            ++pos_;
            return true;
        }
        if (t.kind == TokKind::Bare) {
            ++pos_;
            out = JsonVal{};
            if (t.text == "true") {
                out.type = JsonVal::Type::Bool;
                out.boolean = true;
                out.str = "true";
            } else if (t.text == "false") {
                out.type = JsonVal::Type::Bool;
                out.boolean = false;
                out.str = "false";
            } else if (t.text == "null") {
                out.type = JsonVal::Type::Null;
                out.str = "null";
            } else {
                char* endp = nullptr;
                const double v = std::strtod(t.text.c_str(), &endp);
                if (endp == t.text.c_str() || *endp != '\0' || !std::isfinite(v)) {
                    if (err) *err = "Invalid token '" + t.text + "' at line " + std::to_string(t.line);
                    return false;
                }
                out.type = JsonVal::Type::Number;
                out.num = v;
                out.str = t.text;
            }
            return true;
        }
        if (err) *err = "Unexpected token '" + t.text + "' at line " + std::to_string(t.line);
        return false;
    }

    bool parse_object_body(JsonVal& out, bool expect_rbrace, std::string* err) {
        while (pos_ < toks_.size()) {
            skip_commas();
            if (pos_ >= toks_.size()) {
                if (expect_rbrace) {
                    if (err) *err = "Expected '}' before EOF";
                    return false;
                }
                return true;
            }
            if (toks_[pos_].kind == TokKind::RBrace) {
                if (!expect_rbrace) {
                    if (err) *err = "Unexpected '}' at line " + std::to_string(toks_[pos_].line);
                    return false;
                }
                ++pos_;
                return true;
            }
            if (toks_[pos_].kind != TokKind::String) {
                if (err) *err = "Expected string key at line " + std::to_string(toks_[pos_].line);
                return false;
            }
            std::string key = toks_[pos_].text;
            ++pos_;
            if (pos_ >= toks_.size() || toks_[pos_].kind != TokKind::Colon) {
                if (err) *err = "Expected ':' after key '" + key + "'";
                return false;
            }
            ++pos_;
            JsonVal val{};
            if (!parse_value(val, err)) return false;
            out.obj.emplace_back(std::move(key), std::move(val));
        }
        if (expect_rbrace) {
            if (err) *err = "Unclosed '{'";
            return false;
        }
        return true;
    }

    bool parse_array_body(JsonVal& out, std::string* err) {
        while (pos_ < toks_.size()) {
            skip_commas();
            if (pos_ >= toks_.size()) {
                if (err) *err = "Expected ']' before EOF";
                return false;
            }
            if (toks_[pos_].kind == TokKind::RBracket) {
                ++pos_;
                return true;
            }
            JsonVal val{};
            if (!parse_value(val, err)) return false;
            out.arr.push_back(std::move(val));
        }
        if (err) *err = "Unclosed '['";
        return false;
    }
};

std::string escape_json_str(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default: out.push_back(c); break;
        }
    }
    return out;
}

std::string dump_raw_json(const JsonVal& v, int indent = 0) {
    std::string pad(size_t(indent), ' ');
    switch (v.type) {
    case JsonVal::Type::Null: return "null";
    case JsonVal::Type::Bool: return v.boolean ? "true" : "false";
    case JsonVal::Type::Number: return v.str;
    case JsonVal::Type::String: return "\"" + escape_json_str(v.str) + "\"";
    case JsonVal::Type::Array: {
        std::string s = "[\n";
        for (size_t i = 0; i < v.arr.size(); ++i) {
            s += pad + "  " + dump_raw_json(v.arr[i], indent + 2) +
                 (i + 1u < v.arr.size() ? ",\n" : "\n");
        }
        s += pad + "]";
        return s;
    }
    case JsonVal::Type::Object: {
        std::string s = "{\n";
        size_t oi = 0;
        for (const auto& [k, val] : v.obj) {
            s += pad + "  \"" + escape_json_str(k) + "\": " + dump_raw_json(val, indent + 2) +
                 (++oi < v.obj.size() ? ",\n" : "\n");
        }
        s += pad + "}";
        return s;
    }
    }
    return "null";
}

bool parse_float_str(std::string_view s, float* out) {
    if (s.empty()) return false;
    std::string tmp(s);
    char* endp = nullptr;
    const double v = std::strtod(tmp.c_str(), &endp);
    if (endp == tmp.c_str() || !std::isfinite(v)) return false;
    *out = static_cast<float>(v);
    return true;
}

bool parse_int_str(std::string_view s, int32_t* out) {
    if (s.empty()) return false;
    std::string tmp(s);
    char* endp = nullptr;
    const long v = std::strtol(tmp.c_str(), &endp, 10);
    if (endp == tmp.c_str()) return false;
    *out = static_cast<int32_t>(v);
    return true;
}

template <size_t N>
bool parse_float_list(const JsonVal& v, std::array<float, N>& out) {
    if (v.type == JsonVal::Type::Array && v.arr.size() == N) {
        for (size_t i = 0; i < N; ++i) {
            if (v.arr[i].type == JsonVal::Type::Number) {
                out[i] = static_cast<float>(v.arr[i].num);
            } else if (!parse_float_str(v.arr[i].str, &out[i])) {
                return false;
            }
        }
        return true;
    }
    if (v.type == JsonVal::Type::String) {
        std::istringstream iss(v.str);
        for (size_t i = 0; i < N; ++i) {
            double val = 0.0;
            if (!(iss >> val) || !std::isfinite(val)) return false;
            out[i] = static_cast<float>(val);
        }
        return true;
    }
    return false;
}

bool parse_rgb_val(const JsonVal& v, std::array<uint8_t, 3>& out) {
    std::array<float, 3> f{};
    if (!parse_float_list<3>(v, f)) return false;
    for (int i = 0; i < 3; ++i) {
        const float cl = std::clamp(std::round(f[i]), 0.0f, 255.0f);
        out[i] = static_cast<uint8_t>(cl);
    }
    return true;
}

bool as_float(const JsonVal& v, float* out) {
    if (v.type == JsonVal::Type::Number) {
        if (!std::isfinite(v.num)) return false;
        *out = static_cast<float>(v.num);
        return true;
    }
    if (v.type == JsonVal::Type::String) {
        return parse_float_str(v.str, out);
    }
    return false;
}

bool as_int(const JsonVal& v, int32_t* out) {
    if (v.type == JsonVal::Type::Number) {
        *out = static_cast<int32_t>(std::llround(v.num));
        return true;
    }
    if (v.type == JsonVal::Type::String) {
        return parse_int_str(v.str, out);
    }
    if (v.type == JsonVal::Type::Bool) {
        *out = v.boolean ? 1 : 0;
        return true;
    }
    return false;
}

std::string as_string(const JsonVal& v) {
    if (v.type == JsonVal::Type::String || v.type == JsonVal::Type::Number) return v.str;
    if (v.type == JsonVal::Type::Bool) return v.boolean ? "1" : "0";
    return dump_raw_json(v);
}

std::string fmt_float(float v) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.6g", static_cast<double>(v));
    return buf;
}

std::string fmt_float_2(float v) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.2f", static_cast<double>(v));
    return buf;
}

template <size_t N>
std::string fmt_vec(const std::array<float, N>& a) {
    std::string out;
    for (size_t i = 0; i < N; ++i) {
        if (i > 0) out.push_back(' ');
        out += fmt_float(a[i]);
    }
    return out;
}

bool parse_array_json(const JsonVal& v, ArraySpec& a) {
    if (v.type != JsonVal::Type::Object) return false;
    a = {};
    for (const auto& [k, val] : v.obj) {
        int32_t iv = 0;
        if (k == "enabled" && as_int(val, &iv)) a.enabled = (iv != 0);
        else if (k == "mode") {
            const std::string m = as_string(val);
            if (m == "grid3d") a.mode = ArrayMode::Grid3D;
            else if (m == "radial") a.mode = ArrayMode::Radial;
            else if (m == "path") a.mode = ArrayMode::Path;
            else a.mode = ArrayMode::None;
        } else if (k == "count") {
            std::array<float, 3> fc{1, 1, 1};
            if (parse_float_list<3>(val, fc)) {
                for (int i = 0; i < 3; ++i) a.count[i] = static_cast<uint32_t>(std::clamp(int32_t(std::llround(fc[i])), 1, int32_t(kMaxArrayInstancesPerNode)));
            }
        } else if (k == "spacing") parse_float_list<3>(val, a.spacing_mm);
        else if (k == "centered" && as_int(val, &iv)) a.centered = (iv != 0);
        else if (k == "local" && as_int(val, &iv)) a.local_space = (iv != 0);
        else if (k == "vec" && as_int(val, &iv)) a.vector_step = (iv != 0);
        else if (k == "r_axis" && as_int(val, &iv)) a.radial_axis = static_cast<uint8_t>(std::clamp(iv, 0, 2));
        else if (k == "r_count" && as_int(val, &iv)) a.radial_count = static_cast<uint32_t>(std::clamp(iv, 1, int32_t(kMaxArrayInstancesPerNode)));
        else if (k == "r_rad") as_float(val, &a.radial_radius_mm);
        else if (k == "r_start") as_float(val, &a.radial_start_deg);
        else if (k == "r_arc") as_float(val, &a.radial_arc_deg);
        else if (k == "r_axial") as_float(val, &a.radial_axial_step_mm);
        else if (k == "r_align" && as_int(val, &iv)) a.radial_align_tangent = (iv != 0);
        else if (k == "p_obj" && as_int(val, &iv)) a.path_object_id = static_cast<uint32_t>(std::max(0, iv));
        else if (k == "p_op" && as_int(val, &iv)) a.path_op_id = static_cast<uint32_t>(std::max(0, iv));
        else if (k == "p_count" && as_int(val, &iv)) a.path_count = static_cast<uint32_t>(std::clamp(iv, 1, int32_t(kMaxArrayInstancesPerNode)));
        else if (k == "p_step") as_float(val, &a.path_spacing_mm);
        else if (k == "p_u0") as_float(val, &a.path_start_u);
        else if (k == "p_u1") as_float(val, &a.path_end_u);
        else if (k == "p_align" && as_int(val, &iv)) a.path_align_tangent = (iv != 0);
        else if (k == "p_twist") as_float(val, &a.path_twist_deg);
        else if (k == "p_closed" && as_int(val, &iv)) a.path_closed = (iv != 0);
        else if (k == "b_op" && as_int(val, &iv)) a.blend_op = static_cast<ArrayBlendOp>(std::clamp(iv, 0, 4));
        else if (k == "b_k") as_float(val, &a.blend_k_mm);
        else if (k == "step_s") as_float(val, &a.per_step_scale);
    }
    return true;
}

void write_array_json(std::string& out, const ArraySpec& a) {
    const char* mstr = (a.mode == ArrayMode::Grid3D) ? "grid3d"
                     : (a.mode == ArrayMode::Radial ? "radial"
                     : (a.mode == ArrayMode::Path ? "path" : "none"));
    out += ", \"array\": {\"enabled\": " + std::to_string(a.enabled ? 1 : 0) +
           ", \"mode\": \"" + std::string(mstr) + "\"" +
           ", \"count\": \"" + std::to_string(a.count[0]) + " " + std::to_string(a.count[1]) + " " + std::to_string(a.count[2]) + "\"" +
           ", \"spacing\": \"" + fmt_vec<3>(a.spacing_mm) + "\"" +
           ", \"centered\": " + std::to_string(a.centered ? 1 : 0) +
           ", \"local\": " + std::to_string(a.local_space ? 1 : 0) +
           ", \"vec\": " + std::to_string(a.vector_step ? 1 : 0) +
           ", \"r_axis\": " + std::to_string(a.radial_axis) +
           ", \"r_count\": " + std::to_string(a.radial_count) +
           ", \"r_rad\": " + fmt_float(a.radial_radius_mm) +
           ", \"r_start\": " + fmt_float(a.radial_start_deg) +
           ", \"r_arc\": " + fmt_float(a.radial_arc_deg) +
           ", \"r_axial\": " + fmt_float(a.radial_axial_step_mm) +
           ", \"r_align\": " + std::to_string(a.radial_align_tangent ? 1 : 0) +
           ", \"p_obj\": " + std::to_string(a.path_object_id) +
           ", \"p_op\": " + std::to_string(a.path_op_id) +
           ", \"p_count\": " + std::to_string(a.path_count) +
           ", \"p_step\": " + fmt_float(a.path_spacing_mm) +
           ", \"p_u0\": " + fmt_float(a.path_start_u) +
           ", \"p_u1\": " + fmt_float(a.path_end_u) +
           ", \"p_align\": " + std::to_string(a.path_align_tangent ? 1 : 0) +
           ", \"p_twist\": " + fmt_float(a.path_twist_deg) +
           ", \"p_closed\": " + std::to_string(a.path_closed ? 1 : 0) +
           ", \"b_op\": " + std::to_string(static_cast<int>(a.blend_op)) +
           ", \"b_k\": " + fmt_float(a.blend_k_mm) +
           ", \"step_s\": " + fmt_float(a.per_step_scale) + "}";
}

bool parse_curve_json(const JsonVal& v, CsgOpNode& n) {
    if (v.type != JsonVal::Type::Object) return false;
    for (const auto& [k, val] : v.obj) {
        int32_t iv = 0;
        if (k == "is_3d" && as_int(val, &iv)) n.curve_is_3d = (iv != 0);
        else if (k == "mode" && as_int(val, &iv)) n.curve_mode = static_cast<CurveInterpMode>(std::clamp(iv, 0, 3));
        else if (k == "fillet") as_float(val, &n.pipe_fillet_mm);
        else if (k == "size_mode" && as_int(val, &iv)) n.tube_size_mode = static_cast<TubeSizeMode>(std::clamp(iv, 0, 2));
        else if (k == "section" && as_int(val, &iv)) n.tube_section = static_cast<TubeSectionKind>(std::clamp(iv, 0, 4));
        else if (k == "aspect") as_float(val, &n.tube_section_aspect);
        else if (k == "cap0" && as_int(val, &iv)) n.tube_cap_start = static_cast<uint8_t>(std::clamp(iv, 0, 1));
        else if (k == "cap1" && as_int(val, &iv)) n.tube_cap_end = static_cast<uint8_t>(std::clamp(iv, 0, 1));
        else if (k == "taper0") as_float(val, &n.tube_profile.taper_start);
        else if (k == "taper1") as_float(val, &n.tube_profile.taper_end);
        else if (k == "tlen0") as_float(val, &n.tube_profile.taper_len_start_u);
        else if (k == "tlen1") as_float(val, &n.tube_profile.taper_len_end_u);
        else if (k == "b_amp") as_float(val, &n.tube_profile.bulge_amp_mm);
        else if (k == "b_pos") as_float(val, &n.tube_profile.bulge_pos_u);
        else if (k == "b_w") as_float(val, &n.tube_profile.bulge_width_u);
        else if (k == "rib_on" && as_int(val, &iv)) n.tube_corrugation.enabled = (iv != 0);
        else if (k == "rib_st" && as_int(val, &iv)) n.tube_corrugation.style = static_cast<TubeRibStyle>(std::clamp(iv, 0, 3));
        else if (k == "rib_p") as_float(val, &n.tube_corrugation.period_mm);
        else if (k == "rib_a") as_float(val, &n.tube_corrugation.amp_mm);
        else if (k == "rib_d") as_float(val, &n.tube_corrugation.crest_duty);
        else if (k == "rib_sj" && as_int(val, &iv)) n.tube_corrugation.smooth_joints = (iv != 0);
        else if (k == "rib_ph") as_float(val, &n.tube_corrugation.phase_rad);
        else if (k == "sec_sides" && as_int(val, &iv)) n.tube_section_sides = static_cast<uint8_t>(std::clamp(iv, 3, 64));
        else if (k == "sec_round") as_float(val, &n.tube_section_round);
        else if (k == "sec_wall") as_float(val, &n.tube_section_wall_mm);
        else if (k == "t_struct" && as_int(val, &iv)) n.tube_struct_mode = static_cast<TubeStructMode>(std::clamp(iv, 0, 3));
        else if (k == "coil_p") as_float(val, &n.tube_coil_pitch_mm);
        else if (k == "coil_r") as_float(val, &n.tube_coil_wire_r_mm);
        else if (k == "coil_flat" && as_int(val, &iv)) n.tube_coil_flat_ends = (iv != 0);
        else if (k == "bnd_n" && as_int(val, &iv)) n.tube_bundle_count = static_cast<uint8_t>(std::clamp(iv, 2, 24));
        else if (k == "bnd_lay" && as_int(val, &iv)) n.tube_bundle_layout = static_cast<uint8_t>(std::clamp(iv, 0, 2));
        else if (k == "bnd_tw") as_float(val, &n.tube_bundle_twist_mm);
        else if (k == "bnd_gap") as_float(val, &n.tube_bundle_gap_mm);
        else if (k == "bnd_stw") as_float(val, &n.tube_bundle_sub_twist_mm);
        else if (k == "bnd_sgap") as_float(val, &n.tube_bundle_sub_gap_mm);
        else if (k == "p_jnt" && as_int(val, &iv)) n.pipe_joint_kind = static_cast<PipeJointKind>(std::clamp(iv, 0, 6));
        else if (k == "p_auto" && as_int(val, &iv)) n.pipe_auto_joints = (iv != 0);
        else if (k == "p_jsc") as_float(val, &n.pipe_joint_scale);
        else if (k == "p_jmat" && as_int(val, &iv)) n.pipe_joint_material = iv;
        else if (k == "sec_v" && val.type == JsonVal::Type::String) {
            n.tube_section_verts.clear();
            std::istringstream iss(val.str);
            float x = 0.0f, y = 0.0f, vr = 0.0f;
            while (iss >> x >> y >> vr) n.tube_section_verts.push_back({x, y, vr});
        } else if (k == "sec_holes" && val.type == JsonVal::Type::String) {
            n.tube_section_holes.clear();
            size_t pos = 0;
            while (pos <= val.str.size()) {
                size_t semi = val.str.find(';', pos);
                if (semi == std::string::npos) semi = val.str.size();
                std::istringstream iss(val.str.substr(pos, semi - pos));
                std::vector<std::array<float, 3>> loop;
                float x = 0.0f, y = 0.0f, vr = 0.0f;
                while (iss >> x >> y >> vr) loop.push_back({x, y, vr});
                if (loop.size() >= 3u) n.tube_section_holes.push_back(std::move(loop));
                pos = semi + 1u;
            }
        } else if (k == "seg_prof" && val.type == JsonVal::Type::String) {
            n.tube_segment_profile.clear();
            std::istringstream iss(val.str);
            float t = 0.0f, y = 0.0f, vr = 0.0f;
            while (iss >> t >> y >> vr) n.tube_segment_profile.push_back({t, y, vr});
        }
        else if (k == "pts" && val.type == JsonVal::Type::Array) {
            n.curve_points.clear();
            for (const auto& pv : val.arr) {
                if (pv.type != JsonVal::Type::Object) continue;
                CurvePointNode cp{};
                for (const auto& [pk, pval] : pv.obj) {
                    int32_t piv = 0;
                    if (pk == "p") parse_float_list<3>(pval, cp.pos);
                    else if (pk == "r") as_float(pval, &cp.radius_mm);
                    else if (pk == "hh" && as_int(pval, &piv)) cp.has_handles = (piv != 0);
                    else if (pk == "hi") parse_float_list<3>(pval, cp.handle_in);
                    else if (pk == "ho") parse_float_list<3>(pval, cp.handle_out);
                    else if (pk == "sm" && as_int(pval, &piv)) cp.smooth_corner = (piv != 0);
                }
                if (n.curve_points.size() < kMaxCurvePoints) n.curve_points.push_back(cp);
            }
        } else if (k == "fits" && val.type == JsonVal::Type::Array) {
            n.tube_fittings.clear();
            for (const auto& fv : val.arr) {
                if (fv.type != JsonVal::Type::Object) continue;
                TubeFittingSpec tf{};
                for (const auto& [fk, fval] : fv.obj) {
                    int32_t fiv = 0;
                    if (fk == "kind" && as_int(fval, &fiv)) tf.kind = static_cast<TubeFittingKind>(std::clamp(fiv, 0, 5));
                    else if (fk == "u") as_float(fval, &tf.u);
                    else if (fk == "w") as_float(fval, &tf.width_mm);
                    else if (fk == "ra") as_float(fval, &tf.radius_add_mm);
                    else if (fk == "ch") as_float(fval, &tf.chamfer_mm);
                    else if (fk == "mat" && as_int(fval, &fiv)) tf.material_override = fiv;
                }
                n.tube_fittings.push_back(tf);
            }
        } else if (k == "loft" && val.type == JsonVal::Type::Array) {
            n.tube_loft_stations.clear();
            for (const auto& sv : val.arr) {
                if (sv.type != JsonVal::Type::Object) continue;
                TubeLoftStation st{};
                for (const auto& [sk, sval] : sv.obj) {
                    if (sk == "u") as_float(sval, &st.u);
                    else if (sk == "sx") as_float(sval, &st.scale_x);
                    else if (sk == "sy") as_float(sval, &st.scale_y);
                    else if (sk == "roll") as_float(sval, &st.roll_rad);
                    else if (sk == "rnd") as_float(sval, &st.round_v);
                    else if (sk == "v" && sval.type == JsonVal::Type::String) {
                        std::istringstream iss(sval.str);
                        float vx = 0.0f, vy = 0.0f, vr = 0.0f;
                        while (iss >> vx >> vy >> vr) {
                            if (st.verts.size() < kMaxLoftVerts) st.verts.push_back({vx, vy, vr});
                        }
                    }
                }
                if (n.tube_loft_stations.size() < kMaxLoftStations) {
                    n.tube_loft_stations.push_back(std::move(st));
                }
            }
            if (!n.tube_loft_stations.empty()) {
                normalize_loft_stations(n, nullptr);
            }
        }
    }
    return true;
}

bool should_serialize_curve_json(const CsgOpNode& op) noexcept {
    return !op.curve_points.empty() || !op.tube_fittings.empty() || op.tube_corrugation.enabled ||
           op.tube_struct_mode != TubeStructMode::Solid || !op.tube_loft_stations.empty() ||
           op.tube_section_wall_mm > 1e-4f || !op.tube_section_verts.empty() ||
           !op.tube_section_holes.empty() || !op.tube_segment_profile.empty() ||
           std::abs(op.tube_profile.bulge_amp_mm) > 1e-4f || op.tube_profile.taper_len_start_u > 1e-4f ||
           op.tube_profile.taper_len_end_u > 1e-4f || op.tube_section != TubeSectionKind::Circle ||
           !op.curve_is_3d || op.curve_mode != CurveInterpMode::BezierCubic || op.tube_cap_start != 0u ||
           op.tube_cap_end != 0u || op.pipe_auto_joints || op.pipe_joint_kind != PipeJointKind::None ||
           op.tube_bundle_layout >= 2u;
}

void write_curve_body_json(std::string& out, const CsgOpNode& op) {
    out += "{\"is_3d\": " + std::to_string(op.curve_is_3d ? 1 : 0) +
           ", \"mode\": " + std::to_string(static_cast<int>(op.curve_mode)) +
           ", \"fillet\": " + fmt_float(op.pipe_fillet_mm) +
           ", \"size_mode\": " + std::to_string(static_cast<int>(op.tube_size_mode)) +
           ", \"section\": " + std::to_string(static_cast<int>(op.tube_section)) +
           ", \"aspect\": " + fmt_float(op.tube_section_aspect) +
           ", \"cap0\": " + std::to_string(op.tube_cap_start) +
           ", \"cap1\": " + std::to_string(op.tube_cap_end) +
           ", \"taper0\": " + fmt_float(op.tube_profile.taper_start) +
           ", \"taper1\": " + fmt_float(op.tube_profile.taper_end) +
           ", \"tlen0\": " + fmt_float(op.tube_profile.taper_len_start_u) +
           ", \"tlen1\": " + fmt_float(op.tube_profile.taper_len_end_u) +
           ", \"b_amp\": " + fmt_float(op.tube_profile.bulge_amp_mm) +
           ", \"b_pos\": " + fmt_float(op.tube_profile.bulge_pos_u) +
           ", \"b_w\": " + fmt_float(op.tube_profile.bulge_width_u) +
           ", \"rib_on\": " + std::to_string(op.tube_corrugation.enabled ? 1 : 0) +
           ", \"rib_st\": " + std::to_string(static_cast<int>(op.tube_corrugation.style)) +
           ", \"rib_p\": " + fmt_float(op.tube_corrugation.period_mm) +
           ", \"rib_a\": " + fmt_float(op.tube_corrugation.amp_mm) +
           ", \"rib_d\": " + fmt_float(op.tube_corrugation.crest_duty) +
           ", \"rib_sj\": " + std::to_string(op.tube_corrugation.smooth_joints ? 1 : 0) +
           ", \"rib_ph\": " + fmt_float(op.tube_corrugation.phase_rad) +
           ", \"sec_sides\": " + std::to_string(op.tube_section_sides) +
           ", \"sec_round\": " + fmt_float(op.tube_section_round) +
           ", \"sec_wall\": " + fmt_float(op.tube_section_wall_mm) +
           ", \"t_struct\": " + std::to_string(static_cast<int>(op.tube_struct_mode)) +
           ", \"coil_p\": " + fmt_float(op.tube_coil_pitch_mm) +
           ", \"coil_r\": " + fmt_float(op.tube_coil_wire_r_mm) +
           ", \"coil_flat\": " + std::to_string(op.tube_coil_flat_ends ? 1 : 0) +
           ", \"bnd_n\": " + std::to_string(op.tube_bundle_count) +
           ", \"bnd_lay\": " + std::to_string(op.tube_bundle_layout) +
           ", \"bnd_tw\": " + fmt_float(op.tube_bundle_twist_mm) +
           ", \"bnd_gap\": " + fmt_float(op.tube_bundle_gap_mm) +
           ", \"bnd_stw\": " + fmt_float(op.tube_bundle_sub_twist_mm) +
           ", \"bnd_sgap\": " + fmt_float(op.tube_bundle_sub_gap_mm) +
           ", \"p_jnt\": " + std::to_string(static_cast<int>(op.pipe_joint_kind)) +
           ", \"p_auto\": " + std::to_string(op.pipe_auto_joints ? 1 : 0) +
           ", \"p_jsc\": " + fmt_float(op.pipe_joint_scale) +
           ", \"p_jmat\": " + std::to_string(op.pipe_joint_material) +
           [&]() -> std::string {
               if (op.tube_section_verts.empty()) return "";
               std::string s = ", \"sec_v\": \"";
               for (size_t i = 0; i < op.tube_section_verts.size(); ++i) {
                   if (i > 0) s += " ";
                   s += fmt_float(op.tube_section_verts[i][0]) + " " +
                        fmt_float(op.tube_section_verts[i][1]) + " " +
                        fmt_float(op.tube_section_verts[i][2]);
               }
               s += "\"";
               return s;
           }() +
           [&]() -> std::string {
               if (op.tube_section_holes.empty()) return "";
               std::string s = ", \"sec_holes\": \"";
               for (size_t hi = 0; hi < op.tube_section_holes.size(); ++hi) {
                   if (hi > 0) s += ";";
                   const auto& lp = op.tube_section_holes[hi];
                   for (size_t vi = 0; vi < lp.size(); ++vi) {
                       if (vi > 0) s += " ";
                       s += fmt_float(lp[vi][0]) + " " +
                            fmt_float(lp[vi][1]) + " " +
                            fmt_float(lp[vi][2]);
                   }
               }
               s += "\"";
               return s;
           }() +
           [&]() -> std::string {
               if (op.tube_segment_profile.empty()) return "";
               std::string s = ", \"seg_prof\": \"";
               for (size_t i = 0; i < op.tube_segment_profile.size(); ++i) {
                   if (i > 0) s += " ";
                   s += fmt_float(op.tube_segment_profile[i][0]) + " " +
                        fmt_float(op.tube_segment_profile[i][1]) + " " +
                        fmt_float(op.tube_segment_profile[i][2]);
               }
               s += "\"";
               return s;
           }() +
           ", \"pts\": [";
    for (size_t i = 0; i < op.curve_points.size(); ++i) {
        if (i > 0) out += ", ";
        const auto& cp = op.curve_points[i];
        out += "{\"p\": \"" + fmt_vec<3>(cp.pos) + "\", \"r\": " + fmt_float(cp.radius_mm) +
               ", \"hh\": " + std::to_string(cp.has_handles ? 1 : 0) +
               ", \"hi\": \"" + fmt_vec<3>(cp.handle_in) + "\", \"ho\": \"" + fmt_vec<3>(cp.handle_out) +
               "\", \"sm\": " + std::to_string(cp.smooth_corner ? 1 : 0) + "}";
    }
    out += "], \"fits\": [";
    for (size_t i = 0; i < op.tube_fittings.size(); ++i) {
        if (i > 0) out += ", ";
        const auto& tf = op.tube_fittings[i];
        out += "{\"kind\": " + std::to_string(static_cast<int>(tf.kind)) +
               ", \"u\": " + fmt_float(tf.u) + ", \"w\": " + fmt_float(tf.width_mm) +
               ", \"ra\": " + fmt_float(tf.radius_add_mm) + ", \"ch\": " + fmt_float(tf.chamfer_mm) +
               ", \"mat\": " + std::to_string(tf.material_override) + "}";
    }
    if (!op.tube_loft_stations.empty()) {
        out += "], \"loft\": [";
        for (size_t i = 0; i < op.tube_loft_stations.size(); ++i) {
            if (i > 0) out += ", ";
            const auto& st = op.tube_loft_stations[i];
            out += "{\"u\": " + fmt_float(st.u) + ", \"sx\": " + fmt_float(st.scale_x) +
                   ", \"sy\": " + fmt_float(st.scale_y) + ", \"roll\": " + fmt_float(st.roll_rad) +
                   ", \"rnd\": " + fmt_float(st.round_v) + ", \"v\": \"";
            for (size_t vi = 0; vi < st.verts.size(); ++vi) {
                if (vi > 0) out += " ";
                out += fmt_float(st.verts[vi][0]) + " " +
                       fmt_float(st.verts[vi][1]) + " " +
                       fmt_float(st.verts[vi][2]);
            }
            out += "\"}";
        }
    }
    out += "]}";
}

void write_curve_json(std::string& out, const CsgOpNode& op) {
    out += ", \"curve\": ";
    write_curve_body_json(out, op);
}

bool parse_gear_json(const JsonVal& obj, GearParams& g) {
    if (obj.type != JsonVal::Type::Object) return false;
    for (const auto& [k, val] : obj.obj) {
        int32_t iv = 0;
        if (k == "teeth" && as_int(val, &iv)) g.teeth = static_cast<uint8_t>(std::clamp(iv, 4, 96));
        else if (k == "kind" && as_int(val, &iv)) g.kind = static_cast<GearKind>(std::clamp(iv, 0, 3));
        else if (k == "prof" && as_int(val, &iv)) g.profile = static_cast<GearProfile>(std::clamp(iv, 0, 1));
        else if (k == "rp") as_float(val, &g.pitch_radius_mm);
        else if (k == "th") as_float(val, &g.tooth_height_mm);
        else if (k == "pa") as_float(val, &g.pressure_angle_deg);
        else if (k == "bev") as_float(val, &g.bevel_mm);
        else if (k == "hlx") as_float(val, &g.helix_angle_deg);
        else if (k == "bore") as_float(val, &g.bore_radius_mm);
        else if (k == "tr") as_float(val, &g.tooth_round_norm);
        else if (k == "ar") as_float(val, &g.add_ratio);
        else if (k == "thick") as_float(val, &g.thickness_mm);
        else if (k == "hub_on" && as_int(val, &iv)) g.has_hub = (iv != 0);
        else if (k == "hub_r") as_float(val, &g.hub_radius_mm);
        else if (k == "hub_t") as_float(val, &g.hub_thickness_mm);
        else if (k == "kw_w") as_float(val, &g.keyway_width_mm);
        else if (k == "kw_d") as_float(val, &g.keyway_depth_mm);
        else if (k == "web_on" && as_int(val, &iv)) g.has_web_recess = (iv != 0);
        else if (k == "web_in") as_float(val, &g.web_inner_r_mm);
        else if (k == "web_out") as_float(val, &g.web_outer_r_mm);
        else if (k == "web_d") as_float(val, &g.web_depth_mm);
        else if (k == "lh_n" && as_int(val, &iv)) g.lighten_holes = static_cast<uint8_t>(std::clamp(iv, 0, 12));
        else if (k == "lh_r") as_float(val, &g.lighten_hole_r_mm);
        else if (k == "hub_mat" && as_int(val, &iv)) g.hub_material = iv;
    }
    return true;
}

void write_gear_json(std::string& out, const GearParams& g) {
    out += ", \"gear\": {\"teeth\": " + std::to_string(g.teeth) +
           ", \"kind\": " + std::to_string(static_cast<int>(g.kind)) +
           ", \"prof\": " + std::to_string(static_cast<int>(g.profile)) +
           ", \"rp\": " + fmt_float(g.pitch_radius_mm) +
           ", \"th\": " + fmt_float(g.tooth_height_mm) +
           ", \"pa\": " + fmt_float(g.pressure_angle_deg) +
           ", \"bev\": " + fmt_float(g.bevel_mm) +
           ", \"hlx\": " + fmt_float(g.helix_angle_deg) +
           ", \"bore\": " + fmt_float(g.bore_radius_mm) +
           ", \"tr\": " + fmt_float(g.tooth_round_norm) +
           ", \"ar\": " + fmt_float(g.add_ratio) +
           ", \"thick\": " + fmt_float(g.thickness_mm) +
           ", \"hub_on\": " + std::to_string(g.has_hub ? 1 : 0) +
           ", \"hub_r\": " + fmt_float(g.hub_radius_mm) +
           ", \"hub_t\": " + fmt_float(g.hub_thickness_mm) +
           ", \"kw_w\": " + fmt_float(g.keyway_width_mm) +
           ", \"kw_d\": " + fmt_float(g.keyway_depth_mm) +
           ", \"web_on\": " + std::to_string(g.has_web_recess ? 1 : 0) +
           ", \"web_in\": " + fmt_float(g.web_inner_r_mm) +
           ", \"web_out\": " + fmt_float(g.web_outer_r_mm) +
           ", \"web_d\": " + fmt_float(g.web_depth_mm) +
           ", \"lh_n\": " + std::to_string(g.lighten_holes) +
           ", \"lh_r\": " + fmt_float(g.lighten_hole_r_mm) +
           ", \"hub_mat\": " + std::to_string(g.hub_material) + "}";
}

CsgOpNode parse_op_item(const JsonVal& obj, SceneDocument& doc, bool* ok, std::string* err) {
    CsgOpNode node{};
    node.id = doc.allocate_id();
    for (const auto& [k, val] : obj.obj) {
        if (k == "type") node.type = as_string(val);
        else if (k == "subtype") node.subtype = as_string(val);
        else if (k == "op") node.op = as_string(val);
        else if (k == "mode") node.mode = as_string(val);
        else if (k == "name") node.name = as_string(val);
        else if (k == "bone_id") node.bone_id = as_string(val);
        else if (k == "rgb") node.has_rgb = parse_rgb_val(val, node.rgb);
        else if (k == "paint_cut") {
            int32_t pc = 0;
            if (as_int(val, &pc)) {
                node.paint_cut = (pc != 0);
                node.has_paint_cut = true;
            }
        }
        else if (k == "t") {
            if (!parse_float_list<3>(val, node.transform.t)) {
                *ok = false;
                if (err) *err = "Invalid 't' vector in csg op";
                return node;
            }
        } else if (k == "r") {
            if (!parse_float_list<9>(val, node.transform.r)) {
                *ok = false;
                if (err) *err = "Invalid 'r' matrix in csg op";
                return node;
            }
        } else if (k == "s") {
            if (!parse_float_list<3>(val, node.transform.s)) {
                *ok = false;
                if (err) *err = "Invalid 's' scale in csg op";
                return node;
            }
        } else if (k == "blend") {
            node.has_blend = as_float(val, &node.blend);
        } else if (k == "blend_chamfer") {
            int32_t iv = 0;
            if (as_int(val, &iv)) {
                node.blend_chamfer = (iv != 0);
                if (node.blend_chamfer) node.blend_style = 1u;
            }
        } else if (k == "blend_inverted") {
            int32_t iv = 0;
            if (as_int(val, &iv) && iv != 0) {
                node.blend_style = 2u;
                node.blend_chamfer = false;
            }
        } else if (k == "blend_style") {
            int32_t sv = 0;
            if (as_int(val, &sv)) {
                node.blend_style = static_cast<uint8_t>(std::clamp(sv, 0, 2));
                node.blend_chamfer = (node.blend_style == 1u);
            }
        } else if (k == "bevel") {
            node.has_bevel = as_float(val, &node.bevel);
            if (node.has_bevel && !node.has_bevel_pct) node.bevel_in_mm = true;
        } else if (k == "bevel%") {
            node.has_bevel_pct = as_float(val, &node.bevel_pct);
            if (node.has_bevel_pct) node.bevel_in_mm = false;
        } else if (k == "round") {
            node.has_round_v = as_float(val, &node.round_v);
            if (node.has_round_v && !node.has_round_pct) node.round_in_mm = true;
        } else if (k == "round%") {
            node.has_round_pct = as_float(val, &node.round_pct);
            if (node.has_round_pct) node.round_in_mm = false;
        } else if (k == "hole") {
            node.has_hole_v = as_float(val, &node.hole_v);
            if (node.has_hole_v && !node.has_hole_pct) node.hole_in_mm = true;
        } else if (k == "hole%") {
            node.has_hole_pct = as_float(val, &node.hole_pct);
            if (node.has_hole_pct) node.hole_in_mm = false;
        } else if (k == "cone") {
            node.has_cone_v = as_float(val, &node.cone_v);
            if (node.has_cone_v && !node.has_cone_pct) node.cone_in_mm = true;
        } else if (k == "cone%") {
            node.has_cone_pct = as_float(val, &node.cone_pct);
            if (node.has_cone_pct) node.cone_in_mm = false;
        } else if (k == "cone_iso") {
            int32_t ci = 0;
            if (as_int(val, &ci)) node.cone_iso = (ci != 0);
        } else if (k == "shell") {
            node.has_shell_v = as_float(val, &node.shell_v);
            if (node.has_shell_v && !node.has_shell_pct) node.shell_in_mm = true;
        } else if (k == "shell%") {
            node.has_shell_pct = as_float(val, &node.shell_pct);
            if (node.has_shell_pct) node.shell_in_mm = false;
        } else if (k == "star%") {
            node.has_star_pct = as_float(val, &node.star_pct);
        } else if (k == "edge_chamfer%" || k == "chamfer%") {
            node.has_edge_chamfer = as_float(val, &node.edge_chamfer_pct);
            if (node.has_edge_chamfer) node.edge_chamfer_in_mm = false;
        } else if (k == "edge_chamfer") {
            node.has_edge_chamfer = as_float(val, &node.edge_chamfer_pct);
            if (node.has_edge_chamfer) node.edge_chamfer_in_mm = true;
        } else if (k == "top_w%") {
            node.has_top_w = as_float(val, &node.top_w_pct);
        } else if (k == "top_v%") {
            node.has_top_v = as_float(val, &node.top_v_pct);
        } else if (k == "curved") {
            int32_t cv = 0;
            if (as_int(val, &cv)) {
                node.jt_curved = (cv != 0);
                node.has_curved = true;
            }
        } else if (k == "power") {
            node.has_power = as_float(val, &node.power);
        } else if (k == "n") {
            node.has_n_sides = as_int(val, &node.n_sides);
        } else if (k == "half") {
            int32_t hm = 0;
            if (as_int(val, &hm) && hm >= 0) {
                node.half_mask = static_cast<uint32_t>(hm);
                node.has_half = true;
            }
        } else if (k == "m") {
            node.has_m_flag = as_int(val, &node.m_flag);
        } else if (k == "lm") {
            int32_t lm = 0;
            if (as_int(val, &lm) && lm >= 0) {
                node.lm_mask = static_cast<uint32_t>(lm & 7);
                node.has_lm = true;
            }
        } else if (k == "sub_n") {
            int32_t sn = 0;
            if (as_int(val, &sn) && sn >= 0) node.sub_n_raw = static_cast<uint32_t>(sn);
        } else if (k == "closed") {
            int32_t cl = 0;
            if (as_int(val, &cl)) {
                node.closed = (cl != 0);
                node.has_closed = true;
            }
        } else if (k == "children" && val.type == JsonVal::Type::Array) {
            for (const auto& ch : val.arr) {
                if (ch.type != JsonVal::Type::Object) continue;
                node.children.push_back(parse_op_item(ch, doc, ok, err));
                if (!*ok) return node;
            }
        } else if (k == "pts" && val.type == JsonVal::Type::String) {
            std::vector<float> coords;
            const char* p = val.str.c_str();
            while (*p) {
                while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
                if (!*p) break;
                char* endp = nullptr;
                const double dv = std::strtod(p, &endp);
                if (endp == p) break;
                if (std::isfinite(dv)) coords.push_back(static_cast<float>(dv));
                p = endp;
            }
            for (size_t i = 0; i + 3 < coords.size(); i += 4) {
                node.stroke_samples.push_back(StrokeSampleNode{{coords[i], coords[i + 1], coords[i + 2]}, coords[i + 3]});
            }
        } else if (k == "id") {
            int32_t explicit_id = 0;
            if (as_int(val, &explicit_id) && explicit_id > 0) {
                node.id = static_cast<uint32_t>(explicit_id);
                doc.next_node_id = std::max(doc.next_node_id, node.id + 1u);
            }
        } else if (k == "k_count") {
            int32_t kc = 1;
            if (as_int(val, &kc) && kc >= 1) node.k_count = static_cast<uint32_t>(kc);
        } else if (k == "k_axis") {
            int32_t ka = 2;
            if (as_int(val, &ka) && ka >= 0) node.k_axis = static_cast<uint32_t>(ka % 3);
        } else if (k == "k_dihedral") {
            int32_t kd = 0;
            if (as_int(val, &kd)) node.k_dihedral = (kd != 0);
        } else if (k == "slice_enabled") {
            int32_t se = 0;
            if (as_int(val, &se)) node.slice_enabled = (se != 0);
        } else if (k == "slice_normal") {
            parse_float_list<3>(val, node.slice_normal);
        } else if (k == "slice_offset") {
            as_float(val, &node.slice_offset);
        } else if (k == "slice_flip") {
            int32_t sf = 0;
            if (as_int(val, &sf)) node.slice_flip = (sf != 0);
        } else if (k == "paint_opacity") {
            as_float(val, &node.paint_opacity);
        } else if (k == "paint_softness") {
            as_float(val, &node.paint_softness);
        } else if (k == "paint_rough") {
            as_float(val, &node.paint_rough);
        } else if (k == "paint_metal") {
            as_float(val, &node.paint_metal);
        } else if (k == "has_paint_pbr") {
            int32_t hp = 0;
            if (as_int(val, &hp)) node.has_paint_pbr = (hp != 0);
        } else if (k == "array" && val.type == JsonVal::Type::Object) {
            node.has_array = parse_array_json(val, node.array);
        } else if (k == "curve" && val.type == JsonVal::Type::Object) {
            parse_curve_json(val, node);
        } else if (k == "gear" && val.type == JsonVal::Type::Object) {
            parse_gear_json(val, node.gear);
        } else if (k == "y_mid") {
            as_float(val, &node.rhombus_y_mid);
        } else {
            const bool complex = (val.type == JsonVal::Type::Array || val.type == JsonVal::Type::Object);
            node.extra_fields.push_back({k, complex ? dump_raw_json(val, 4) : as_string(val), complex});
        }
    }
    if (node.type == "bezier" && node.curve_points.empty() && node.op != "revolve") {
        populate_curve_points_from_extra_fields(node);
    } else if (node.type == "jt" && std::abs(node.rhombus_y_mid) < 1e-6f) {
        for (const auto& ef : node.extra_fields) {
            if (ef.key == "line_t" && !ef.value.empty()) {
                char* endp = nullptr;
                const double lt = std::strtod(ef.value.c_str(), &endp);
                if (endp != ef.value.c_str() && std::isfinite(lt)) {
                    node.rhombus_y_mid = static_cast<float>(std::clamp(lt, -0.92, 0.92)) * node.transform.s[1];
                }
                break;
            }
        }
    }
    return node;
}

bool consume_csg_sequence(const std::vector<JsonVal>& arr, size_t& idx, uint32_t count_limit, bool unlimited,
                          SceneDocument& doc, std::vector<CsgOpNode>& out_nodes, std::string* err) {
    uint32_t consumed = 0;
    while (idx < arr.size() && (unlimited || consumed < count_limit)) {
        const JsonVal& item = arr[idx++];
        if (item.type != JsonVal::Type::Object) {
            if (err) *err = "Expected object inside csg group array";
            return false;
        }
        bool ok = true;
        CsgOpNode node = parse_op_item(item, doc, &ok, err);
        if (!ok) return false;
        if (node.type == "group" && node.children.empty() && node.sub_n_raw > 0u) {
            if (!consume_csg_sequence(arr, idx, node.sub_n_raw, false, doc, node.children, err)) {
                return false;
            }
        }
        out_nodes.push_back(std::move(node));
        ++consumed;
    }
    if (!unlimited && consumed < count_limit) {
        if (err) *err = "Group sub_n exceeded remaining items in csg list";
        return false;
    }
    return true;
}

bool is_empty_ui_csg_folder(const CsgOpNode& n) noexcept {
    return n.type == "group" && n.children.empty() && n.sub_n_raw == 0u;
}

void flatten_csg_for_mcsg(const std::vector<CsgOpNode>& nodes, std::vector<const CsgOpNode*>& out) {
    for (const auto& n : nodes) {
        if (is_empty_ui_csg_folder(n)) continue;
        out.push_back(&n);
        if (!n.children.empty()) {
            flatten_csg_for_mcsg(n.children, out);
        }
    }
}

uint32_t count_subtree_nodes(const std::vector<CsgOpNode>& nodes) {
    uint32_t c = 0;
    for (const auto& n : nodes) {
        if (is_empty_ui_csg_folder(n)) continue;
        c += 1u + count_subtree_nodes(n.children);
    }
    return c;
}

bool is_identity_r(const std::array<float, 9>& r) {
    constexpr std::array<float, 9> id{1, 0, 0, 0, 1, 0, 0, 0, 1};
    for (int i = 0; i < 9; ++i) {
        if (std::abs(r[i] - id[i]) > 1e-6f) return false;
    }
    return true;
}

void write_mcsg_op(std::string& s, const CsgOpNode& op) {
    s += "  {\r\n";
    s += "    \"type\": \"" + escape_json_str(op.type) + "\"\r\n";
    if (!op.subtype.empty()) s += "    \"subtype\": \"" + escape_json_str(op.subtype) + "\"\r\n";
    if (!op.op.empty()) s += "    \"op\": \"" + escape_json_str(op.op) + "\"\r\n";
    if (!op.mode.empty()) s += "    \"mode\": \"" + escape_json_str(op.mode) + "\"\r\n";
    if (!op.name.empty()) s += "    \"name\": \"" + escape_json_str(op.name) + "\"\r\n";
    if (op.has_rgb) {
        s += "    \"rgb\": \"" + std::to_string(op.rgb[0]) + " " + std::to_string(op.rgb[1]) + " " + std::to_string(op.rgb[2]) + "\"\r\n";
    }
    if (op.has_paint_cut) {
        s += "    \"paint_cut\": \"" + std::string(op.paint_cut ? "1" : "0") + "\"\r\n";
    }
    if (op.type == "group") {
        const uint32_t sub_cnt = !op.children.empty() ? count_subtree_nodes(op.children) : op.sub_n_raw;
        s += "    \"sub_n\": \"" + std::to_string(sub_cnt) + "\"\r\n";
    }
    if (op.has_closed) s += "    \"closed\": \"" + std::string(op.closed ? "1" : "0") + "\"\r\n";
    if (op.has_half) s += "    \"half\": \"" + std::to_string(op.half_mask) + "\"\r\n";
    if (op.has_blend) s += "    \"blend\": \"" + fmt_float_2(op.blend) + "\"\r\n";
    if (op.blend_style == 2u) s += "    \"blend_inverted\": \"1\"\r\n";
    else if (op.blend_chamfer || op.blend_style == 1u) s += "    \"blend_chamfer\": \"1\"\r\n";
    if (op.has_hole_pct) s += "    \"hole%\": \"" + fmt_float(op.hole_pct) + "\"\r\n";
    if (op.has_hole_v) s += "    \"hole\": \"" + fmt_float(op.hole_v) + "\"\r\n";
    if (op.has_bevel_pct) s += "    \"bevel%\": \"" + fmt_float(op.bevel_pct) + "\"\r\n";
    if (op.has_bevel) s += "    \"bevel\": \"" + fmt_float(op.bevel) + "\"\r\n";
    if (op.has_round_pct) s += "    \"round%\": \"" + fmt_float(op.round_pct) + "\"\r\n";
    if (op.has_round_v) s += "    \"round\": \"" + fmt_float(op.round_v) + "\"\r\n";
    if (op.has_cone_pct) s += "    \"cone%\": \"" + fmt_float(op.cone_pct) + "\"\r\n";
    if (op.has_cone_v) s += "    \"cone\": \"" + fmt_float(op.cone_v) + "\"\r\n";
    if (op.cone_iso) s += "    \"cone_iso\": \"1\"\r\n";
    if (op.has_shell_pct) s += "    \"shell%\": \"" + fmt_float(op.shell_pct) + "\"\r\n";
    if (op.has_shell_v) s += "    \"shell\": \"" + fmt_float(op.shell_v) + "\"\r\n";
    if (op.has_star_pct) s += "    \"star%\": \"" + fmt_float(op.star_pct) + "\"\r\n";
    if (op.has_edge_chamfer) {
        s += std::string("    \"") + (op.edge_chamfer_in_mm ? "edge_chamfer" : "edge_chamfer%") +
             "\": \"" + fmt_float(op.edge_chamfer_pct) + "\"\r\n";
    }
    if (op.has_top_w) s += "    \"top_w%\": \"" + fmt_float(op.top_w_pct) + "\"\r\n";
    if (op.has_top_v) s += "    \"top_v%\": \"" + fmt_float(op.top_v_pct) + "\"\r\n";
    if (op.has_curved) s += "    \"curved\": \"" + std::string(op.jt_curved ? "1" : "0") + "\"\r\n";
    if (op.has_n_sides) s += "    \"n\": \"" + std::to_string(op.n_sides) + "\"\r\n";
    if (op.has_power) s += "    \"power\": \"" + fmt_float(op.power) + "\"\r\n";
    if (op.has_lm) s += "    \"lm\": \"" + std::to_string(op.lm_mask & 7u) + "\"\r\n";
    if (op.k_count > 1u || op.k_dihedral) {
        s += "    \"k_count\": \"" + std::to_string(op.k_count) + "\"\r\n";
        s += "    \"k_axis\": \"" + std::to_string(op.k_axis % 3u) + "\"\r\n";
        if (op.k_dihedral) s += "    \"k_dihedral\": \"1\"\r\n";
    }
    if (op.slice_enabled) {
        s += "    \"slice_enabled\": \"1\"\r\n";
        s += "    \"slice_normal\": \"" + fmt_vec<3>(op.slice_normal) + "\"\r\n";
        s += "    \"slice_offset\": \"" + fmt_float(op.slice_offset) + "\"\r\n";
        if (op.slice_flip) s += "    \"slice_flip\": \"1\"\r\n";
    }
    if (op.type == "paint" || op.mode == "paint" || op.has_paint_pbr) {
        s += "    \"paint_opacity\": \"" + fmt_float(op.paint_opacity) + "\"\r\n";
        s += "    \"paint_softness\": \"" + fmt_float(op.paint_softness) + "\"\r\n";
        s += "    \"paint_rough\": \"" + fmt_float(op.paint_rough) + "\"\r\n";
        s += "    \"paint_metal\": \"" + fmt_float(op.paint_metal) + "\"\r\n";
        if (op.has_paint_pbr) s += "    \"has_paint_pbr\": \"1\"\r\n";
    }
    for (const auto& ef : op.extra_fields) {
        if (ef.is_array_or_object) {
            s += "    \"" + escape_json_str(ef.key) + "\": " + ef.value + "\r\n";
        } else {
            s += "    \"" + escape_json_str(ef.key) + "\": \"" + escape_json_str(ef.value) + "\"\r\n";
        }
    }
    if (!is_identity_r(op.transform.r)) {
        s += "    \"r\": \"" + fmt_vec<9>(op.transform.r) + "\"\r\n";
    }
    s += "    \"t\": \"" + fmt_vec<3>(op.transform.t) + "\"\r\n";
    s += "    \"s\": \"" + fmt_vec<3>(op.transform.s) + "\"\r\n";
    if (op.has_m_flag) {
        s += "    \"m\": \"" + std::to_string(op.m_flag) + "\"\r\n";
    }
    if (!op.stroke_samples.empty()) {
        std::string pts;
        for (size_t i = 0; i < op.stroke_samples.size(); ++i) {
            if (i > 0) pts += " ";
            pts += fmt_float(op.stroke_samples[i].p[0]) + " " + fmt_float(op.stroke_samples[i].p[1]) + " "
                 + fmt_float(op.stroke_samples[i].p[2]) + " " + fmt_float(op.stroke_samples[i].r);
        }
        s += "    \"pts\": \"" + pts + "\"\r\n";
    }
    if (should_serialize_curve_json(op)) {
        const bool legacy_bezier_only = (op.type == "bezier" && op.tube_struct_mode == TubeStructMode::Solid &&
                                         op.tube_loft_stations.empty() && op.tube_fittings.empty());
        if (!legacy_bezier_only) {
            s += "    \"curve\": ";
            write_curve_body_json(s, op);
            s += "\r\n";
        }
    }
    s += "  }\r\n";
}

bool validate_op_recursive(const CsgOpNode& op, std::unordered_set<uint32_t>& seen_ids, std::string* err) {
    if (op.id == 0 || !seen_ids.insert(op.id).second) {
        if (err) *err = "Duplicate or zero CsgOpNode id";
        return false;
    }
    for (float v : op.transform.t) {
        if (!std::isfinite(v)) {
            if (err) *err = "Non-finite op translation";
            return false;
        }
    }
    for (float v : op.transform.r) {
        if (!std::isfinite(v)) {
            if (err) *err = "Non-finite op rotation";
            return false;
        }
    }
    for (float v : op.transform.s) {
        if (!std::isfinite(v) || v <= 0.0f) {
            if (err) *err = "Op scale must be finite and positive";
            return false;
        }
    }
    if (!std::isfinite(op.blend) || op.blend < 0.0f) {
        if (err) *err = "Op blend must be finite and non-negative";
        return false;
    }
    for (const auto& ch : op.children) {
        if (!validate_op_recursive(ch, seen_ids, err)) return false;
    }
    return true;
}

} // namespace

bool validate_scene_document(const SceneDocument& doc, std::string* out_error) {
    std::unordered_set<uint32_t> group_cids;
    std::unordered_set<uint32_t> node_ids;

    for (const auto& m : doc.materials) {
        if (!std::isfinite(m.ior) || !std::isfinite(m.rough) ||
            !std::isfinite(m.metal) || !std::isfinite(m.emit) ||
            !std::isfinite(m.coat_weight) || !std::isfinite(m.coat_rough) ||
            !std::isfinite(m.sss_radius) || !std::isfinite(m.proc_scale) ||
            !std::isfinite(m.proc_strength) || !std::isfinite(m.proc_detail) ||
            !std::isfinite(m.bump_strength) || !std::isfinite(m.edge_wear) ||
            !std::isfinite(m.cavity_strength) || !std::isfinite(m.sec_rough_delta) ||
            !std::isfinite(m.spec_tint) || !std::isfinite(m.proc_warp) ||
            !std::isfinite(m.albedo_override)) {
            if (out_error) *out_error = "Material contains non-finite value";
            return false;
        }
    }
    for (const auto& g : doc.groups) {
        if (g.id == 0 || !node_ids.insert(g.id).second) {
            if (out_error) *out_error = "Duplicate or zero GroupDef id";
            return false;
        }
        if (!group_cids.insert(g.cid).second) {
            if (out_error) *out_error = "Duplicate GroupDef cid=" + std::to_string(g.cid);
            return false;
        }
        for (const auto& op : g.ops) {
            if (!validate_op_recursive(op, node_ids, out_error)) return false;
        }
    }
    std::unordered_map<uint32_t, const ObjectNode*> obj_by_id;
    obj_by_id.reserve(doc.objects.size());
    for (const auto& o : doc.objects) {
        if (o.id == 0 || !node_ids.insert(o.id).second) {
            if (out_error) *out_error = "Duplicate or zero ObjectNode id";
            return false;
        }
        obj_by_id[o.id] = &o;
        if (!o.is_folder() && !group_cids.contains(o.cid)) {
            if (out_error) *out_error = "ObjectNode '" + o.name + "' references missing cid=" + std::to_string(o.cid);
            return false;
        }
        for (float v : o.transform.t) if (!std::isfinite(v)) { if (out_error) *out_error = "Non-finite obj t"; return false; }
        for (float v : o.transform.r) if (!std::isfinite(v)) { if (out_error) *out_error = "Non-finite obj r"; return false; }
        for (float v : o.transform.s) if (!std::isfinite(v) || v <= 0.0f) { if (out_error) *out_error = "Invalid obj scale"; return false; }
        for (float v : o.pivot_t) if (!std::isfinite(v)) { if (out_error) *out_error = "Non-finite obj pivot_t"; return false; }
        for (float v : o.pivot_r) if (!std::isfinite(v)) { if (out_error) *out_error = "Non-finite obj pivot_r"; return false; }
    }
    for (const auto& o : doc.objects) {
        if (o.parent_id == 0u) continue;
        std::unordered_set<uint32_t> seen;
        seen.insert(o.id);
        uint32_t cur_pid = o.parent_id;
        while (cur_pid != 0u) {
            auto it = obj_by_id.find(cur_pid);
            if (it == obj_by_id.end()) {
                if (out_error) *out_error = "ObjectNode '" + o.name + "' references missing parent_id=" + std::to_string(cur_pid);
                return false;
            }
            if (!it->second->is_folder()) {
                if (out_error) *out_error = "ObjectNode '" + o.name + "' parent_id=" + std::to_string(cur_pid) + " is not a folder";
                return false;
            }
            if (!seen.insert(cur_pid).second) {
                if (out_error) *out_error = "Cycle detected in ObjectNode parent_id chain";
                return false;
            }
            cur_pid = it->second->parent_id;
        }
    }
    return true;
}

CodecResult parse_mcsg_or_sdfdoc(std::string_view text) {
    CodecResult out{};
    std::vector<Token> toks;
    if (!tokenize(text, toks, &out.error)) return out;

    JsonVal root{};
    Parser parser(toks);
    if (!parser.parse_root_object(root, &out.error)) return out;

    SceneDocument doc{};
    doc.z_up_coords = true; // default for MagicaCSG .mcsg; overridden by explicit z_up=false in .sdfdoc
    bool explicit_z_up = false;

    for (const auto& [sec_name, sec_val] : root.obj) {
        if (sec_name == "meta" && sec_val.type == JsonVal::Type::Object) {
            for (const auto& [mk, mv] : sec_val.obj) {
                if (mk == "version") doc.meta_version = as_string(mv);
                else if (mk == "z_up") {
                    int32_t zu = 1;
                    if (as_int(mv, &zu)) {
                        doc.z_up_coords = (zu != 0);
                        explicit_z_up = true;
                    }
                } else {
                    doc.meta_fields.push_back({mk, as_string(mv), false});
                }
            }
        } else if (sec_name == "sdfdoc_version") {
            if (!explicit_z_up) doc.z_up_coords = false;
            doc.meta_version = as_string(sec_val);
        } else if (sec_name == "z_up") {
            int32_t zu = 1;
            if (as_int(sec_val, &zu)) {
                doc.z_up_coords = (zu != 0);
                explicit_z_up = true;
            }
        } else if (sec_name == "render" && sec_val.type == JsonVal::Type::Object) {
            for (const auto& [rk, rv] : sec_val.obj) {
                const bool complex = (rv.type == JsonVal::Type::Array || rv.type == JsonVal::Type::Object);
                doc.render_fields.push_back({rk, complex ? dump_raw_json(rv, 2) : as_string(rv), complex});
            }
        } else if (sec_name == "asset" && sec_val.type == JsonVal::Type::Array) {
            for (const auto& av : sec_val.arr) {
                doc.asset_raw_entries.push_back(dump_raw_json(av, 2));
            }
        } else if (sec_name == "mtl" && sec_val.type == JsonVal::Type::Array) {
            for (const auto& mv : sec_val.arr) {
                if (mv.type != JsonVal::Type::Object) continue;
                MaterialDef md{};
                for (const auto& [mk, mval] : mv.obj) {
                    int iv = 0;
                    if (mk == "ior") as_float(mval, &md.ior);
                    else if (mk == "rough") as_float(mval, &md.rough);
                    else if (mk == "metal") as_float(mval, &md.metal);
                    else if (mk == "emit") as_float(mval, &md.emit);
                    else if (mk == "shader" && as_int(mval, &iv)) md.shader_type = static_cast<uint32_t>(std::max(0, iv));
                    else if (mk == "proc" && as_int(mval, &iv)) md.proc_mode = static_cast<uint32_t>(std::max(0, iv));
                    else if (mk == "mflags" && as_int(mval, &iv)) md.flags = static_cast<uint32_t>(std::max(0, iv));
                    else if (mk == "coat_w") as_float(mval, &md.coat_weight);
                    else if (mk == "coat_r") as_float(mval, &md.coat_rough);
                    else if (mk == "sss") as_float(mval, &md.sss_radius);
                    else if (mk == "proc_scale") as_float(mval, &md.proc_scale);
                    else if (mk == "proc_str") as_float(mval, &md.proc_strength);
                    else if (mk == "proc_det") as_float(mval, &md.proc_detail);
                    else if (mk == "bump") as_float(mval, &md.bump_strength);
                    else if (mk == "wear") as_float(mval, &md.edge_wear);
                    else if (mk == "cav") as_float(mval, &md.cavity_strength);
                    else if (mk == "sec_r_d") as_float(mval, &md.sec_rough_delta);
                    else if (mk == "spec_t") as_float(mval, &md.spec_tint);
                    else if (mk == "proc_warp") as_float(mval, &md.proc_warp);
                    else if (mk == "alb_ov") as_float(mval, &md.albedo_override);
                    else if (mk == "sec_rgb") parse_float_list<3>(mval, md.secondary_rgb);
                    else if (mk == "tint_rgb") parse_float_list<3>(mval, md.tint_rgb);
                    else if (mk == "proc_off") parse_float_list<3>(mval, md.proc_offset);
                    else if (mk == "alb_rgb") parse_float_list<3>(mval, md.albedo_rgb);
                    else if (mk == "name") md.name = as_string(mval);
                    else {
                        const bool complex = (mval.type == JsonVal::Type::Array || mval.type == JsonVal::Type::Object);
                        md.extra_fields.push_back({mk, complex ? dump_raw_json(mval, 2) : as_string(mval), complex});
                    }
                }
                doc.materials.push_back(std::move(md));
            }
        } else if (sec_name == "palette" && sec_val.type == JsonVal::Type::Array) {
            doc.has_palette = true;
            for (size_t pi = 0; pi < sec_val.arr.size() && pi < 256u; ++pi) {
                parse_rgb_val(sec_val.arr[pi], doc.palette[pi]);
            }
        } else if (sec_name == "csg" && sec_val.type == JsonVal::Type::Array) {
            for (size_t gi = 0; gi < sec_val.arr.size(); ++gi) {
                const auto& gval = sec_val.arr[gi];
                GroupDef g{};
                g.id = doc.allocate_id();
                g.cid = static_cast<uint32_t>(gi);
                g.name = "group_" + std::to_string(gi);

                if (gval.type == JsonVal::Type::Array) {
                    size_t idx = 0;
                    if (!consume_csg_sequence(gval.arr, idx, 0u, true, doc, g.ops, &out.error)) {
                        return out;
                    }
                } else if (gval.type == JsonVal::Type::Object) {
                    // .sdfdoc rich GroupDef object
                    for (const auto& [gk, gv] : gval.obj) {
                        if (gk == "id") {
                            int32_t gid = 0;
                            if (as_int(gv, &gid) && gid > 0) {
                                g.id = static_cast<uint32_t>(gid);
                                doc.next_node_id = std::max(doc.next_node_id, g.id + 1u);
                            }
                        } else if (gk == "cid") {
                            int32_t cid = 0;
                            if (as_int(gv, &cid) && cid >= 0) g.cid = static_cast<uint32_t>(cid);
                        } else if (gk == "name") g.name = as_string(gv);
                        else if (gk == "bone_id") g.bone_id = as_string(gv);
                        else if (gk == "ops" && gv.type == JsonVal::Type::Array) {
                            size_t idx = 0;
                            if (!consume_csg_sequence(gv.arr, idx, 0u, true, doc, g.ops, &out.error)) return out;
                        } else {
                            g.extra_fields.push_back({gk, as_string(gv), false});
                        }
                    }
                } else {
                    out.error = "Invalid entry in 'csg' section";
                    return out;
                }
                doc.groups.push_back(std::move(g));
            }
        } else if (sec_name == "object" && sec_val.type == JsonVal::Type::Array) {
            for (const auto& ov : sec_val.arr) {
                if (ov.type != JsonVal::Type::Object) continue;
                ObjectNode o{};
                o.id = doc.allocate_id();
                for (const auto& [ok_k, oval] : ov.obj) {
                    if (ok_k == "id") {
                        int32_t oid = 0;
                        if (as_int(oval, &oid) && oid > 0) {
                            o.id = static_cast<uint32_t>(oid);
                            doc.next_node_id = std::max(doc.next_node_id, o.id + 1u);
                        }
                    } else if (ok_k == "type") o.type = as_string(oval);
                    else if (ok_k == "parent_id") {
                        int32_t pid = 0;
                        if (as_int(oval, &pid) && pid >= 0) o.parent_id = static_cast<uint32_t>(pid);
                    } else if (ok_k == "name") o.name = as_string(oval);
                    else if (ok_k == "bone_id") o.bone_id = as_string(oval);
                    else if (ok_k == "cid") {
                        int32_t cid = 0;
                        if (as_int(oval, &cid) && cid >= 0) o.cid = static_cast<uint32_t>(cid);
                    } else if (ok_k == "res") {
                        int32_t r = 56;
                        if (as_int(oval, &r) && r > 0) o.res = static_cast<uint32_t>(r);
                    } else if (ok_k == "mid") {
                        int32_t m = 0;
                        if (as_int(oval, &m) && m >= 0) o.mid = static_cast<uint32_t>(m);
                    } else if (ok_k == "mid2") {
                        int32_t m = 1;
                        if (as_int(oval, &m) && m >= 0) o.mid2 = static_cast<uint32_t>(m);
                    } else if (ok_k == "visible") {
                        int32_t v = 1;
                        if (as_int(oval, &v)) o.visible = (v != 0);
                    } else if (ok_k == "locked") {
                        int32_t v = 0;
                        if (as_int(oval, &v)) o.locked = (v != 0);
                    } else if (ok_k == "t") {
                        o.has_t = parse_float_list<3>(oval, o.transform.t);
                        if (!o.has_t) { out.error = "Invalid object 't'"; return out; }
                    } else if (ok_k == "r") {
                        o.has_r = parse_float_list<9>(oval, o.transform.r);
                        if (!o.has_r) { out.error = "Invalid object 'r'"; return out; }
                    } else if (ok_k == "s") {
                        o.has_s = parse_float_list<3>(oval, o.transform.s);
                        if (!o.has_s) { out.error = "Invalid object 's'"; return out; }
                    } else if (ok_k == "pivot_t") {
                        o.has_pivot_t = parse_float_list<3>(oval, o.pivot_t);
                        if (!o.has_pivot_t) { out.error = "Invalid object 'pivot_t'"; return out; }
                    } else if (ok_k == "pivot_r") {
                        o.has_pivot_r = parse_float_list<9>(oval, o.pivot_r);
                        if (!o.has_pivot_r) { out.error = "Invalid object 'pivot_r'"; return out; }
                    } else if (ok_k == "array" && oval.type == JsonVal::Type::Object) {
                        o.has_array = parse_array_json(oval, o.array);
                    } else if (ok_k == "scale_policy") {
                        int32_t sp = 0;
                        if (as_int(oval, &sp)) o.scale_policy = static_cast<KitbashScalePolicy>(std::clamp(sp, 0, 1));
                    } else if (ok_k == "pivot_kind") {
                        int32_t pk = 0;
                        if (as_int(oval, &pk)) o.pivot_kind = static_cast<KitbashPivotKind>(std::clamp(pk, 0, 2));
                    } else {
                        const bool complex = (oval.type == JsonVal::Type::Array || oval.type == JsonVal::Type::Object);
                        o.extra_fields.push_back({ok_k, complex ? dump_raw_json(oval, 2) : as_string(oval), complex});
                    }
                }
                doc.objects.push_back(std::move(o));
            }
        } else if (sec_name == "rig" && sec_val.type == JsonVal::Type::Object) {
            rig::CreatureSpec rs{};
            if (!rig::parse_creature_json(dump_raw_json(sec_val, 0), &rs, &out.error)) {
                return out;
            }
            doc.has_rig = true;
            doc.rig = std::move(rs);
        } else if (sec_name == "kitbash_meta" && sec_val.type == JsonVal::Type::Object) {
            doc.has_kitbash_meta = true;
            for (const auto& [kmk, kmv] : sec_val.obj) {
                int32_t iv = 0;
                if (kmk == "id") doc.kitbash_meta.id = as_string(kmv);
                else if (kmk == "name") doc.kitbash_meta.name = as_string(kmv);
                else if (kmk == "category") doc.kitbash_meta.category_path = as_string(kmv);
                else if (kmk == "desc") doc.kitbash_meta.description = as_string(kmv);
                else if (kmk == "default_scale") as_float(kmv, &doc.kitbash_meta.default_scale);
                else if (kmk == "scale_policy" && as_int(kmv, &iv)) doc.kitbash_meta.scale_policy = static_cast<KitbashScalePolicy>(std::clamp(iv, 0, 1));
                else if (kmk == "pivot_kind" && as_int(kmv, &iv)) doc.kitbash_meta.pivot_kind = static_cast<KitbashPivotKind>(std::clamp(iv, 0, 2));
                else if (kmk == "mount_axis") parse_float_list<3>(kmv, doc.kitbash_meta.mount_axis);
                else if (kmk == "builtin" && as_int(kmv, &iv)) doc.kitbash_meta.is_builtin = (iv != 0);
                else if (kmk == "tags" && kmv.type == JsonVal::Type::Array) {
                    doc.kitbash_meta.tags.clear();
                    for (const auto& tv : kmv.arr) doc.kitbash_meta.tags.push_back(as_string(tv));
                }
            }
        } else {
            const bool complex = (sec_val.type == JsonVal::Type::Array || sec_val.type == JsonVal::Type::Object);
            doc.extra_root_sections.push_back({sec_name, complex ? dump_raw_json(sec_val) : as_string(sec_val), complex});
        }
    }

    if (!validate_scene_document(doc, &out.error)) return out;
    out.ok = true;
    out.doc = std::move(doc);
    return out;
}

CodecResult load_document_file(const std::filesystem::path& path) {
    CodecResult out{};
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        out.error = "Failed to open file: " + path.string();
        return out;
    }
    std::ostringstream ss;
    ss << f.rdbuf();
    return parse_mcsg_or_sdfdoc(ss.str());
}

std::string serialize_mcsg(const SceneDocument& doc) {
    std::string s;
    s.reserve(8192);

    s += "\"meta\" :\r\n{\r\n";
    s += "    \"version\": \"" + escape_json_str(doc.meta_version.empty() ? "730" : doc.meta_version) + "\"\r\n";
    bool wrote_z_up = false;
    for (const auto& mf : doc.meta_fields) {
        if (mf.key == "z_up") {
            s += std::string("    \"z_up\": \"") + (doc.z_up_coords ? "1" : "0") + "\"\r\n";
            wrote_z_up = true;
        } else {
            s += "    \"" + escape_json_str(mf.key) + "\": \"" + escape_json_str(mf.value) + "\"\r\n";
        }
    }
    if (!wrote_z_up && !doc.z_up_coords) {
        s += "    \"z_up\": \"0\"\r\n";
    }
    s += "}\r\n";

    s += "\"render\" :\r\n{\r\n";
    for (const auto& rf : doc.render_fields) {
        if (rf.is_array_or_object) {
            s += "    \"" + escape_json_str(rf.key) + "\": " + rf.value + "\r\n";
        } else {
            s += "    \"" + escape_json_str(rf.key) + "\": \"" + escape_json_str(rf.value) + "\"\r\n";
        }
    }
    s += "}\r\n";

    s += "\"mtl\" :\r\n[\r\n";
    for (size_t i = 0; i < doc.materials.size(); ++i) {
        const auto& m = doc.materials[i];
        s += "  //" + std::to_string(i) + "\r\n  {\r\n";
        if (std::abs(m.ior - 1.5f) > 1e-5f) s += "    \"ior\": \"" + fmt_float_2(m.ior) + "\"\r\n";
        if (std::abs(m.metal) > 1e-5f) s += "    \"metal\": \"" + fmt_float(m.metal) + "\"\r\n";
        if (std::abs(m.rough - 0.35f) > 1e-5f) s += "    \"rough\": \"" + fmt_float(m.rough) + "\"\r\n";
        if (std::abs(m.emit) > 1e-5f) s += "    \"emit\": \"" + fmt_float(m.emit) + "\"\r\n";
        if (m.shader_type != 0u) s += "    \"shader\": \"" + std::to_string(m.shader_type) + "\"\r\n";
        if (m.proc_mode != 0u) s += "    \"proc\": \"" + std::to_string(m.proc_mode) + "\"\r\n";
        if (m.flags != 1u) s += "    \"mflags\": \"" + std::to_string(m.flags) + "\"\r\n";
        if (std::abs(m.coat_weight) > 1e-5f) s += "    \"coat_w\": \"" + fmt_float(m.coat_weight) + "\"\r\n";
        if (std::abs(m.coat_rough - 0.08f) > 1e-5f) s += "    \"coat_r\": \"" + fmt_float(m.coat_rough) + "\"\r\n";
        if (std::abs(m.sss_radius - 2.0f) > 1e-5f) s += "    \"sss\": \"" + fmt_float(m.sss_radius) + "\"\r\n";
        if (std::abs(m.proc_scale - 0.2f) > 1e-5f) s += "    \"proc_scale\": \"" + fmt_float(m.proc_scale) + "\"\r\n";
        if (std::abs(m.proc_strength - 0.35f) > 1e-5f) s += "    \"proc_str\": \"" + fmt_float(m.proc_strength) + "\"\r\n";
        if (std::abs(m.proc_detail - 3.0f) > 1e-5f) s += "    \"proc_det\": \"" + fmt_float(m.proc_detail) + "\"\r\n";
        if (std::abs(m.bump_strength - 0.15f) > 1e-5f) s += "    \"bump\": \"" + fmt_float(m.bump_strength) + "\"\r\n";
        if (std::abs(m.edge_wear) > 1e-5f) s += "    \"wear\": \"" + fmt_float(m.edge_wear) + "\"\r\n";
        if (std::abs(m.cavity_strength) > 1e-5f) s += "    \"cav\": \"" + fmt_float(m.cavity_strength) + "\"\r\n";
        if (std::abs(m.sec_rough_delta - 0.15f) > 1e-5f) s += "    \"sec_r_d\": \"" + fmt_float(m.sec_rough_delta) + "\"\r\n";
        if (std::abs(m.spec_tint) > 1e-5f) s += "    \"spec_t\": \"" + fmt_float(m.spec_tint) + "\"\r\n";
        if (std::abs(m.proc_warp) > 1e-5f) s += "    \"proc_warp\": \"" + fmt_float(m.proc_warp) + "\"\r\n";
        if (std::abs(m.albedo_override) > 1e-5f) s += "    \"alb_ov\": \"" + fmt_float(m.albedo_override) + "\"\r\n";
        if (m.proc_mode != 0u || (m.flags & 16u) != 0u) s += "    \"sec_rgb\": \"" + fmt_vec<3>(m.secondary_rgb) + "\"\r\n";
        if (m.shader_type == 2u || m.shader_type == 3u || m.shader_type == 6u || m.shader_type == 7u)
            s += "    \"tint_rgb\": \"" + fmt_vec<3>(m.tint_rgb) + "\"\r\n";
        if (std::abs(m.proc_offset[0]) > 1e-5f || std::abs(m.proc_offset[1]) > 1e-5f || std::abs(m.proc_offset[2]) > 1e-5f)
            s += "    \"proc_off\": \"" + fmt_vec<3>(m.proc_offset) + "\"\r\n";
        if ((m.flags & 32u) != 0u || m.albedo_override > 1e-5f)
            s += "    \"alb_rgb\": \"" + fmt_vec<3>(m.albedo_rgb) + "\"\r\n";
        if (!m.name.empty()) s += "    \"name\": \"" + escape_json_str(m.name) + "\"\r\n";
        for (const auto& ef : m.extra_fields) {
            s += "    \"" + escape_json_str(ef.key) + "\": ";
            s += ef.is_array_or_object ? ef.value : ("\"" + escape_json_str(ef.value) + "\"");
            s += "\r\n";
        }
        s += "  }\r\n";
    }
    s += "]\r\n";

    s += "\"asset\" :\r\n[\r\n";
    for (const auto& raw : doc.asset_raw_entries) {
        s += "  " + raw + "\r\n";
    }
    s += "]\r\n";

    s += "\"csg\" :\r\n[\r\n";
    std::unordered_map<uint32_t, uint32_t> cid_to_mcsg_idx;
    cid_to_mcsg_idx.reserve(doc.groups.size());
    for (size_t gi = 0; gi < doc.groups.size(); ++gi) {
        const auto& g = doc.groups[gi];
        cid_to_mcsg_idx[g.cid] = static_cast<uint32_t>(gi);
        s += "  //" + std::to_string(gi) + "\r\n  [\r\n";
        std::vector<const CsgOpNode*> flat;
        flatten_csg_for_mcsg(g.ops, flat);
        for (const CsgOpNode* op : flat) {
            write_mcsg_op(s, *op);
        }
        s += "  ]\r\n";
    }
    s += "]\r\n";

    const ObjectHierarchyTable hierarchy = resolve_object_hierarchy(doc);
    s += "\"object\" :\r\n[\r\n";
    size_t out_obj_idx = 0u;
    for (size_t oi = 0; oi < doc.objects.size(); ++oi) {
        const auto& o = doc.objects[oi];
        if (o.is_folder()) continue;
        const auto& rinfo = hierarchy[oi];
        const auto& wtr = rinfo.world_trs;
        const auto cid_it = cid_to_mcsg_idx.find(o.cid);
        const uint32_t out_cid = (cid_it != cid_to_mcsg_idx.end()) ? cid_it->second : o.cid;
        s += "  //" + std::to_string(out_obj_idx++) + "\r\n  {\r\n";
        s += "    \"type\": \"" + escape_json_str(o.type) + "\"\r\n";
        s += "    \"res\": \"" + std::to_string(o.res) + "\"\r\n";
        s += "    \"cid\": \"" + std::to_string(out_cid) + "\"\r\n";
        s += "    \"mid\": \"" + std::to_string(o.mid) + "\"\r\n";
        s += "    \"mid2\": \"" + std::to_string(o.mid2) + "\"\r\n";
        if (!o.name.empty()) s += "    \"name\": \"" + escape_json_str(o.name) + "\"\r\n";
        if (o.has_pivot_t) s += "    \"pivot_t\": \"" + fmt_vec<3>(o.pivot_t) + "\"\r\n";
        if (o.has_pivot_r) s += "    \"pivot_r\": \"" + fmt_vec<9>(o.pivot_r) + "\"\r\n";
        for (const auto& ef : o.extra_fields) {
            s += "    \"" + escape_json_str(ef.key) + "\": \"" + escape_json_str(ef.value) + "\"\r\n";
        }
        if (o.has_r || (rinfo.parent_id != 0u) || !is_identity_r(wtr.r)) {
            s += "    \"r\": \"" + fmt_vec<9>(wtr.r) + "\"\r\n";
        }
        s += "    \"t\": \"" + fmt_vec<3>(wtr.t) + "\"\r\n";
        if (o.has_s || (rinfo.parent_id != 0u) || std::abs(wtr.s[0] - 1.0f) > 1e-5f ||
            std::abs(wtr.s[1] - 1.0f) > 1e-5f || std::abs(wtr.s[2] - 1.0f) > 1e-5f) {
            s += "    \"s\": \"" + fmt_vec<3>(wtr.s) + "\"\r\n";
        }
        s += "  }\r\n";
    }
    s += "]\r\n";

    if (doc.has_palette) {
        s += "\"palette\" :\r\n[\r\n";
        for (const auto& c : doc.palette) {
            s += "  \"" + std::to_string(c[0]) + " " + std::to_string(c[1]) + " " + std::to_string(c[2]) + "\"\r\n";
        }
        s += "]\r\n";
    }

    if (doc.has_rig) {
        s += "\"rig\" :\r\n" + rig::serialize_creature_json(doc.rig) + "\r\n";
    }
    for (const auto& rs : doc.extra_root_sections) {
        if (rs.is_array_or_object) {
            s += "\"" + escape_json_str(rs.key) + "\" : " + rs.value + "\r\n";
        } else {
            s += "\"" + escape_json_str(rs.key) + "\" : \"" + escape_json_str(rs.value) + "\"\r\n";
        }
    }
    return s;
}

std::string serialize_sdfdoc(const SceneDocument& doc) {
    // Emit standard valid UTF-8 JSON (strict commas) while carrying all fields compatible with parse_mcsg_or_sdfdoc.
    auto write_extra = [](std::string& out, const std::vector<ExtraField>& fields) {
        for (const auto& ef : fields) {
            out += ", \"" + escape_json_str(ef.key) + "\": ";
            if (ef.is_array_or_object) out += ef.value;
            else out += "\"" + escape_json_str(ef.value) + "\"";
        }
    };

    std::function<void(std::string&, const CsgOpNode&)> write_op = [&](std::string& out, const CsgOpNode& op) {
        out += "{";
        out += "\"id\": " + std::to_string(op.id);
        out += ", \"type\": \"" + escape_json_str(op.type) + "\"";
        if (!op.subtype.empty()) out += ", \"subtype\": \"" + escape_json_str(op.subtype) + "\"";
        if (!op.op.empty()) out += ", \"op\": \"" + escape_json_str(op.op) + "\"";
        if (!op.mode.empty()) out += ", \"mode\": \"" + escape_json_str(op.mode) + "\"";
        if (!op.name.empty()) out += ", \"name\": \"" + escape_json_str(op.name) + "\"";
        if (!op.bone_id.empty()) out += ", \"bone_id\": \"" + escape_json_str(op.bone_id) + "\"";
        if (op.has_rgb) out += ", \"rgb\": \"" + std::to_string(op.rgb[0]) + " " + std::to_string(op.rgb[1]) + " " + std::to_string(op.rgb[2]) + "\"";
        if (op.has_paint_cut) out += ", \"paint_cut\": " + std::string(op.paint_cut ? "1" : "0");
        if (op.has_half) out += ", \"half\": " + std::to_string(op.half_mask);
        if (op.has_blend) out += ", \"blend\": " + fmt_float(op.blend);
        if (op.blend_style == 2u) out += ", \"blend_inverted\": 1";
        else if (op.blend_chamfer || op.blend_style == 1u) out += ", \"blend_chamfer\": 1";
        if (op.has_bevel) out += ", \"bevel\": " + fmt_float(op.bevel);
        if (op.has_bevel_pct) out += ", \"bevel%\": " + fmt_float(op.bevel_pct);
        if (op.has_round_pct) out += ", \"round%\": " + fmt_float(op.round_pct);
        if (op.has_round_v) out += ", \"round\": " + fmt_float(op.round_v);
        if (op.has_hole_pct) out += ", \"hole%\": " + fmt_float(op.hole_pct);
        if (op.has_hole_v) out += ", \"hole\": " + fmt_float(op.hole_v);
        if (op.has_cone_pct) out += ", \"cone%\": " + fmt_float(op.cone_pct);
        if (op.has_cone_v) out += ", \"cone\": " + fmt_float(op.cone_v);
        if (op.cone_iso) out += ", \"cone_iso\": 1";
        if (op.has_shell_pct) out += ", \"shell%\": " + fmt_float(op.shell_pct);
        if (op.has_shell_v) out += ", \"shell\": " + fmt_float(op.shell_v);
        if (op.has_star_pct) out += ", \"star%\": " + fmt_float(op.star_pct);
        if (op.has_edge_chamfer) {
            out += std::string(", \"") + (op.edge_chamfer_in_mm ? "edge_chamfer" : "edge_chamfer%") +
                   "\": " + fmt_float(op.edge_chamfer_pct);
        }
        if (op.has_top_w) out += ", \"top_w%\": " + fmt_float(op.top_w_pct);
        if (op.has_top_v) out += ", \"top_v%\": " + fmt_float(op.top_v_pct);
        if (op.has_curved) out += ", \"curved\": " + std::to_string(op.jt_curved ? 1 : 0);
        if (op.has_n_sides) out += ", \"n\": " + std::to_string(op.n_sides);
        if (op.has_power) out += ", \"power\": " + fmt_float(op.power);
        if (op.has_m_flag) out += ", \"m\": " + std::to_string(op.m_flag);
        if (op.has_lm) out += ", \"lm\": " + std::to_string(op.lm_mask & 7u);
        if (op.has_closed) out += ", \"closed\": " + std::to_string(op.closed ? 1 : 0);
        if (op.k_count > 1u || op.k_dihedral) {
            out += ", \"k_count\": " + std::to_string(op.k_count);
            out += ", \"k_axis\": " + std::to_string(op.k_axis % 3u);
            if (op.k_dihedral) out += ", \"k_dihedral\": 1";
        }
        if (op.slice_enabled) {
            out += ", \"slice_enabled\": 1";
            out += ", \"slice_normal\": \"" + fmt_vec<3>(op.slice_normal) + "\"";
            out += ", \"slice_offset\": " + fmt_float(op.slice_offset);
            if (op.slice_flip) out += ", \"slice_flip\": 1";
        }
        if (op.type == "paint" || op.mode == "paint" || op.has_paint_pbr) {
            out += ", \"paint_opacity\": " + fmt_float(op.paint_opacity);
            out += ", \"paint_softness\": " + fmt_float(op.paint_softness);
            out += ", \"paint_rough\": " + fmt_float(op.paint_rough);
            out += ", \"paint_metal\": " + fmt_float(op.paint_metal);
            if (op.has_paint_pbr) out += ", \"has_paint_pbr\": 1";
        }
        out += ", \"t\": \"" + fmt_vec<3>(op.transform.t) + "\"";
        out += ", \"r\": \"" + fmt_vec<9>(op.transform.r) + "\"";
        out += ", \"s\": \"" + fmt_vec<3>(op.transform.s) + "\"";
        if (!op.stroke_samples.empty()) {
            out += ", \"pts\": \"";
            for (size_t i = 0; i < op.stroke_samples.size(); ++i) {
                if (i > 0) out += " ";
                out += fmt_float(op.stroke_samples[i].p[0]) + " " + fmt_float(op.stroke_samples[i].p[1]) + " "
                     + fmt_float(op.stroke_samples[i].p[2]) + " " + fmt_float(op.stroke_samples[i].r);
            }
            out += "\"";
        }
        if (!op.children.empty()) {
            out += ", \"children\": [";
            for (size_t ci = 0; ci < op.children.size(); ++ci) {
                if (ci > 0) out += ", ";
                write_op(out, op.children[ci]);
            }
            out += "]";
        }
        if (op.has_array && op.array.mode != ArrayMode::None) {
            write_array_json(out, op.array);
        }
        if (should_serialize_curve_json(op)) {
            write_curve_json(out, op);
        }
        if (op.type == "gear") {
            write_gear_json(out, op.gear);
        }
        if (std::abs(op.rhombus_y_mid) > 1e-5f) {
            out += ", \"y_mid\": " + fmt_float(op.rhombus_y_mid);
        }
        write_extra(out, op.extra_fields);
        out += "}";
    };

    std::string s = "{\n";
    s += "  \"sdfdoc_version\": 1,\n";
    s += "  \"units\": \"mm\",\n";
    s += "  \"z_up\": " + std::string(doc.z_up_coords ? "1" : "0") + ",\n";
    s += "  \"meta\": {\"version\": \"" + escape_json_str(doc.meta_version) + "\"";
    write_extra(s, doc.meta_fields);
    s += "},\n";

    s += "  \"mtl\": [\n";
    for (size_t i = 0; i < doc.materials.size(); ++i) {
        const auto& m = doc.materials[i];
        s += "    {\"ior\": " + fmt_float(m.ior) + ", \"rough\": " + fmt_float(m.rough) +
             ", \"metal\": " + fmt_float(m.metal) + ", \"emit\": " + fmt_float(m.emit);
        if (m.shader_type != 0u) s += ", \"shader\": " + std::to_string(m.shader_type);
        if (m.proc_mode != 0u) s += ", \"proc\": " + std::to_string(m.proc_mode);
        if (m.flags != 1u) s += ", \"mflags\": " + std::to_string(m.flags);
        if (std::abs(m.coat_weight) > 1e-5f) s += ", \"coat_w\": " + fmt_float(m.coat_weight);
        if (std::abs(m.coat_rough - 0.08f) > 1e-5f) s += ", \"coat_r\": " + fmt_float(m.coat_rough);
        if (std::abs(m.sss_radius - 2.0f) > 1e-5f) s += ", \"sss\": " + fmt_float(m.sss_radius);
        if (std::abs(m.proc_scale - 0.2f) > 1e-5f) s += ", \"proc_scale\": " + fmt_float(m.proc_scale);
        if (std::abs(m.proc_strength - 0.35f) > 1e-5f) s += ", \"proc_str\": " + fmt_float(m.proc_strength);
        if (std::abs(m.proc_detail - 3.0f) > 1e-5f) s += ", \"proc_det\": " + fmt_float(m.proc_detail);
        if (std::abs(m.bump_strength - 0.15f) > 1e-5f) s += ", \"bump\": " + fmt_float(m.bump_strength);
        if (std::abs(m.edge_wear) > 1e-5f) s += ", \"wear\": " + fmt_float(m.edge_wear);
        if (std::abs(m.cavity_strength) > 1e-5f) s += ", \"cav\": " + fmt_float(m.cavity_strength);
        if (std::abs(m.sec_rough_delta - 0.15f) > 1e-5f) s += ", \"sec_r_d\": " + fmt_float(m.sec_rough_delta);
        if (std::abs(m.spec_tint) > 1e-5f) s += ", \"spec_t\": " + fmt_float(m.spec_tint);
        if (std::abs(m.proc_warp) > 1e-5f) s += ", \"proc_warp\": " + fmt_float(m.proc_warp);
        if (std::abs(m.albedo_override) > 1e-5f) s += ", \"alb_ov\": " + fmt_float(m.albedo_override);
        if (m.proc_mode != 0u || (m.flags & 16u) != 0u) s += ", \"sec_rgb\": \"" + fmt_vec<3>(m.secondary_rgb) + "\"";
        if (m.shader_type == 2u || m.shader_type == 3u || m.shader_type == 6u || m.shader_type == 7u)
            s += ", \"tint_rgb\": \"" + fmt_vec<3>(m.tint_rgb) + "\"";
        if (std::abs(m.proc_offset[0]) > 1e-5f || std::abs(m.proc_offset[1]) > 1e-5f || std::abs(m.proc_offset[2]) > 1e-5f)
            s += ", \"proc_off\": \"" + fmt_vec<3>(m.proc_offset) + "\"";
        if ((m.flags & 32u) != 0u || m.albedo_override > 1e-5f)
            s += ", \"alb_rgb\": \"" + fmt_vec<3>(m.albedo_rgb) + "\"";
        if (!m.name.empty()) s += ", \"name\": \"" + escape_json_str(m.name) + "\"";
        write_extra(s, m.extra_fields);
        s += std::string("}") + (i + 1 < doc.materials.size() ? ",\n" : "\n");
    }
    s += "  ],\n";

    s += "  \"csg\": [\n";
    for (size_t gi = 0; gi < doc.groups.size(); ++gi) {
        const auto& g = doc.groups[gi];
        s += "    {\"id\": " + std::to_string(g.id) + ", \"cid\": " + std::to_string(g.cid) +
             ", \"name\": \"" + escape_json_str(g.name) + "\"";
        if (!g.bone_id.empty()) s += ", \"bone_id\": \"" + escape_json_str(g.bone_id) + "\"";
        s += ", \"ops\": [";
        for (size_t oi = 0; oi < g.ops.size(); ++oi) {
            if (oi > 0) s += ", ";
            write_op(s, g.ops[oi]);
        }
        s += "]";
        write_extra(s, g.extra_fields);
        s += std::string("}") + (gi + 1 < doc.groups.size() ? ",\n" : "\n");
    }
    s += "  ],\n";

    s += "  \"object\": [\n";
    for (size_t oi = 0; oi < doc.objects.size(); ++oi) {
        const auto& o = doc.objects[oi];
        s += "    {\"id\": " + std::to_string(o.id) + ", \"cid\": " + std::to_string(o.cid) +
             ", \"type\": \"" + escape_json_str(o.type) + "\", \"name\": \"" + escape_json_str(o.name) +
             "\", \"res\": " + std::to_string(o.res) + ", \"mid\": " + std::to_string(o.mid) +
             ", \"mid2\": " + std::to_string(o.mid2) + ", \"visible\": " + std::string(o.visible ? "1" : "0") +
             ", \"locked\": " + std::string(o.locked ? "1" : "0") +
             ", \"t\": \"" + fmt_vec<3>(o.transform.t) + "\", \"r\": \"" + fmt_vec<9>(o.transform.r) +
             "\", \"s\": \"" + fmt_vec<3>(o.transform.s) + "\"";
        if (o.parent_id != 0u) s += ", \"parent_id\": " + std::to_string(o.parent_id);
        if (o.has_pivot_t) s += ", \"pivot_t\": \"" + fmt_vec<3>(o.pivot_t) + "\"";
        if (o.has_pivot_r) s += ", \"pivot_r\": \"" + fmt_vec<9>(o.pivot_r) + "\"";
        if (o.has_array && o.array.mode != ArrayMode::None) write_array_json(s, o.array);
        if (o.scale_policy != KitbashScalePolicy::Free) s += ", \"scale_policy\": " + std::to_string(static_cast<int>(o.scale_policy));
        if (o.pivot_kind != KitbashPivotKind::BaseCenter) s += ", \"pivot_kind\": " + std::to_string(static_cast<int>(o.pivot_kind));
        if (!o.bone_id.empty()) s += ", \"bone_id\": \"" + escape_json_str(o.bone_id) + "\"";
        write_extra(s, o.extra_fields);
        s += std::string("}") + (oi + 1 < doc.objects.size() ? ",\n" : "\n");
    }
    s += "  ]\n";
    if (!doc.render_fields.empty()) {
        s.pop_back();
        s += ",\n  \"render\": {";
        for (size_t i = 0; i < doc.render_fields.size(); ++i) {
            if (i > 0) s += ", ";
            const auto& rf = doc.render_fields[i];
            s += "\"" + escape_json_str(rf.key) + "\": ";
            s += rf.is_array_or_object ? rf.value : ("\"" + escape_json_str(rf.value) + "\"");
        }
        s += "}\n";
    }
    if (!doc.asset_raw_entries.empty()) {
        s.pop_back();
        s += ",\n  \"asset\": [";
        for (size_t i = 0; i < doc.asset_raw_entries.size(); ++i) {
            if (i > 0) s += ", ";
            s += doc.asset_raw_entries[i];
        }
        s += "]\n";
    }
    if (doc.has_palette) {
        s.pop_back();
        s += ",\n  \"palette\": [";
        for (size_t i = 0; i < 256u; ++i) {
            if (i > 0) s += ", ";
            s += "\"" + std::to_string(doc.palette[i][0]) + " " + std::to_string(doc.palette[i][1]) + " " + std::to_string(doc.palette[i][2]) + "\"";
        }
        s += "]\n";
    }
    if (doc.has_rig) {
        s.pop_back();
        s += ",\n  \"rig\": " + rig::serialize_creature_json(doc.rig);
        if (!s.empty() && s.back() != '\n') s += "\n";
    }
    if (doc.has_kitbash_meta) {
        s.pop_back();
        s += ",\n  \"kitbash_meta\": {\"id\": \"" + escape_json_str(doc.kitbash_meta.id) +
             "\", \"name\": \"" + escape_json_str(doc.kitbash_meta.name) +
             "\", \"category\": \"" + escape_json_str(doc.kitbash_meta.category_path) +
             "\", \"desc\": \"" + escape_json_str(doc.kitbash_meta.description) +
             "\", \"default_scale\": " + fmt_float(doc.kitbash_meta.default_scale) +
             ", \"scale_policy\": " + std::to_string(static_cast<int>(doc.kitbash_meta.scale_policy)) +
             ", \"pivot_kind\": " + std::to_string(static_cast<int>(doc.kitbash_meta.pivot_kind)) +
             ", \"mount_axis\": \"" + fmt_vec<3>(doc.kitbash_meta.mount_axis) +
             "\", \"builtin\": " + std::to_string(doc.kitbash_meta.is_builtin ? 1 : 0) +
             ", \"tags\": [";
        for (size_t ti = 0; ti < doc.kitbash_meta.tags.size(); ++ti) {
            if (ti > 0) s += ", ";
            s += "\"" + escape_json_str(doc.kitbash_meta.tags[ti]) + "\"";
        }
        s += "]}\n";
    }
    for (const auto& rs : doc.extra_root_sections) {
        s.pop_back();
        s += ",\n  \"" + escape_json_str(rs.key) + "\": ";
        s += rs.is_array_or_object ? rs.value : ("\"" + escape_json_str(rs.value) + "\"");
        s += "\n";
    }
    s += "}\n";
    return s;
}

bool save_document_file(const SceneDocument& doc, const std::filesystem::path& path,
                        bool as_sdfdoc, std::string* out_error) {
    std::string err;
    if (!validate_scene_document(doc, &err)) {
        if (out_error) *out_error = err;
        return false;
    }
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }
    const std::string txt = as_sdfdoc ? serialize_sdfdoc(doc) : serialize_mcsg(doc);

    static std::atomic<uint64_t> g_tmp_seq{0ull};
    const uint64_t seq = g_tmp_seq.fetch_add(1ull, std::memory_order_relaxed);
    const std::wstring suffix = L".tmp." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(seq);
    const std::filesystem::path tmp_path = path.parent_path() / (path.filename().wstring() + suffix);

    {
        std::ofstream f(tmp_path, std::ios::binary | std::ios::trunc);
        if (!f) {
            if (out_error) *out_error = "Failed to open temporary output file: " + tmp_path.string();
            return false;
        }
        f.write(txt.data(), static_cast<std::streamsize>(txt.size()));
        f.flush();
        if (!f.good()) {
            f.close();
            std::filesystem::remove(tmp_path, ec);
            if (out_error) *out_error = "Failed writing temporary output file: " + tmp_path.string();
            return false;
        }
    }

    if (!MoveFileExW(tmp_path.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD last_err = GetLastError();
        std::filesystem::remove(tmp_path, ec);
        if (out_error) {
            *out_error = "Atomic replace MoveFileExW failed (" + std::to_string(last_err) + ") for: " + path.string();
        }
        return false;
    }
    return true;
}

} // namespace sdf_studio::doc
