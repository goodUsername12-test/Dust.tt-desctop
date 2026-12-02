#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace dustcode {

class Json {
public:
    using Array = std::vector<Json>;
    using Object = std::vector<std::pair<std::string, Json>>;

    enum class Type {
        Null,
        Bool,
        Int,
        Double,
        String,
        Array,
        Object
    };

    Json() noexcept : data_(std::monostate{}) {}
    Json(std::nullptr_t) noexcept : data_(std::monostate{}) {}
    Json(bool value) noexcept : data_(value) {}
    Json(int value) noexcept : data_(static_cast<int64_t>(value)) {}
    Json(int64_t value) noexcept : data_(value) {}
    Json(uint64_t value) noexcept : data_(static_cast<int64_t>(value)) {}
    Json(double value) noexcept : data_(value) {}
    Json(const char* value) : data_(value ? std::string(value) : std::string()) {}
    Json(std::string value) : data_(std::move(value)) {}
    Json(std::string_view value) : data_(std::string(value)) {}
    Json(Array value) : data_(std::move(value)) {}
    Json(Object value) : data_(std::move(value)) {}

    static Json array() { return Json(Array{}); }
    static Json object() { return Json(Object{}); }

    Type type() const noexcept;
    bool is_null() const noexcept { return type() == Type::Null; }
    bool is_bool() const noexcept { return type() == Type::Bool; }
    bool is_int() const noexcept { return type() == Type::Int; }
    bool is_double() const noexcept { return type() == Type::Double; }
    bool is_number() const noexcept { return is_int() || is_double(); }
    bool is_string() const noexcept { return type() == Type::String; }
    bool is_array() const noexcept { return type() == Type::Array; }
    bool is_object() const noexcept { return type() == Type::Object; }

    bool as_bool(bool fallback = false) const noexcept;
    int64_t as_int(int64_t fallback = 0) const noexcept;
    double as_double(double fallback = 0.0) const noexcept;
    const std::string& as_string() const noexcept;
    std::string as_string_or(std::string_view fallback) const;
    const Array& as_array() const noexcept;
    Array& as_array_mut();
    const Object& as_object() const noexcept;
    Object& as_object_mut();

    // Object helpers (safe, never throws on missing keys)
    bool contains(std::string_view key) const noexcept;
    const Json& get(std::string_view key) const noexcept;
    Json* find_mut(std::string_view key) noexcept;
    void set(std::string key, Json value);
    bool erase(std::string_view key);

    // Array helpers
    size_t size() const noexcept;
    bool empty() const noexcept { return size() == 0; }
    void push_back(Json value);
    const Json& at_index(size_t idx) const noexcept;

    // Serialization
    std::string dump(int indent = -1) const;

    // Parsing (RFC 8259, depth-bounded)
    static std::optional<Json> parse(std::string_view input, std::string* error_out = nullptr);

    bool operator==(const Json& other) const;
    bool operator!=(const Json& other) const { return !(*this == other); }

private:
    using Variant = std::variant<std::monostate, bool, int64_t, double, std::string, Array, Object>;
    Variant data_;

    void dump_impl(std::string& out, int indent, int depth) const;
};

}  // namespace dustcode
