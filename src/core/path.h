// Path helpers. Tidy keeps paths in their normal display form
// ("C:\Users\me\Downloads\a.pdf") and converts to the extended form
// ("\\?\C:\...") right before every file-system call, so long paths, trailing
// dots/spaces and reserved names such as CON work (FR-M3, SPEC.md section 9).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace tidy {

// "\\?\C:\x" for drive paths, "\\?\UNC\server\share\x" for UNC paths. Paths
// that already carry a \\?\ or \\.\ prefix, and relative paths, are returned
// unchanged. Input must already be normalized (backslashes, no "." or "..").
std::wstring ToExtendedPath(std::wstring_view path);

// Inverse of ToExtendedPath, for display and storage.
std::wstring FromExtendedPath(std::wstring_view path);

// Absolute, normalized form of a user-supplied folder (GetFullPathNameW, any
// \\?\ prefix removed, no trailing backslash except on a drive root such as
// "C:\"). Empty if the path is empty, relative or invalid.
std::wstring NormalizeFolderPath(std::wstring_view path);

// Absolute form of any path (relative paths are resolved against the current
// directory), via GetFullPathNameW. Empty on failure.
std::wstring AbsolutePath(std::wstring_view path);

// "C:\a\b.txt" -> "b.txt"
std::wstring_view FileNameOf(std::wstring_view path);
// "C:\a\b.txt" -> "C:\a";  "C:\b.txt" -> "C:\"
std::wstring_view ParentOf(std::wstring_view path);
// "b.tar.gz" -> "gz"; ".bashrc" -> ""; "README" -> ""
std::wstring_view ExtensionOf(std::wstring_view name);
// "b.tar.gz" -> "b.tar"; ".bashrc" -> ".bashrc"
std::wstring_view StemOf(std::wstring_view name);

// Upper-case copy using the invariant locale (LCMapStringEx), for keys and
// case-insensitive matching that does not depend on the user's language.
std::wstring ToUpperInvariant(std::wstring_view text);
std::wstring ToLowerInvariant(std::wstring_view text);

// True if `child` is `parent` or lies inside it (component boundary aware,
// case-insensitive): "C:\Down" is not inside "C:\Downloads".
bool IsSameOrInside(std::wstring_view child, std::wstring_view parent);

// Hash and equality for path-keyed containers without allocating: ASCII
// letters compare case-insensitively, everything else exactly. File names a
// watcher reports for one file always have the same spelling, so this is
// enough for de-duplication. Both are transparent (C++20 heterogeneous lookup).
struct PathKeyHash {
    using is_transparent = void;
    std::size_t operator()(std::wstring_view s) const noexcept;
};
struct PathKeyEqual {
    using is_transparent = void;
    bool operator()(std::wstring_view a, std::wstring_view b) const noexcept;
};

// FILETIME (100 ns since 1601) as a single integer.
inline std::uint64_t FileTimeToU64(unsigned long low, unsigned long high) {
    return (static_cast<std::uint64_t>(high) << 32) | low;
}

} // namespace tidy
