#include "dustcode/json.hpp"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <stdexcept>

namespace dustcode {
namespace {

constexpr int kMaxParseDepth = 128;

const Json kNullJson{};
const std::string kEmptyString{};
const Json::Array kEmptyArray{};
const Json::Object kEmptyObject{};

void append_escaped_string(std::string& out, std::string_view s) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
}

void append_utf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out.push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        // Replacement character U+FFFD
        out += "\xEF\xBF\xBD";
    }
}

class Parser {
public:
    explicit Parser(std::string_view input) : input_(input), pos_(0) {}

    std::optional<Json> parse_root() {
        skip_ws();
        auto val = parse_value(0);
        if (!val) return std::nullopt;
        skip_ws();
        if (pos_ != input_.size()) {
            error_ = "Unexpected trailing characters at offset " + std::to_string(pos_);
            return std::nullopt;
        }
        return val;
    }

    const std::string& error() const { return error_; }

private:
    std::string_view input_;
    size_t pos_;
    std::string error_;

    void skip_ws() noexcept {
        while (pos_ < input_.size()) {
            char c = input_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    std::optional<Json> parse_value(int depth) {
        if (depth > kMaxParseDepth) {
            error_ = "JSON nesting depth exceeded maximum (" + std::to_string(kMaxParseDepth) + ")";
            return std::nullopt;
        }
        skip_ws();
        if (pos_ >= input_.size()) {
            error_ = "Unexpected end of JSON input";
            return std::nullopt;
        }
        char c = input_[pos_];
        switch (c) {
            case 'n': return parse_literal("null", Json(nullptr));
            case 't': return parse_literal("true", Json(true));
            case 'f': return parse_literal("false", Json(false));
            case '"': {
                auto s = parse_string();
                if (!s) return std::nullopt;
                return Json(std::move(*s));
            }
            case '[': return parse_array(depth + 1);
            case '{': return parse_object(depth + 1);
            default:
                if (c == '-' || (c >= '0' && c <= '9')) {
                    return parse_number();
                }
                error_ = std::string("Unexpected character '") + c + "' at offset " + std::to_string(pos_);
                return std::nullopt;
        }
    }

    std::optional<Json> parse_literal(std::string_view lit, Json val) {
        if (input_.substr(pos_, lit.size()) == lit) {
            pos_ += lit.size();
            return val;
        }
        error_ = "Invalid literal at offset " + std::to_string(pos_);
        return std::nullopt;
    }

    std::optional<uint16_t> parse_hex4() {
        if (pos_ + 4 > input_.size()) {
            error_ = "Truncated \\uXXXX escape at offset " + std::to_string(pos_);
            return std::nullopt;
        }
        uint16_t val = 0;
        for (int i = 0; i < 4; ++i) {
            char c = input_[pos_++];
            val <<= 4;
            if (c >= '0' && c <= '9') val |= static_cast<uint16_t>(c - '0');
            else if (c >= 'a' && c <= 'f') val |= static_cast<uint16_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') val |= static_cast<uint16_t>(c - 'A' + 10);
            else {
                error_ = "Invalid hex digit in \\uXXXX escape at offset " + std::to_string(pos_ - 1);
                return std::nullopt;
            }
        }
        return val;
    }

    std::optional<std::string> parse_string() {
        if (pos_ >= input_.size() || input_[pos_] != '"') {
            error_ = "Expected '\"' at offset " + std::to_string(pos_);
            return std::nullopt;
        }
        ++pos_;
        std::string out;
        while (pos_ < input_.size()) {
            unsigned char c = static_cast<unsigned char>(input_[pos_++]);
            if (c == '"') {
                return out;
            }
            if (c < 0x20) {
                error_ = "Unescaped control character in string at offset " + std::to_string(pos_ - 1);
                return std::nullopt;
            }
            if (c != '\\') {
                out.push_back(static_cast<char>(c));
                continue;
            }
            if (pos_ >= input_.size()) {
                error_ = "Unterminated escape sequence";
                return std::nullopt;
            }
            char esc = input_[pos_++];
            switch (esc) {
                case '"':  out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/':  out.push_back('/'); break;
                case 'b':  out.push_back('\b'); break;
                case 'f':  out.push_back('\f'); break;
                case 'n':  out.push_back('\n'); break;
                case 'r':  out.push_back('\r'); break;
                case 't':  out.push_back('\t'); break;
                case 'u': {
                    auto h1 = parse_hex4();
                    if (!h1) return std::nullopt;
                    uint32_t cp = *h1;
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        if (pos_ + 2 <= input_.size() && input_[pos_] == '\\' && input_[pos_ + 1] == 'u') {
                            pos_ += 2;
                            auto h2 = parse_hex4();
                            if (!h2) return std::nullopt;
                            if (*h2 >= 0xDC00 && *h2 <= 0xDFFF) {
                                cp = 0x10000u + (((cp - 0xD800u) << 10) | (*h2 - 0xDC00u));
                            } else {
                                cp = 0xFFFDu;
                            }
                        } else {
                            cp = 0xFFFDu;
                        }
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                        cp = 0xFFFDu;
                    }
                    append_utf8(out, cp);
                    break;
                }
                default:
                    error_ = std::string("Invalid escape sequence \\") + esc + " at offset " + std::to_string(pos_ - 1);
                    return std::nullopt;
            }
        }
        error_ = "Unterminated JSON string";
        return std::nullopt;
    }

    std::optional<Json> parse_number() {
        size_t start = pos_;
        bool is_float = false;

        if (pos_ < input_.size() && input_[pos_] == '-') ++pos_;
        if (pos_ >= input_.size()) {
            error_ = "Invalid number at offset " + std::to_string(start);
            return std::nullopt;
        }
        if (input_[pos_] == '0') {
            ++pos_;
            if (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
                error_ = "Leading zero in number at offset " + std::to_string(start);
                return std::nullopt;
            }
        } else if (input_[pos_] >= '1' && input_[pos_] <= '9') {
            while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') ++pos_;
        } else {
            error_ = "Invalid number digit at offset " + std::to_string(pos_);
            return std::nullopt;
        }

        if (pos_ < input_.size() && input_[pos_] == '.') {
            is_float = true;
            ++pos_;
            if (pos_ >= input_.size() || input_[pos_] < '0' || input_[pos_] > '9') {
                error_ = "Missing fractional digits at offset " + std::to_string(pos_);
                return std::nullopt;
            }
            while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') ++pos_;
        }

        if (pos_ < input_.size() && (input_[pos_] == 'e' || input_[pos_] == 'E')) {
            is_float = true;
            ++pos_;
            if (pos_ < input_.size() && (input_[pos_] == '+' || input_[pos_] == '-')) ++pos_;
            if (pos_ >= input_.size() || input_[pos_] < '0' || input_[pos_] > '9') {
                error_ = "Missing exponent digits at offset " + std::to_string(pos_);
                return std::nullopt;
            }
            while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') ++pos_;
        }

        std::string_view token = input_.substr(start, pos_ - start);
        if (!is_float) {
            int64_t ival = 0;
            auto res = std::from_chars(token.data(), token.data() + token.size(), ival);
            if (res.ec == std::errc() && res.ptr == token.data() + token.size()) {
                return Json(ival);
            }
        }

        std::string tmp(token);
        char* endptr = nullptr;
        double dval = std::strtod(tmp.c_str(), &endptr);
        if (endptr != tmp.c_str() + tmp.size() || !std::isfinite(dval)) {
            error_ = "Number out of range at offset " + std::to_string(start);
            return std::nullopt;
        }
        return Json(dval);
    }

    std::optional<Json> parse_array(int depth) {
        ++pos_;  // '['
        Json::Array arr;
        skip_ws();
        if (pos_ < input_.size() && input_[pos_] == ']') {
            ++pos_;
            return Json(std::move(arr));
        }
        while (pos_ < input_.size()) {
            auto elem = parse_value(depth);
            if (!elem) return std::nullopt;
            arr.push_back(std::move(*elem));
            skip_ws();
            if (pos_ >= input_.size()) {
                error_ = "Unterminated JSON array";
                return std::nullopt;
            }
            if (input_[pos_] == ']') {
                ++pos_;
                return Json(std::move(arr));
            }
            if (input_[pos_] != ',') {
                error_ = "Expected ',' or ']' in array at offset " + std::to_string(pos_);
                return std::nullopt;
            }
            ++pos_;
        }
        error_ = "Unterminated JSON array";
        return std::nullopt;
    }

    std::optional<Json> parse_object(int depth) {
        ++pos_;  // '{'
        Json obj = Json::object();
        skip_ws();
        if (pos_ < input_.size() && input_[pos_] == '}') {
            ++pos_;
            return obj;
        }
        while (pos_ < input_.size()) {
            skip_ws();
            auto key = parse_string();
            if (!key) return std::nullopt;
            skip_ws();
            if (pos_ >= input_.size() || input_[pos_] != ':') {
                error_ = "Expected ':' after object key at offset " + std::to_string(pos_);
                return std::nullopt;
            }
            ++pos_;
            auto val = parse_value(depth);
            if (!val) return std::nullopt;
            obj.set(std::move(*key), std::move(*val));
            skip_ws();
            if (pos_ >= input_.size()) {
                error_ = "Unterminated JSON object";
                return std::nullopt;
            }
            if (input_[pos_] == '}') {
                ++pos_;
                return obj;
            }
            if (input_[pos_] != ',') {
                error_ = "Expected ',' or '}' in object at offset " + std::to_string(pos_);
                return std::nullopt;
            }
            ++pos_;
        }
        error_ = "Unterminated JSON object";
        return std::nullopt;
    }
};

}  // namespace

