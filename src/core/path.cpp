#include "core/path.h"

#include "core/text.h"
#include "core/win.h"

namespace tidy {
namespace {

constexpr std::wstring_view kExtendedPrefix = L"\\\\?\\";
constexpr std::wstring_view kExtendedUncPrefix = L"\\\\?\\UNC\\";
constexpr std::wstring_view kDevicePrefix = L"\\\\.\\";

bool IsSeparator(wchar_t c) {
    return c == L'\\' || c == L'/';
}

bool StartsWith(std::wstring_view s, std::wstring_view prefix) {
    return s.size() >= prefix.size() && s.substr(0, prefix.size()) == prefix;
}

bool StartsWithIgnoreCase(std::wstring_view s, std::wstring_view prefix) {
    return s.size() >= prefix.size() && EqualsIgnoreCase(s.substr(0, prefix.size()), prefix);
}

wchar_t FoldAscii(wchar_t c) {
    return (c >= L'a' && c <= L'z') ? static_cast<wchar_t>(c - (L'a' - L'A')) : c;
}

std::wstring MapCase(std::wstring_view text, DWORD flag) {
    std::wstring out(text);
    if (out.empty() || out.size() > 0x7FFFFFFF) {
        return out;
    }
    LCMapStringEx(LOCALE_NAME_INVARIANT, flag, text.data(), static_cast<int>(text.size()),
                  out.data(), static_cast<int>(out.size()), nullptr, nullptr, 0);
    return out;
}

} // namespace

std::wstring ToExtendedPath(std::wstring_view path) {
    if (StartsWith(path, kExtendedPrefix) || StartsWith(path, kDevicePrefix)) {
        return std::wstring(path);
    }
    if (path.size() >= 2 && IsSeparator(path[0]) && IsSeparator(path[1])) {
        std::wstring out(kExtendedUncPrefix);
        out.append(path.substr(2));
        return out;
    }
    if (path.size() >= 3 && path[1] == L':' && IsSeparator(path[2])) {
        std::wstring out(kExtendedPrefix);
        out.append(path);
        return out;
    }
    return std::wstring(path);
}

std::wstring FromExtendedPath(std::wstring_view path) {
    if (StartsWithIgnoreCase(path, kExtendedUncPrefix)) {
        std::wstring out = L"\\\\";
        out.append(path.substr(kExtendedUncPrefix.size()));
        return out;
    }
    if (StartsWith(path, kExtendedPrefix)) {
        return std::wstring(path.substr(kExtendedPrefix.size()));
    }
    return std::wstring(path);
}

std::wstring NormalizeFolderPath(std::wstring_view input) {
    std::wstring source = FromExtendedPath(input);
    while (!source.empty() && (source.back() == L' ' || source.back() == L'\t')) {
        source.pop_back();
    }
    // Only absolute paths: a drive letter with a separator, or a UNC path.
    const bool drive = source.size() >= 3 && source[1] == L':' && IsSeparator(source[2]);
    const bool unc = source.size() >= 3 && IsSeparator(source[0]) && IsSeparator(source[1]);
    if (!drive && !unc) {
        return {};
    }
    std::wstring full(source.size() + 16, L'\0');
    for (int attempt = 0; attempt < 2; ++attempt) {
        const DWORD needed =
            GetFullPathNameW(source.c_str(), static_cast<DWORD>(full.size()), full.data(), nullptr);
        if (needed == 0) {
            return {};
        }
        if (needed < full.size()) {
            full.resize(needed);
            break;
        }
        full.resize(needed + 1);
        if (attempt == 1) {
            return {};
        }
    }
    while (full.size() > 3 && IsSeparator(full.back())) {
        full.pop_back();
    }
    if (full.size() == 2 && full[1] == L':') {
        full.push_back(L'\\');
    }
    return full;
}

std::wstring AbsolutePath(std::wstring_view path) {
    const std::wstring source(path);
    if (source.empty()) {
        return {};
    }
    const DWORD needed = GetFullPathNameW(source.c_str(), 0, nullptr, nullptr);
    if (needed == 0) {
        return {};
    }
    std::wstring full(needed, L'\0');
    const DWORD length = GetFullPathNameW(source.c_str(), needed, full.data(), nullptr);
    if (length == 0 || length >= needed) {
        return {};
    }
    full.resize(length);
    return full;
}

std::wstring_view FileNameOf(std::wstring_view path) {
    const std::size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring_view::npos ? path : path.substr(slash + 1);
}

std::wstring_view ParentOf(std::wstring_view path) {
    const std::size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring_view::npos) {
        return {};
    }
    // Keep the separator of a drive root: "C:\file" -> "C:\".
    if (slash == 2 && path.size() > 1 && path[1] == L':') {
        return path.substr(0, 3);
    }
    return path.substr(0, slash);
}

std::wstring_view ExtensionOf(std::wstring_view name) {
    const std::size_t dot = name.find_last_of(L'.');
    if (dot == std::wstring_view::npos || dot == 0) {
        return {};
    }
    return name.substr(dot + 1);
}

std::wstring_view StemOf(std::wstring_view name) {
    const std::size_t dot = name.find_last_of(L'.');
    if (dot == std::wstring_view::npos || dot == 0) {
        return name;
    }
    return name.substr(0, dot);
}

std::wstring ToUpperInvariant(std::wstring_view text) {
    return MapCase(text, LCMAP_UPPERCASE);
}

std::wstring ToLowerInvariant(std::wstring_view text) {
    return MapCase(text, LCMAP_LOWERCASE);
}

bool IsSameOrInside(std::wstring_view child, std::wstring_view parent) {
    while (parent.size() > 3 && IsSeparator(parent.back())) {
        parent.remove_suffix(1);
    }
    if (parent.empty() || child.size() < parent.size()) {
        return false;
    }
    if (!EqualsIgnoreCase(child.substr(0, parent.size()), parent)) {
        return false;
    }
    return child.size() == parent.size() || IsSeparator(child[parent.size()]) ||
           IsSeparator(parent.back());
}

std::size_t PathKeyHash::operator()(std::wstring_view s) const noexcept {
    // 64-bit FNV-1a over ASCII-folded UTF-16 code units.
    std::uint64_t hash = 14695981039346656037ull;
    for (const wchar_t c : s) {
        hash ^= static_cast<std::uint64_t>(FoldAscii(c));
        hash *= 1099511628211ull;
    }
    return static_cast<std::size_t>(hash);
}

bool PathKeyEqual::operator()(std::wstring_view a, std::wstring_view b) const noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (FoldAscii(a[i]) != FoldAscii(b[i])) {
            return false;
        }
    }
    return true;
}

} // namespace tidy
