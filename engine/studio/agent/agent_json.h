#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sdf_studio::agent {

struct JsonValue {
    enum class Type : uint8_t {
        Null = 0,
        Bool,
        Number,
        String,
        Array,
        Object
    };

    Type type = Type::Null;
    bool bval = false;
    double nval = 0.0;
    int64_t ival = 0;
    bool is_int = false;
    std::string sval;
    std::vector<JsonValue> arr;
    std::vector<std::pair<std::string, JsonValue>> obj;

    JsonValue() = default;
    static JsonValue null() noexcept { return JsonValue{}; }
    static JsonValue boolean(bool b) noexcept {
        JsonValue v;
        v.type = Type::Bool;
        v.bval = b;
        return v;
    }
    static JsonValue integer(int64_t i) noexcept {
        JsonValue v;
        v.type = Type::Number;
        v.ival = i;
        v.nval = static_cast<double>(i);
        v.is_int = true;
        return v;
    }
    static JsonValue uinteger(uint64_t u) noexcept {
        return integer(static_cast<int64_t>(u));
    }
    static JsonValue number(double d) noexcept {
        JsonValue v;
        v.type = Type::Number;
        v.nval = d;
        v.ival = static_cast<int64_t>(d);
        v.is_int = false;
        return v;
    }
    static JsonValue string(std::string s) {
        JsonValue v;
        v.type = Type::String;
        v.sval = std::move(s);
        return v;
    }
    static JsonValue array() noexcept {
        JsonValue v;
        v.type = Type::Array;
        return v;
    }
    static JsonValue object() noexcept {
        JsonValue v;
        v.type = Type::Object;
        return v;
    }

    bool is_null() const noexcept { return type == Type::Null; }
    bool is_bool() const noexcept { return type == Type::Bool; }
    bool is_number() const noexcept { return type == Type::Number; }
    bool is_string() const noexcept { return type == Type::String; }
    bool is_array() const noexcept { return type == Type::Array; }
    bool is_object() const noexcept { return type == Type::Object; }

    bool as_bool(bool def = false) const noexcept {
        if (type == Type::Bool) return bval;
        if (type == Type::Number) return (is_int ? (ival != 0) : (nval != 0.0));
        return def;
    }
    int64_t as_i64(int64_t def = 0) const noexcept {
        if (type == Type::Number) return is_int ? ival : static_cast<int64_t>(nval);
        if (type == Type::Bool) return bval ? 1 : 0;
        return def;
    }
    int as_int(int def = 0) const noexcept { return static_cast<int>(as_i64(def)); }
    uint32_t as_u32(uint32_t def = 0u) const noexcept {
        const int64_t v = as_i64(static_cast<int64_t>(def));
        return (v >= 0) ? static_cast<uint32_t>(v) : def;
    }
    double as_double(double def = 0.0) const noexcept {
        if (type == Type::Number) return nval;
        if (type == Type::Bool) return bval ? 1.0 : 0.0;
        return def;
    }
    float as_float(float def = 0.0f) const noexcept { return static_cast<float>(as_double(def)); }
    std::string as_string(std::string_view def = {}) const {
        if (type == Type::String) return sval;
        return std::string(def);
    }

    const JsonValue* get(std::string_view key) const noexcept;
    JsonValue* get_mut(std::string_view key) noexcept;
    bool contains(std::string_view key) const noexcept { return get(key) != nullptr; }

    JsonValue& set(std::string key, JsonValue val);
    JsonValue& push(JsonValue val) {
        if (type != Type::Array) type = Type::Array;
        arr.push_back(std::move(val));
        return arr.back();
    }

    std::string str(std::string_view key, std::string_view def = {}) const {
        if (const auto* v = get(key)) return v->as_string(def);
        return std::string(def);
    }
    bool flag(std::string_view key, bool def = false) const noexcept {
        if (const auto* v = get(key)) return v->as_bool(def);
        return def;
    }
    int64_t i64(std::string_view key, int64_t def = 0) const noexcept {
        if (const auto* v = get(key)) return v->as_i64(def);
        return def;
    }
    int int_val(std::string_view key, int def = 0) const noexcept {
        if (const auto* v = get(key)) return v->as_int(def);
        return def;
    }
    uint32_t u32(std::string_view key, uint32_t def = 0u) const noexcept {
        if (const auto* v = get(key)) return v->as_u32(def);
        return def;
    }
    double num(std::string_view key, double def = 0.0) const noexcept {
        if (const auto* v = get(key)) return v->as_double(def);
        return def;
    }
    float flt(std::string_view key, float def = 0.0f) const noexcept {
        if (const auto* v = get(key)) return v->as_float(def);
        return def;
    }

    bool read_vec3(std::array<float, 3>& out) const noexcept;
    bool read_u8_rgb(std::array<uint8_t, 3>& out) const noexcept;
    bool read_mat3(std::array<float, 9>& out) const noexcept;

    static JsonValue vec3(const std::array<float, 3>& v);
    static JsonValue u8_rgb(const std::array<uint8_t, 3>& c);
    static JsonValue mat3(const std::array<float, 9>& m);
};

bool parse_json(std::string_view text, JsonValue& out, std::string* out_err = nullptr);
std::string dump_json(const JsonValue& v, bool pretty = false);

} // namespace sdf_studio::agent
