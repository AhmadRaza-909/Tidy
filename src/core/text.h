// Small string helpers that avoid printf, iostream and locale facets
// (SPEC.md section 2, "Avoid in hot paths").
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace tidy {

// Appends the decimal digits of `value`, left-padded with zeros to at least
// `minWidth` digits.
void AppendDecimal(std::string& out, std::uint64_t value, int minWidth = 1);
void AppendDecimal(std::wstring& out, std::uint64_t value, int minWidth = 1);

// Appends `text` converted from UTF-16 to UTF-8. Unpaired surrogates, which
// NTFS file names may legally contain, become U+FFFD instead of failing.
void AppendUtf8(std::string& out, std::wstring_view text);

// Case-insensitive comparison using the file system's ordinal rules
// (CompareStringOrdinal), not the user's locale.
bool EqualsIgnoreCase(std::wstring_view a, std::wstring_view b);

} // namespace tidy
