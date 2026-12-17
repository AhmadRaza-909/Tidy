#include "core/json.h"

#include "core/text.h"

#include <cmath>

namespace tidy::json {
namespace {

constexpr int kMaxDepth = 64;

const std::wstring& EmptyString() {
    static const std::wstring empty;
    return empty;
}

// Decodes one UTF-8 sequence at s[i]; advances i. Invalid input -> U+FFFD.
std::uint32_t DecodeUtf8(std::string_view s, std::size_t& i) {
    const auto b0 = static_cast<unsigned char>(s[i++]);
    if (b0 < 0x80) {
        return b0;
    }
    int extra = 0;
    std::uint32_t cp = 0;
    std::uint32_t min = 0;
    if ((b0 & 0xE0) == 0xC0) {
        extra = 1, cp = b0 & 0x1F, min = 0x80;
    } else if ((b0 & 0xF0) == 0xE0) {
        extra = 2, cp = b0 & 0x0F, min = 0x800;
    } else if ((b0 & 0xF8) == 0xF0) {
        extra = 3, cp = b0 & 0x07, min = 0x10000;
    } else {
        return 0xFFFD;
    }
    for (int k = 0; k < extra; ++k) {
        if (i >= s.size() || (static_cast<unsigned char>(s[i]) & 0xC0) != 0x80) {
            return 0xFFFD;
        }
        cp = (cp << 6) | (static_cast<unsigned char>(s[i++]) & 0x3F);
    }
    if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
        return 0xFFFD;
    }
    return cp;
}

void AppendCodePoint(std::wstring& out, std::uint32_t cp) {
    if (cp >= 0x10000) {
        cp -= 0x10000;
        out.push_back(static_cast<wchar_t>(0xD800 + (cp >> 10)));
        out.push_back(static_cast<wchar_t>(0xDC00 + (cp & 0x3FF)));
    } else {
        out.push_back(static_cast<wchar_t>(cp));
    }
}

class Parser {
  public:
    Parser(std::string_view text, ParseError* error) : s_(text), error_(error) {}

    bool Document(Value& out) {
        if (s_.size() >= 3 && s_.substr(0, 3) == "\xEF\xBB\xBF") {
            pos_ = 3;
        }
        if (!ParseValue(out, 0)) {
            return false;
        }
        SkipSpace();
        return pos_ == s_.size() || Fail(L"unexpected text after the JSON value");
    }

  private:
    bool Fail(const wchar_t* message) {
        if (error_ != nullptr) {
            error_->offset = pos_;
            error_->message = message;
        }
        return false;
    }

