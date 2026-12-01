#include "agent_json.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace sdf_studio::agent {

const JsonValue* JsonValue::get(std::string_view key) const noexcept {
    if (type != Type::Object) return nullptr;
    for (auto it = obj.rbegin(); it != obj.rend(); ++it) {
        if (it->first == key) return &it->second;
    }
    return nullptr;
}

JsonValue* JsonValue::get_mut(std::string_view key) noexcept {
    if (type != Type::Object) return nullptr;
    for (auto it = obj.rbegin(); it != obj.rend(); ++it) {
        if (it->first == key) return &it->second;
    }
    return nullptr;
}

JsonValue& JsonValue::set(std::string key, JsonValue val) {
    if (type != Type::Object) {
        type = Type::Object;
        arr.clear();
    }
    for (auto& kv : obj) {
        if (kv.first == key) {
            kv.second = std::move(val);
            return kv.second;
        }
    }
    obj.emplace_back(std::move(key), std::move(val));
    return obj.back().second;
}

bool JsonValue::read_vec3(std::array<float, 3>& out) const noexcept {
    if (type != Type::Array || arr.size() != 3u) return false;
    for (size_t i = 0; i < 3u; ++i) {
        if (!arr[i].is_number()) return false;
        const float f = arr[i].as_float();
        if (!std::isfinite(f)) return false;
        out[i] = f;
    }
    return true;
}

bool JsonValue::read_u8_rgb(std::array<uint8_t, 3>& out) const noexcept {
    if (type != Type::Array || arr.size() != 3u) return false;
    for (size_t i = 0; i < 3u; ++i) {
        if (!arr[i].is_number()) return false;
        double v = arr[i].as_double();
        if (!std::isfinite(v)) return false;
        if (v >= 0.0 && v <= 1.0 && !arr[i].is_int) {
            // Allow normalized 0..1 floats if explicitly non-integer
            v = std::round(v * 255.0);
        }
        out[i] = static_cast<uint8_t>(std::clamp(std::round(v), 0.0, 255.0));
    }
    return true;
}

bool JsonValue::read_mat3(std::array<float, 9>& out) const noexcept {
    if (type != Type::Array || arr.size() != 9u) return false;
    for (size_t i = 0; i < 9u; ++i) {
        if (!arr[i].is_number()) return false;
        const float f = arr[i].as_float();
        if (!std::isfinite(f)) return false;
        out[i] = f;
    }
    return true;
}

JsonValue JsonValue::vec3(const std::array<float, 3>& v) {
    JsonValue a = array();
    a.push(number(v[0]));
    a.push(number(v[1]));
    a.push(number(v[2]));
    return a;
}

JsonValue JsonValue::u8_rgb(const std::array<uint8_t, 3>& c) {
    JsonValue a = array();
    a.push(integer(c[0]));
    a.push(integer(c[1]));
    a.push(integer(c[2]));
    return a;
}

JsonValue JsonValue::mat3(const std::array<float, 9>& m) {
    JsonValue a = array();
    for (float x : m) a.push(number(x));
    return a;
}

namespace {

void append_utf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

class JsonReader {
public:
    explicit JsonReader(std::string_view s) : src_(s) {
        if (src_.size() >= 3u &&
            static_cast<unsigned char>(src_[0]) == 0xEFu &&
            static_cast<unsigned char>(src_[1]) == 0xBBu &&
            static_cast<unsigned char>(src_[2]) == 0xBFu) {
            pos_ = 3u;
        }
    }

    bool parse_root(JsonValue& out, std::string* err) {
        skip_ws();
        if (!parse_val(out)) {
            if (err) *err = err_;
            return false;
        }
        skip_ws();
        if (pos_ != src_.size()) {
            fail("Unexpected trailing data after JSON root");
            if (err) *err = err_;
            return false;
        }
        return true;
    }

private:
    std::string_view src_;
    size_t pos_ = 0;
    std::string err_;
    int depth_ = 0;

    bool fail(std::string msg) {
        if (err_.empty()) {
            err_ = std::move(msg) + " at byte " + std::to_string(pos_);
        }
        return false;
    }

