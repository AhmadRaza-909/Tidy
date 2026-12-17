// Small JSON DOM: parser and serializer for config.json, history.jsonl and
// stats.json (SPEC.md section 2: custom parser, under about 400 lines).
//
// - Objects keep their key order, so a load/save round trip leaves the file
//   recognizable and unknown keys are preserved (SPEC.md section 7).
// - Strings are UTF-16 (Windows paths). Text is UTF-8; an unpaired surrogate
//   (legal in NTFS names) is written as a \uXXXX escape, so every file name
//   survives a round trip exactly.
// - Integers up to 2^63 are exact; other numbers are doubles.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace tidy::json {

class Value {
  public:
    enum class Type : std::uint8_t {
        Null,
        Bool,
        Number,
        String,
        Array,
        Object
    };

    Value() = default;
    Value(std::nullptr_t) {}
    Value(bool b) : type_(Type::Bool), bool_(b) {}
    Value(int v) : Value(static_cast<std::int64_t>(v)) {}
    Value(unsigned v) : Value(static_cast<std::int64_t>(v)) {}
    Value(long v) : Value(static_cast<std::int64_t>(v)) {}
    Value(unsigned long v) : Value(static_cast<std::int64_t>(v)) {}
    Value(std::int64_t v);
    Value(std::uint64_t v) : Value(static_cast<std::int64_t>(v)) {}
    Value(double v);
    Value(std::wstring s) : type_(Type::String), string_(std::move(s)) {}
    Value(std::wstring_view s) : type_(Type::String), string_(s) {}
    Value(const wchar_t* s) : type_(Type::String), string_(s) {}

    static Value MakeArray();
    static Value MakeObject();

    Type type() const { return type_; }
    bool IsNull() const { return type_ == Type::Null; }
    bool IsBool() const { return type_ == Type::Bool; }
    bool IsNumber() const { return type_ == Type::Number; }
    bool IsString() const { return type_ == Type::String; }
    bool IsArray() const { return type_ == Type::Array; }
    bool IsObject() const { return type_ == Type::Object; }
    bool IsInteger() const { return type_ == Type::Number && isInteger_; }

    bool AsBool(bool fallback = false) const { return IsBool() ? bool_ : fallback; }
    std::int64_t AsInt(std::int64_t fallback = 0) const;
    double AsDouble(double fallback = 0) const;
    const std::wstring& AsString() const; // empty string if not a string

    // Arrays
    const std::vector<Value>& Items() const { return items_; }
    std::vector<Value>& Items() { return items_; }
    void Push(Value v);

    // Objects (members in insertion order)
    std::size_t MemberCount() const { return keys_.size(); }
    const std::wstring& KeyAt(std::size_t i) const { return keys_[i]; }
    const Value& ValueAt(std::size_t i) const { return values_[i]; }
    const Value* Find(std::wstring_view key) const;
    Value* Find(std::wstring_view key);
    Value& Set(std::wstring_view key, Value v); // replaces or appends
    bool Remove(std::wstring_view key);

  private:
    Type type_ = Type::Null;
    bool bool_ = false;
    bool isInteger_ = false;
    std::int64_t int_ = 0;
    double double_ = 0;
    std::wstring string_;
    std::vector<Value> items_;
    std::vector<std::wstring> keys_; // object keys, parallel to values_
    std::vector<Value> values_;
};

struct ParseError {
    std::size_t offset = 0;
    std::wstring message;
};

// Parses one JSON document (RFC 8259) from UTF-8 text. A UTF-8 byte order
// mark is accepted. Nesting deeper than 64 levels is rejected.
bool Parse(std::string_view utf8, Value& out, ParseError* error = nullptr);

// Appends `value` as UTF-8. `pretty` adds newlines and two-space indents;
// otherwise the output is a single line (for JSON Lines files).
void Serialize(const Value& value, std::string& out, bool pretty = false);

// UTF-8 -> UTF-16 (invalid bytes become U+FFFD).
std::wstring Utf8ToWide(std::string_view utf8);

} // namespace tidy::json