Json::Type Json::type() const noexcept {
    switch (data_.index()) {
        case 0: return Type::Null;
        case 1: return Type::Bool;
        case 2: return Type::Int;
        case 3: return Type::Double;
        case 4: return Type::String;
        case 5: return Type::Array;
        case 6: return Type::Object;
        default: return Type::Null;
    }
}

bool Json::as_bool(bool fallback) const noexcept {
    if (auto* v = std::get_if<bool>(&data_)) return *v;
    return fallback;
}

int64_t Json::as_int(int64_t fallback) const noexcept {
    if (auto* v = std::get_if<int64_t>(&data_)) return *v;
    if (auto* d = std::get_if<double>(&data_)) {
        if (std::isfinite(*d)) return static_cast<int64_t>(*d);
    }
    return fallback;
}

double Json::as_double(double fallback) const noexcept {
    if (auto* d = std::get_if<double>(&data_)) return *d;
    if (auto* v = std::get_if<int64_t>(&data_)) return static_cast<double>(*v);
    return fallback;
}

const std::string& Json::as_string() const noexcept {
    if (auto* s = std::get_if<std::string>(&data_)) return *s;
    return kEmptyString;
}

std::string Json::as_string_or(std::string_view fallback) const {
    if (auto* s = std::get_if<std::string>(&data_)) return *s;
    return std::string(fallback);
}