    void skip_ws() noexcept {
        while (pos_ < src_.size()) {
            const unsigned char c = static_cast<unsigned char>(src_[pos_]);
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool parse_hex4(uint32_t& out) noexcept {
        if (pos_ + 4u > src_.size()) return false;
        uint32_t v = 0u;
        for (int i = 0; i < 4; ++i) {
            const char ch = src_[pos_ + i];
            v <<= 4u;
            if (ch >= '0' && ch <= '9') v |= uint32_t(ch - '0');
            else if (ch >= 'a' && ch <= 'f') v |= uint32_t(ch - 'a' + 10);
            else if (ch >= 'A' && ch <= 'F') v |= uint32_t(ch - 'A' + 10);
            else return false;
        }
        pos_ += 4u;
        out = v;
        return true;
    }

    bool parse_str(std::string& out) {
        if (pos_ >= src_.size() || src_[pos_] != '"') return fail("Expected '\"'");
        ++pos_;
        out.clear();
        while (pos_ < src_.size()) {
            const unsigned char c = static_cast<unsigned char>(src_[pos_++]);
            if (c == '"') return true;
            if (c < 0x20u) return fail("Control character inside JSON string");
            if (c == '\\') {
                if (pos_ >= src_.size()) return fail("Unterminated escape in JSON string");
                const char esc = src_[pos_++];
                switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    uint32_t cp = 0;
                    if (!parse_hex4(cp)) return fail("Invalid \\uXXXX escape");
                    if (cp >= 0xD800u && cp <= 0xDBFFu) {
                        if (pos_ + 2u <= src_.size() && src_[pos_] == '\\' && src_[pos_ + 1u] == 'u') {
                            pos_ += 2u;
                            uint32_t low = 0;
                            if (!parse_hex4(low) || low < 0xDC00u || low > 0xDFFFu) {
                                return fail("Invalid UTF-16 surrogate pair");
                            }
                            cp = 0x10000u + (((cp - 0xD800u) << 10u) | (low - 0xDC00u));
                        }
                    }
                    append_utf8(out, cp);
                    break;
                }
                default: return fail("Invalid JSON escape sequence");
                }
            } else {
                out.push_back(static_cast<char>(c));
            }
        }
        return fail("Unterminated JSON string");
    }

    bool parse_num(JsonValue& out) {
        const size_t start = pos_;
        bool is_float = false;
        if (src_[pos_] == '-') ++pos_;
        if (pos_ >= src_.size() || !std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
            return fail("Invalid JSON number");
        }
        if (src_[pos_] == '0') {
            ++pos_;
        } else {
            while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_]))) ++pos_;
        }
        if (pos_ < src_.size() && src_[pos_] == '.') {
            is_float = true;
            ++pos_;
            if (pos_ >= src_.size() || !std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
                return fail("Expected digit after decimal point");
            }
            while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_]))) ++pos_;
        }
        if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
            is_float = true;
            ++pos_;
            if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) ++pos_;
            if (pos_ >= src_.size() || !std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
                return fail("Expected digit in exponent");
            }
            while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_]))) ++pos_;
        }
        const std::string num_str(src_.substr(start, pos_ - start));
        if (!is_float) {
            char* endp = nullptr;
            const long long iv = std::strtoll(num_str.c_str(), &endp, 10);
            if (endp == num_str.c_str() + num_str.size()) {
                out = JsonValue::integer(static_cast<int64_t>(iv));
                return true;
            }
        }
        char* endp = nullptr;
        const double dv = std::strtod(num_str.c_str(), &endp);
        if (endp != num_str.c_str() + num_str.size() || !std::isfinite(dv)) {
            return fail("Numeric overflow/invalid float");
        }
        out = JsonValue::number(dv);
        return true;
    }

    bool parse_val(JsonValue& out) {
        skip_ws();
        if (pos_ >= src_.size()) return fail("Unexpected end of JSON");
        if (depth_ > 256) return fail("JSON recursion limit exceeded");
        const char ch = src_[pos_];
        if (ch == '"') {
            std::string s;
            if (!parse_str(s)) return false;
            out = JsonValue::string(std::move(s));
            return true;
        }
        if (ch == '{') {
            ++pos_;
            ++depth_;
            out = JsonValue::object();
            skip_ws();
            if (pos_ < src_.size() && src_[pos_] == '}') {
                ++pos_;
                --depth_;
                return true;
            }
            while (true) {
                skip_ws();
                std::string k;
                if (!parse_str(k)) return false;
                skip_ws();
                if (pos_ >= src_.size() || src_[pos_] != ':') return fail("Expected ':' after object key");
                ++pos_;
                JsonValue val;
                if (!parse_val(val)) return false;
                out.set(std::move(k), std::move(val));
                skip_ws();
                if (pos_ >= src_.size()) return fail("Unterminated JSON object");
                if (src_[pos_] == '}') {
                    ++pos_;
                    --depth_;
                    return true;
                }
                if (src_[pos_] != ',') return fail("Expected ',' or '}' in object");
                ++pos_;
            }
        }
        if (ch == '[') {
            ++pos_;
            ++depth_;
            out = JsonValue::array();
            skip_ws();
            if (pos_ < src_.size() && src_[pos_] == ']') {
                ++pos_;
                --depth_;
                return true;
            }
            while (true) {
                JsonValue item;
                if (!parse_val(item)) return false;
                out.push(std::move(item));
                skip_ws();
                if (pos_ >= src_.size()) return fail("Unterminated JSON array");
                if (src_[pos_] == ']') {
                    ++pos_;
                    --depth_;
                    return true;
                }
                if (src_[pos_] != ',') return fail("Expected ',' or ']' in array");
                ++pos_;
            }
        }
        if (ch == 't' && src_.substr(pos_, 4) == "true") {
            pos_ += 4u;
            out = JsonValue::boolean(true);
            return true;
        }
        if (ch == 'f' && src_.substr(pos_, 5) == "false") {
            pos_ += 5u;
            out = JsonValue::boolean(false);
            return true;
        }
        if (ch == 'n' && src_.substr(pos_, 4) == "null") {
            pos_ += 4u;
            out = JsonValue::null();
            return true;
        }
        if (ch == '-' || std::isdigit(static_cast<unsigned char>(ch))) {
            return parse_num(out);
        }
        return fail("Unexpected token in JSON");
    }
};

