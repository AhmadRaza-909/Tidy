// JSON writer: UTF-8 output, compact (history.jsonl lines) or indented
// (config.json, stats.json), keys in insertion order.
#include "core/json.h"

#include "core/text.h"

#include <cmath>

namespace tidy::json {
namespace {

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

void Serialize(const Value& value, std::string& out, bool pretty) {
    Write(value, out, pretty, 0);
    if (pretty) {
        out.push_back('\n');
    }
}

} // namespace tidy::json
