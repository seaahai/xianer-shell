#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xs {

// 最小 JSON DOM：只覆盖设置文件与 REST 响应需要的特性，不引入第三方库。
// - 字符串统一用 UTF-8 存储；对象保持插入顺序，序列化结果稳定，便于人工查看与 diff
// - 解析器限制嵌套深度，拒绝尾随内容、非法转义与未配对的代理项
class JsonValue {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };

    using Array = std::vector<JsonValue>;
    using Member = std::pair<std::string, JsonValue>;
    using Object = std::vector<Member>;

    JsonValue() = default;
    explicit JsonValue(bool value) : type_(Type::Bool), bool_(value) {}
    explicit JsonValue(double value) : type_(Type::Number), number_(value) {}
    explicit JsonValue(std::string value) : type_(Type::String), string_(std::move(value)) {}
    explicit JsonValue(const char* value) : type_(Type::String), string_(value) {}
    explicit JsonValue(Array value) : type_(Type::Array), array_(std::move(value)) {}
    explicit JsonValue(Object value) : type_(Type::Object), object_(std::move(value)) {}

    static JsonValue MakeArray() { return JsonValue(Array{}); }
    static JsonValue MakeObject() { return JsonValue(Object{}); }

    Type type() const noexcept { return type_; }
    bool is_null() const noexcept { return type_ == Type::Null; }
    bool is_bool() const noexcept { return type_ == Type::Bool; }
    bool is_number() const noexcept { return type_ == Type::Number; }
    bool is_string() const noexcept { return type_ == Type::String; }
    bool is_array() const noexcept { return type_ == Type::Array; }
    bool is_object() const noexcept { return type_ == Type::Object; }

    bool as_bool(bool fallback = false) const noexcept;
    double as_number(double fallback = 0.0) const noexcept;
    const std::string& as_string() const noexcept;

    // 数组视图；类型不符时只读接口返回空数组，可写接口把值重置为空数组。
    const Array& items() const noexcept;
    Array& items() noexcept;
    // 对象视图；同上。
    const Object& members() const noexcept;
    Object& members() noexcept;

    // 查找对象成员；不存在或不是对象时返回 nullptr。
    const JsonValue* Find(std::string_view key) const noexcept;
    JsonValue* Find(std::string_view key) noexcept;
    // 取或建对象成员（值不是对象时先重置为空对象）。
    JsonValue& operator[](std::string_view key);

    // indent > 0：多行缩进；indent <= 0：紧凑单行。结果以换行结尾。
    std::string Dump(int indent = 2) const;

    // 解析失败返回 false，out 保持不变；error 可选，内容为原因加字节偏移。
    static bool Parse(std::string_view text, JsonValue& out, std::string* error = nullptr);

private:
    Type type_ = Type::Null;
    bool bool_ = false;
    double number_ = 0.0;
    std::string string_;
    Array array_;
    Object object_;
};

}  // namespace xs