const Json::Array& Json::as_array() const noexcept {
    if (auto* a = std::get_if<Array>(&data_)) return *a;
    return kEmptyArray;
}

Json::Array& Json::as_array_mut() {
    if (!is_array()) data_ = Array{};
    return std::get<Array>(data_);
}

const Json::Object& Json::as_object() const noexcept {
    if (auto* o = std::get_if<Object>(&data_)) return *o;
    return kEmptyObject;
}

Json::Object& Json::as_object_mut() {
    if (!is_object()) data_ = Object{};
    return std::get<Object>(data_);
}

bool Json::contains(std::string_view key) const noexcept {
    if (auto* o = std::get_if<Object>(&data_)) {
        for (const auto& kv : *o) {
            if (kv.first == key) return true;
        }
    }
    return false;
}

const Json& Json::get(std::string_view key) const noexcept {
    if (auto* o = std::get_if<Object>(&data_)) {
        for (const auto& kv : *o) {
            if (kv.first == key) return kv.second;
        }
    }
    return kNullJson;
}

Json* Json::find_mut(std::string_view key) noexcept {
    if (auto* o = std::get_if<Object>(&data_)) {
        for (auto& kv : *o) {
            if (kv.first == key) return &kv.second;
        }
    }
    return nullptr;
}

void Json::set(std::string key, Json value) {
    auto& obj = as_object_mut();
    for (auto& kv : obj) {
        if (kv.first == key) {
            kv.second = std::move(value);
            return;
        }
    }
    obj.emplace_back(std::move(key), std::move(value));
}