    void SkipSpace() {
        while (pos_ < s_.size() &&
               (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' || s_[pos_] == '\n')) {
            ++pos_;
        }
    }

    bool Literal(std::string_view word) {
        if (s_.substr(pos_, word.size()) != word) {
            return Fail(L"invalid literal");
        }
        pos_ += word.size();
        return true;
    }

    bool ParseValue(Value& out, int depth) {
        if (depth > kMaxDepth) {
            return Fail(L"nesting too deep");
        }
        SkipSpace();
        if (pos_ >= s_.size()) {
            return Fail(L"unexpected end of input");
        }
        switch (s_[pos_]) {
        case '{':
            return ParseObject(out, depth);
        case '[':
            return ParseArray(out, depth);
        case '"': {
            std::wstring text;
            if (!ParseString(text)) {
                return false;
            }
            out = Value(std::move(text));
            return true;
        }
        case 't':
            out = Value(true);
            return Literal("true");
        case 'f':
            out = Value(false);
            return Literal("false");
        case 'n':
            out = Value();
            return Literal("null");
        default:
            return ParseNumber(out);
        }
    }

    bool ParseObject(Value& out, int depth) {
        ++pos_; // '{'
        out = Value::MakeObject();
        SkipSpace();
        if (pos_ < s_.size() && s_[pos_] == '}') {
            ++pos_;
            return true;
        }
        for (;;) {
            SkipSpace();
            if (pos_ >= s_.size() || s_[pos_] != '"') {
                return Fail(L"expected a key string");
            }
            std::wstring key;
            if (!ParseString(key)) {
                return false;
            }
            SkipSpace();
            if (pos_ >= s_.size() || s_[pos_] != ':') {
                return Fail(L"expected ':'");
            }
            ++pos_;
            Value member;
            if (!ParseValue(member, depth + 1)) {
                return false;
            }
            out.Set(key, std::move(member));
            SkipSpace();
            if (pos_ < s_.size() && s_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < s_.size() && s_[pos_] == '}') {
                ++pos_;
                return true;
            }
            return Fail(L"expected ',' or '}'");
        }
    }

    bool ParseArray(Value& out, int depth) {
        ++pos_; // '['
        out = Value::MakeArray();
        SkipSpace();
        if (pos_ < s_.size() && s_[pos_] == ']') {
            ++pos_;
            return true;
        }
        for (;;) {
            Value item;
            if (!ParseValue(item, depth + 1)) {
                return false;
            }
            out.Push(std::move(item));
            SkipSpace();
            if (pos_ < s_.size() && s_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < s_.size() && s_[pos_] == ']') {
                ++pos_;
                return true;
            }
            return Fail(L"expected ',' or ']'");
        }
    }

    bool Hex4(std::uint32_t& out) {
        if (pos_ + 4 > s_.size()) {
            return Fail(L"truncated \\u escape");
        }
        out = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = s_[pos_++];
            out <<= 4;
            if (c >= '0' && c <= '9') {
                out |= static_cast<std::uint32_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                out |= static_cast<std::uint32_t>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                out |= static_cast<std::uint32_t>(c - 'A' + 10);
            } else {
                return Fail(L"invalid \\u escape");
            }
        }
        return true;
    }

    bool ParseString(std::wstring& out) {
        ++pos_; // opening quote
        while (pos_ < s_.size()) {
            const char c = s_[pos_];
            if (c == '"') {
                ++pos_;
                return true;
            }
            if (static_cast<unsigned char>(c) < 0x20) {
                return Fail(L"control character in string");
            }
            if (c != '\\') {
                AppendCodePoint(out, DecodeUtf8(s_, pos_));
                continue;
            }
            if (++pos_ >= s_.size()) {
                break;
            }
            const char e = s_[pos_++];
            switch (e) {
            case '"':
                out.push_back(L'"');
                break;
            case '\\':
                out.push_back(L'\\');
                break;
            case '/':
                out.push_back(L'/');
                break;
            case 'b':
                out.push_back(L'\b');
                break;
            case 'f':
                out.push_back(L'\f');
                break;
            case 'n':
                out.push_back(L'\n');
                break;
            case 'r':
                out.push_back(L'\r');
                break;
            case 't':
                out.push_back(L'\t');
                break;
            case 'u': {
                // Code units are copied as-is, so a lone surrogate survives.
                std::uint32_t unit = 0;
                if (!Hex4(unit)) {
                    return false;
                }
                out.push_back(static_cast<wchar_t>(unit));
                break;
            }
            default:
                return Fail(L"invalid escape");
            }
        }
        return Fail(L"unterminated string");
    }

    bool ParseNumber(Value& out) {
        const std::size_t start = pos_;
        bool negative = false;
        if (pos_ < s_.size() && s_[pos_] == '-') {
            negative = true;
            ++pos_;
        }
        if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
            return Fail(L"invalid value");
        }
        std::uint64_t integer = 0;
        bool overflow = false;
        double value = 0;
        while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') {
            const auto digit = static_cast<std::uint64_t>(s_[pos_] - '0');
            if (integer > (UINT64_MAX - digit) / 10) {
                overflow = true;
            } else {
                integer = integer * 10 + digit;
            }
            value = value * 10 + static_cast<double>(digit);
            ++pos_;
        }
        bool isInteger = !overflow;
        if (pos_ < s_.size() && s_[pos_] == '.') {
            isInteger = false;
            ++pos_;
            double scale = 0.1;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
                return Fail(L"invalid number");
            }
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') {
                value += scale * (s_[pos_] - '0');
                scale /= 10;
                ++pos_;
            }
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            isInteger = false;
            ++pos_;
            bool negativeExponent = false;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) {
                negativeExponent = s_[pos_] == '-';
                ++pos_;
            }
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
                return Fail(L"invalid exponent");
            }
            int exponent = 0;
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') {
                exponent = exponent < 10000 ? exponent * 10 + (s_[pos_] - '0') : exponent;
                ++pos_;
            }
            value *= std::pow(10.0, negativeExponent ? -exponent : exponent);
        }
        if (isInteger && integer <= static_cast<std::uint64_t>(INT64_MAX)) {
            const auto signedValue = static_cast<std::int64_t>(integer);
            out = Value(negative ? -signedValue : signedValue);
        } else {
            out = Value(negative ? -value : value);
        }
        return pos_ > start;
    }

    std::string_view s_;
    std::size_t pos_ = 0;
    ParseError* error_;
};

