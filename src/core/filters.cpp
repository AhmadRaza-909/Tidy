#include "core/filters.h"

#include "core/path.h"
#include "core/text.h"
#include "core/win.h"

namespace tidy {
namespace {

wchar_t Fold(wchar_t c) {
    if (c >= L'a' && c <= L'z') {
        return static_cast<wchar_t>(c - (L'a' - L'A'));
    }
    if (c < 0x80) {
        return c;
    }
    wchar_t upper = c;
    LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, &c, 1, &upper, 1, nullptr, nullptr, 0);
    return upper;
}

bool EndsWithIgnoreCase(std::wstring_view text, std::wstring_view suffix) {
    return text.size() >= suffix.size() &&
           EqualsIgnoreCase(text.substr(text.size() - suffix.size()), suffix);
}

bool StartsWithIgnoreCase(std::wstring_view text, std::wstring_view prefix) {
    return text.size() >= prefix.size() && EqualsIgnoreCase(text.substr(0, prefix.size()), prefix);
}

} // namespace

bool GlobMatch(std::wstring_view pattern, std::wstring_view text) {
    // Iterative matcher with single-star backtracking: O(n * m) worst case,
    // no recursion, no allocation.
    std::size_t p = 0;
    std::size_t t = 0;
    std::size_t starP = std::wstring_view::npos;
    std::size_t starT = 0;
    while (t < text.size()) {
        if (p < pattern.size() && pattern[p] == L'*') {
            starP = p++;
            starT = t;
        } else if (p < pattern.size() &&
                   (pattern[p] == L'?' || Fold(pattern[p]) == Fold(text[t]))) {
            ++p;
            ++t;
        } else if (starP != std::wstring_view::npos) {
            p = starP + 1;
            t = ++starT;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == L'*') {
        ++p;
    }
    return p == pattern.size();
}

const std::vector<std::wstring_view>& PartialDownloadSuffixes() {
    static const std::vector<std::wstring_view> suffixes = {L".crdownload", L".part", L".partial",
                                                            L".download"};
    return suffixes;
}

bool IsTemporaryName(std::wstring_view name) {
    for (const std::wstring_view suffix : PartialDownloadSuffixes()) {
        if (EndsWithIgnoreCase(name, suffix)) {
            return true;
        }
    }
    return EndsWithIgnoreCase(name, L".tmp") || StartsWithIgnoreCase(name, L"~$") ||
           StartsWithIgnoreCase(name, L".~lock") || EqualsIgnoreCase(name, L"desktop.ini") ||
           EqualsIgnoreCase(name, L"thumbs.db");
}

bool IsShortcutName(std::wstring_view name) {
    return EndsWithIgnoreCase(name, L".lnk") || EndsWithIgnoreCase(name, L".url");
}

void Exclusions::Set(const std::vector<std::wstring>& entries) {
    folders_.clear();
    patterns_.clear();
    for (const std::wstring& entry : entries) {
        if (entry.empty()) {
            continue;
        }
        if (entry.find_first_of(L"*?") != std::wstring::npos) {
            patterns_.push_back(entry);
        } else {
            const std::wstring folder = NormalizeFolderPath(entry);
            if (!folder.empty()) {
                folders_.push_back(folder);
            }
        }
    }
}

bool Exclusions::Excludes(std::wstring_view path, std::wstring_view name) const {
    for (const std::wstring& folder : folders_) {
        if (IsSameOrInside(path, folder)) {
            return true;
        }
    }
    for (const std::wstring& pattern : patterns_) {
        if (GlobMatch(pattern, name)) {
            return true;
        }
    }
    return false;
}

} // namespace tidy