bool Json::erase(std::string_view key) {
    if (auto* o = std::get_if<Object>(&data_)) {
        for (auto it = o->begin(); it != o->end(); ++it) {
            if (it->first == key) {
                o->erase(it);
                return true;
            }
        }
    }
    return false;
}

size_t Json::size() const noexcept {
    if (auto* a = std::get_if<Array>(&data_)) return a->size();
    if (auto* o = std::get_if<Object>(&data_)) return o->size();
    if (auto* s = std::get_if<std::string>(&data_)) return s->size();
    return 0;
}

void Json::push_back(Json value) {
    as_array_mut().push_back(std::move(value));
}

const Json& Json::at_index(size_t idx) const noexcept {
    if (auto* a = std::get_if<Array>(&data_)) {
        if (idx < a->size()) return (*a)[idx];
    }
    return kNullJson;
}

std::string Json::dump(int indent) const {
    std::string out;
    dump_impl(out, indent, 0);
    return out;
}

void Json::dump_impl(std::string& out, int indent, int depth) const {
    switch (type()) {
        case Type::Null:
            out += "null";
            break;
        case Type::Bool:
            out += (std::get<bool>(data_) ? "true" : "false");
            break;
        case Type::Int:
            out += std::to_string(std::get<int64_t>(data_));
            break;
        case Type::Double: {
            double d = std::get<double>(data_);
            if (!std::isfinite(d)) {
                out += "null";
            } else {
                char buf[64];
                std::snprintf(buf, sizeof(buf), "%.15g", d);
                out += buf;
            }
            break;
        }
        case Type::String:
            append_escaped_string(out, std::get<std::string>(data_));
            break;
        case Type::Array: {
            const auto& arr = std::get<Array>(data_);
            if (arr.empty()) {
                out += "[]";
                break;
            }
            out.push_back('[');
            for (size_t i = 0; i < arr.size(); ++i) {
                if (i > 0) out.push_back(',');
                if (indent >= 0) {
                    out.push_back('\n');
                    out.append(static_cast<size_t>((depth + 1) * indent), ' ');
                }
                arr[i].dump_impl(out, indent, depth + 1);
            }
            if (indent >= 0) {
                out.push_back('\n');
                out.append(static_cast<size_t>(depth * indent), ' ');
            }
            out.push_back(']');
            break;
        }
        case Type::Object: {
            const auto& obj = std::get<Object>(data_);
            if (obj.empty()) {
                out += "{}";
                break;
            }
            out.push_back('{');
            for (size_t i = 0; i < obj.size(); ++i) {
                if (i > 0) out.push_back(',');
                if (indent >= 0) {
                    out.push_back('\n');
                    out.append(static_cast<size_t>((depth + 1) * indent), ' ');
                }
                append_escaped_string(out, obj[i].first);
                out.push_back(':');
                if (indent >= 0) out.push_back(' ');
                obj[i].second.dump_impl(out, indent, depth + 1);
            }
            if (indent >= 0) {
                out.push_back('\n');
                out.append(static_cast<size_t>(depth * indent), ' ');
            }
            out.push_back('}');
            break;
        }
    }
}

std::optional<Json> Json::parse(std::string_view input, std::string* error_out) {
    Parser parser(input);
    auto res = parser.parse_root();
    if (!res && error_out) {
        *error_out = parser.error();
    }
    return res;
}

bool Json::operator==(const Json& other) const {
    return data_ == other.data_;
}

}  // namespace dustcode