void AppendEscaped(std::string& out, const std::wstring& text) {
    static const char kHex[] = "0123456789abcdef";
    out.push_back('"');
    for (std::size_t i = 0; i < text.size(); ++i) {
        const wchar_t c = text[i];
        const auto u = static_cast<std::uint32_t>(static_cast<std::uint16_t>(c));
        if (c == L'"' || c == L'\\') {
            out.push_back('\\');
            out.push_back(static_cast<char>(c));
        } else if (u < 0x20 || (u >= 0xD800 && u <= 0xDFFF)) {
            bool paired = false;
            if (u >= 0xD800 && u <= 0xDBFF && i + 1 < text.size()) {
                const auto next =
                    static_cast<std::uint32_t>(static_cast<std::uint16_t>(text[i + 1]));
                if (next >= 0xDC00 && next <= 0xDFFF) {
                    const std::uint32_t cp = 0x10000 + ((u - 0xD800) << 10) + (next - 0xDC00);
                    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
                    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
                    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    ++i;
                    paired = true;
                }
            }
            if (!paired) {
                out.append("\\u");
                out.push_back(kHex[(u >> 12) & 0xF]);
                out.push_back(kHex[(u >> 8) & 0xF]);
                out.push_back(kHex[(u >> 4) & 0xF]);
                out.push_back(kHex[u & 0xF]);
            }
        } else if (u < 0x80) {
            out.push_back(static_cast<char>(u));
        } else if (u < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (u >> 6)));
            out.push_back(static_cast<char>(0x80 | (u & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xE0 | (u >> 12)));
            out.push_back(static_cast<char>(0x80 | ((u >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (u & 0x3F)));
        }
    }
    out.push_back('"');
}

void AppendNumber(std::string& out, const Value& v) {
    if (v.IsInteger()) {
        const std::int64_t i = v.AsInt();
        if (i < 0) {
            out.push_back('-');
            AppendDecimal(out, static_cast<std::uint64_t>(-(i + 1)) + 1);
        } else {
            AppendDecimal(out, static_cast<std::uint64_t>(i));
        }
        return;
    }
    double d = v.AsDouble();
    if (!std::isfinite(d)) {
        out.append("null");
        return;
    }
    if (d < 0) {
        out.push_back('-');
        d = -d;
    }
    // Fixed notation with up to 6 decimals; Tidy's own files only hold integers.
    const double whole = std::floor(d);
    auto fraction = static_cast<std::uint64_t>(std::llround((d - whole) * 1e6));
    std::uint64_t wholeDigits = static_cast<std::uint64_t>(whole);
    if (fraction >= 1000000) {
        fraction -= 1000000;
        ++wholeDigits;
    }
    AppendDecimal(out, wholeDigits);
    if (fraction != 0) {
        out.push_back('.');
        std::string digits;
        AppendDecimal(digits, fraction, 6);
        while (!digits.empty() && digits.back() == '0') {
            digits.pop_back();
        }
        out.append(digits);
    }
}

void Indent(std::string& out, int level) {
    out.push_back('\n');
    out.append(static_cast<std::size_t>(level) * 2, ' ');
}

void Write(const Value& v, std::string& out, bool pretty, int level) {
    switch (v.type()) {
    case Value::Type::Null:
        out.append("null");
        break;
    case Value::Type::Bool:
        out.append(v.AsBool() ? "true" : "false");
        break;
    case Value::Type::Number:
        AppendNumber(out, v);
        break;
    case Value::Type::String:
        AppendEscaped(out, v.AsString());
        break;
    case Value::Type::Array: {
        out.push_back('[');
        const auto& items = v.Items();
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (i > 0) {
                out.push_back(',');
            }
            if (pretty) {
                Indent(out, level + 1);
            }
            Write(items[i], out, pretty, level + 1);
        }
        if (pretty && !items.empty()) {
            Indent(out, level);
        }
        out.push_back(']');
        break;
    }
    case Value::Type::Object: {
        out.push_back('{');
        const std::size_t count = v.MemberCount();
        for (std::size_t i = 0; i < count; ++i) {
            if (i > 0) {
                out.push_back(',');
            }
            if (pretty) {
                Indent(out, level + 1);
            }
            AppendEscaped(out, v.KeyAt(i));
            out.append(pretty ? ": " : ":");
            Write(v.ValueAt(i), out, pretty, level + 1);
        }
        if (pretty && count != 0) {
            Indent(out, level);
        }
        out.push_back('}');
        break;
    }
    }
}

} // namespace