void escape_json_to(std::string& out, std::string_view s) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20u) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", unsigned(c));
                out += buf;
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    out.push_back('"');
}

void dump_impl(std::string& out, const JsonValue& v, bool pretty, int depth) {
    switch (v.type) {
    case JsonValue::Type::Null:
        out += "null";
        break;
    case JsonValue::Type::Bool:
        out += (v.bval ? "true" : "false");
        break;
    case JsonValue::Type::Number: {
        if (v.is_int) {
            out += std::to_string(v.ival);
        } else if (!std::isfinite(v.nval)) {
            out += "null";
        } else {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.6g", v.nval);
            if (std::string_view(buf) == "-0") out += "0";
            else out += buf;
        }
        break;
    }
    case JsonValue::Type::String:
        escape_json_to(out, v.sval);
        break;
    case JsonValue::Type::Array: {
        if (v.arr.empty()) {
            out += "[]";
            break;
        }
        out.push_back('[');
        for (size_t i = 0; i < v.arr.size(); ++i) {
            if (i > 0) out.push_back(',');
            if (pretty) {
                out.push_back('\n');
                out.append(size_t((depth + 1) * 2), ' ');
            }
            dump_impl(out, v.arr[i], pretty, depth + 1);
        }
        if (pretty) {
            out.push_back('\n');
            out.append(size_t(depth * 2), ' ');
        }
        out.push_back(']');
        break;
    }
    case JsonValue::Type::Object: {
        if (v.obj.empty()) {
            out += "{}";
            break;
        }
        out.push_back('{');
        for (size_t i = 0; i < v.obj.size(); ++i) {
            if (i > 0) out.push_back(',');
            if (pretty) {
                out.push_back('\n');
                out.append(size_t((depth + 1) * 2), ' ');
            }
            escape_json_to(out, v.obj[i].first);
            out += (pretty ? ": " : ":");
            dump_impl(out, v.obj[i].second, pretty, depth + 1);
        }
        if (pretty) {
            out.push_back('\n');
            out.append(size_t(depth * 2), ' ');
        }
        out.push_back('}');
        break;
    }
    }
}

} // namespace

bool parse_json(std::string_view text, JsonValue& out, std::string* out_err) {
    JsonReader reader(text);
    return reader.parse_root(out, out_err);
}

std::string dump_json(const JsonValue& v, bool pretty) {
    std::string out;
    out.reserve(512);
    dump_impl(out, v, pretty, 0);
    return out;
}

} // namespace sdf_studio::agent
