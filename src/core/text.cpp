#include "core/text.h"

#include "core/win.h"

namespace tidy {
namespace {

template <typename Char>
void AppendDecimalImpl(std::basic_string<Char>& out, std::uint64_t value, int minWidth) {
    Char digits[20]; // 2^64 - 1 has 20 decimal digits
    int count = 0;
    do {
        digits[count++] = static_cast<Char>('0' + value % 10);
        value /= 10;
    } while (value != 0);
    for (int i = count; i < minWidth; ++i) {
        out.push_back(static_cast<Char>('0'));
    }
    while (count > 0) {
        out.push_back(digits[--count]);
    }
}

// WideCharToMultiByte takes int lengths; nothing Tidy logs comes close.
constexpr std::size_t kMaxConvertUnits = 0x10000000;

} // namespace

void AppendDecimal(std::string& out, std::uint64_t value, int minWidth) {
    AppendDecimalImpl(out, value, minWidth);
}

void AppendDecimal(std::wstring& out, std::uint64_t value, int minWidth) {
    AppendDecimalImpl(out, value, minWidth);
}

void AppendUtf8(std::string& out, std::wstring_view text) {
    if (text.empty()) {
        return;
    }
    if (text.size() > kMaxConvertUnits) {
        text = text.substr(0, kMaxConvertUnits);
    }
    // One UTF-16 code unit becomes at most 3 UTF-8 bytes (a surrogate pair,
    // two units, becomes 4), so one conversion call into a worst-case buffer
    // is enough.
    const std::size_t start = out.size();
    const std::size_t capacity = text.size() * 3;
    out.resize(start + capacity);
    const int written =
        WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                            out.data() + start, static_cast<int>(capacity), nullptr, nullptr);
    out.resize(start + (written > 0 ? static_cast<std::size_t>(written) : 0));
}

bool EqualsIgnoreCase(std::wstring_view a, std::wstring_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    if (a.empty()) {
        return true;
    }
    if (a.size() > kMaxConvertUnits) {
        return false;
    }
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(),
                                static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

} // namespace tidy