Value::Value(std::int64_t v)
    : type_(Type::Number), isInteger_(true), int_(v), double_(static_cast<double>(v)) {}

Value::Value(double v) : type_(Type::Number), double_(v) {
    if (std::isfinite(v) && std::floor(v) == v && std::fabs(v) < 9.0e15) {
        isInteger_ = true;
        int_ = static_cast<std::int64_t>(v);
    }
}

Value Value::MakeArray() {
    Value v;
    v.type_ = Type::Array;
    return v;
}

Value Value::MakeObject() {
    Value v;
    v.type_ = Type::Object;
    return v;
}

std::int64_t Value::AsInt(std::int64_t fallback) const {
    if (type_ != Type::Number) {
        return fallback;
    }
    if (isInteger_) {
        return int_;
    }
    if (!std::isfinite(double_) || std::fabs(double_) > 9.0e18) {
        return fallback;
    }
    return static_cast<std::int64_t>(double_);
}

double Value::AsDouble(double fallback) const {
    return type_ == Type::Number ? double_ : fallback;
}

const std::wstring& Value::AsString() const {
    return type_ == Type::String ? string_ : EmptyString();
}

void Value::Push(Value v) {
    type_ = Type::Array;
    items_.push_back(std::move(v));
}

const Value* Value::Find(std::wstring_view key) const {
    for (std::size_t i = 0; i < keys_.size(); ++i) {
        if (keys_[i] == key) {
            return &values_[i];
        }
    }
    return nullptr;
}

Value* Value::Find(std::wstring_view key) {
    for (std::size_t i = 0; i < keys_.size(); ++i) {
        if (keys_[i] == key) {
            return &values_[i];
        }
    }
    return nullptr;
}

Value& Value::Set(std::wstring_view key, Value v) {
    type_ = Type::Object;
    if (Value* existing = Find(key)) {
        *existing = std::move(v);
        return *existing;
    }
    keys_.emplace_back(key);
    values_.push_back(std::move(v));
    return values_.back();
}

bool Value::Remove(std::wstring_view key) {
    for (std::size_t i = 0; i < keys_.size(); ++i) {
        if (keys_[i] == key) {
            keys_.erase(keys_.begin() + static_cast<std::ptrdiff_t>(i));
            values_.erase(values_.begin() + static_cast<std::ptrdiff_t>(i));
            return true;
        }
    }
    return false;
}

bool Parse(std::string_view utf8, Value& out, ParseError* error) {
    Parser parser(utf8, error);
    Value result;
    if (!parser.Document(result)) {
        return false;
    }
    out = std::move(result);
    return true;
}

void Serialize(const Value& value, std::string& out, bool pretty) {
    Write(value, out, pretty, 0);
    if (pretty) {
        out.push_back('\n');
    }
}

std::wstring Utf8ToWide(std::string_view utf8) {
    std::wstring out;
    out.reserve(utf8.size());
    std::size_t i = 0;
    while (i < utf8.size()) {
        AppendCodePoint(out, DecodeUtf8(utf8, i));
    }
    return out;
}

} // namespace tidy::json
