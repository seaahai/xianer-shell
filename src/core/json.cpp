#include "core/json.h"

#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace xs {
namespace {

constexpr int kMaxDepth = 64;

bool IsDigit(char c) noexcept { return c >= '0' && c <= '9'; }

int HexValue(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void AppendUtf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

class Parser {
public:
    explicit Parser(std::string_view text) : text_(text) {}

    bool Run(JsonValue& out) {
        SkipSpace();
        if (!ParseValue(out, 0)) return false;
        SkipSpace();
        if (pos_ != text_.size()) return Fail("trailing characters after JSON value");
        return true;
    }

    const std::string& error() const noexcept { return error_; }

private:
    bool Fail(const char* what) {
        if (error_.empty()) {
            error_ = std::string(what) + " at offset " + std::to_string(pos_);
        }
        return false;
    }

    void SkipSpace() {
        while (pos_ < text_.size()) {
            const char c = text_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool ParseValue(JsonValue& out, int depth) {
        if (depth > kMaxDepth) return Fail("nesting too deep");
        if (pos_ >= text_.size()) return Fail("unexpected end of input");

        switch (text_[pos_]) {
            case '{':
                return ParseObject(out, depth);
            case '[':
                return ParseArray(out, depth);
            case '"': {
                std::string s;
                if (!ParseString(s)) return false;
                out = JsonValue(std::move(s));
                return true;
            }
            case 't':
                if (text_.compare(pos_, 4, "true") == 0) {
                    pos_ += 4;
                    out = JsonValue(true);
                    return true;
                }
                return Fail("invalid literal");
            case 'f':
                if (text_.compare(pos_, 5, "false") == 0) {
                    pos_ += 5;
                    out = JsonValue(false);
                    return true;
                }
                return Fail("invalid literal");
            case 'n':
                if (text_.compare(pos_, 4, "null") == 0) {
                    pos_ += 4;
                    out = JsonValue();
                    return true;
                }
                return Fail("invalid literal");
            default:
                return ParseNumber(out);
        }
    }

    bool ParseNumber(JsonValue& out) {
        const size_t start = pos_;
        if (pos_ < text_.size() && text_[pos_] == '-') ++pos_;
        if (pos_ >= text_.size()) return Fail("invalid number");

        if (text_[pos_] == '0') {
            ++pos_;
        } else if (text_[pos_] >= '1' && text_[pos_] <= '9') {
            while (pos_ < text_.size() && IsDigit(text_[pos_])) ++pos_;
        } else {
            return Fail("invalid value");
        }

        if (pos_ < text_.size() && text_[pos_] == '.') {
            ++pos_;
            const size_t digits = pos_;
            while (pos_ < text_.size() && IsDigit(text_[pos_])) ++pos_;
            if (pos_ == digits) return Fail("invalid number fraction");
        }
        if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) ++pos_;
            const size_t digits = pos_;
            while (pos_ < text_.size() && IsDigit(text_[pos_])) ++pos_;
            if (pos_ == digits) return Fail("invalid number exponent");
        }

        const char* first = text_.data() + start;
        const char* last = text_.data() + pos_;
        double value = 0.0;
        const auto res = std::from_chars(first, last, value);
        if (res.ec == std::errc::result_out_of_range) return Fail("number out of range");
        if (res.ec != std::errc() || res.ptr != last) return Fail("invalid number");
        out = JsonValue(value);
        return true;
    }

    bool ParseHex4(uint32_t& cp) {
        if (pos_ + 4 > text_.size()) return Fail("truncated unicode escape");
        cp = 0;
        for (int i = 0; i < 4; ++i) {
            const int v = HexValue(text_[pos_ + static_cast<size_t>(i)]);
            if (v < 0) return Fail("invalid unicode escape");
            cp = (cp << 4) | static_cast<uint32_t>(v);
        }
        pos_ += 4;
        return true;
    }

    bool ParseString(std::string& out) {
        if (pos_ >= text_.size() || text_[pos_] != '"') return Fail("expected string");
        ++pos_;
        for (;;) {
            if (pos_ >= text_.size()) return Fail("unterminated string");
            const unsigned char c = static_cast<unsigned char>(text_[pos_++]);
            if (c == '"') return true;
            if (c < 0x20) return Fail("unescaped control character in string");
            if (c != '\\') {
                out.push_back(static_cast<char>(c));
                continue;
            }
            if (pos_ >= text_.size()) return Fail("unterminated escape");
            const char e = text_[pos_++];
            switch (e) {
                case '"':
                    out.push_back('"');
                    break;
                case '\\':
                    out.push_back('\\');
                    break;
                case '/':
                    out.push_back('/');
                    break;
                case 'b':
                    out.push_back('\b');
                    break;
                case 'f':
                    out.push_back('\f');
                    break;
                case 'n':
                    out.push_back('\n');
                    break;
                case 'r':
                    out.push_back('\r');
                    break;
                case 't':
                    out.push_back('\t');
                    break;
                case 'u': {
                    uint32_t cp = 0;
                    if (!ParseHex4(cp)) return false;
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        // 高代理项必须紧跟一个 \uXXXX 低代理项
                        if (pos_ + 1 >= text_.size() || text_[pos_] != '\\' || text_[pos_ + 1] != 'u') {
                            return Fail("unpaired high surrogate");
                        }
                        pos_ += 2;
                        uint32_t low = 0;
                        if (!ParseHex4(low)) return false;
                        if (low < 0xDC00 || low > 0xDFFF) return Fail("invalid low surrogate");
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                        return Fail("unpaired low surrogate");
                    }
                    AppendUtf8(out, cp);
                    break;
                }
                default:
                    return Fail("invalid escape sequence");
            }
        }
    }

    bool ParseArray(JsonValue& out, int depth) {
        ++pos_;  // '['
        JsonValue::Array arr;
        SkipSpace();
        if (pos_ < text_.size() && text_[pos_] == ']') {
            ++pos_;
            out = JsonValue(std::move(arr));
            return true;
        }
        for (;;) {
            SkipSpace();
            JsonValue value;
            if (!ParseValue(value, depth + 1)) return false;
            arr.push_back(std::move(value));
            SkipSpace();
            if (pos_ >= text_.size()) return Fail("unterminated array");
            if (text_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (text_[pos_] == ']') {
                ++pos_;
                break;
            }
            return Fail("expected ',' or ']'");
        }
        out = JsonValue(std::move(arr));
        return true;
    }

    bool ParseObject(JsonValue& out, int depth) {
        ++pos_;  // '{'
        JsonValue::Object obj;
        SkipSpace();
        if (pos_ < text_.size() && text_[pos_] == '}') {
            ++pos_;
            out = JsonValue(std::move(obj));
            return true;
        }
        for (;;) {
            SkipSpace();
            std::string key;
            if (!ParseString(key)) return false;
            SkipSpace();
            if (pos_ >= text_.size() || text_[pos_] != ':') return Fail("expected ':'");
            ++pos_;
            SkipSpace();
            JsonValue value;
            if (!ParseValue(value, depth + 1)) return false;

            // 重复键后者覆盖前者（与常见 JSON 实现一致）
            bool replaced = false;
            for (auto& member : obj) {
                if (std::string_view(member.first) == key) {
                    member.second = std::move(value);
                    replaced = true;
                    break;
                }
            }
            if (!replaced) obj.emplace_back(std::move(key), std::move(value));

            SkipSpace();
            if (pos_ >= text_.size()) return Fail("unterminated object");
            if (text_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (text_[pos_] == '}') {
                ++pos_;
                break;
            }
            return Fail("expected ',' or '}'");
        }
        out = JsonValue(std::move(obj));
        return true;
    }

    std::string_view text_;
    size_t pos_ = 0;
    std::string error_;
};

void DumpString(const std::string& s, std::string& out) {
    out.push_back('"');
    for (const char ch : s) {
        const unsigned char c = static_cast<unsigned char>(ch);
        switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (c < 0x20) {
                    char buf[8]{};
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

void DumpNumber(double v, std::string& out) {
    if (!std::isfinite(v)) {
        out += "null";
        return;
    }
    if (v == std::floor(v) && std::fabs(v) <= 9007199254740992.0) {
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(v));
        out += buf;
        return;
    }
    char buf[40]{};
    const auto res = std::to_chars(buf, buf + sizeof(buf), v);
    if (res.ec == std::errc()) {
        out.append(buf, res.ptr);
    } else {
        out += "null";
    }
}

void Newline(std::string& out, int indent, int level) {
    if (indent <= 0) return;
    out.push_back('\n');
    out.append(static_cast<size_t>(indent) * static_cast<size_t>(level), ' ');
}

void DumpValue(const JsonValue& v, std::string& out, int indent, int level) {
    switch (v.type()) {
        case JsonValue::Type::Null:
            out += "null";
            break;
        case JsonValue::Type::Bool:
            out += v.as_bool() ? "true" : "false";
            break;
        case JsonValue::Type::Number:
            DumpNumber(v.as_number(), out);
            break;
        case JsonValue::Type::String:
            DumpString(v.as_string(), out);
            break;
        case JsonValue::Type::Array: {
            const auto& items = v.items();
            if (items.empty()) {
                out += "[]";
                break;
            }
            out.push_back('[');
            for (size_t i = 0; i < items.size(); ++i) {
                if (i > 0) out.push_back(',');
                Newline(out, indent, level + 1);
                DumpValue(items[i], out, indent, level + 1);
            }
            Newline(out, indent, level);
            out.push_back(']');
            break;
        }
        case JsonValue::Type::Object: {
            const auto& members = v.members();
            if (members.empty()) {
                out += "{}";
                break;
            }
            out.push_back('{');
            for (size_t i = 0; i < members.size(); ++i) {
                if (i > 0) out.push_back(',');
                Newline(out, indent, level + 1);
                DumpString(members[i].first, out);
                out += indent > 0 ? ": " : ":";
                DumpValue(members[i].second, out, indent, level + 1);
            }
            Newline(out, indent, level);
            out.push_back('}');
            break;
        }
    }
}

}  // namespace

bool JsonValue::as_bool(bool fallback) const noexcept {
    return type_ == Type::Bool ? bool_ : fallback;
}

double JsonValue::as_number(double fallback) const noexcept {
    return type_ == Type::Number ? number_ : fallback;
}

const std::string& JsonValue::as_string() const noexcept {
    static const std::string kEmpty;
    return type_ == Type::String ? string_ : kEmpty;
}

const JsonValue::Array& JsonValue::items() const noexcept {
    static const Array kEmpty;
    return type_ == Type::Array ? array_ : kEmpty;
}

JsonValue::Array& JsonValue::items() noexcept {
    if (type_ != Type::Array) *this = JsonValue(Array{});
    return array_;
}

const JsonValue::Object& JsonValue::members() const noexcept {
    static const Object kEmpty;
    return type_ == Type::Object ? object_ : kEmpty;
}

JsonValue::Object& JsonValue::members() noexcept {
    if (type_ != Type::Object) *this = JsonValue(Object{});
    return object_;
}

const JsonValue* JsonValue::Find(std::string_view key) const noexcept {
    if (type_ != Type::Object) return nullptr;
    for (const auto& member : object_) {
        if (std::string_view(member.first) == key) return &member.second;
    }
    return nullptr;
}

JsonValue* JsonValue::Find(std::string_view key) noexcept {
    if (type_ != Type::Object) return nullptr;
    for (auto& member : object_) {
        if (std::string_view(member.first) == key) return &member.second;
    }
    return nullptr;
}

JsonValue& JsonValue::operator[](std::string_view key) {
    if (type_ != Type::Object) *this = JsonValue(Object{});
    for (auto& member : object_) {
        if (std::string_view(member.first) == key) return member.second;
    }
    object_.emplace_back(std::string(key), JsonValue());
    return object_.back().second;
}

std::string JsonValue::Dump(int indent) const {
    std::string out;
    DumpValue(*this, out, indent, 0);
    out.push_back('\n');
    return out;
}

bool JsonValue::Parse(std::string_view text, JsonValue& out, std::string* error) {
    Parser parser(text);
    JsonValue parsed;
    if (!parser.Run(parsed)) {
        if (error) *error = parser.error();
        return false;
    }
    out = std::move(parsed);
    return true;
}

}  // namespace xs
