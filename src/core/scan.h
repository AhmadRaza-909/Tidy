// Directory enumeration for rescans (FR-W5), retries (FR-W6), "organize
// existing files" (FR-D4), cleanup (FR-C1) and the first-run preview (FR-D3).
#pragma once

#include <cstdint>
#include <string_view>
#include <type_traits>

namespace tidy {

struct ScannedFile {
    std::wstring_view path; // valid during the callback only
    std::wstring_view name;
    std::uint32_t attributes = 0;
    std::uint64_t size = 0;
    std::uint64_t creationTime = 0; // FILETIME as integer
    std::uint64_t lastWriteTime = 0;
};

using ScanCallback = bool (*)(void* context, const ScannedFile& file);

// Calls callback for every file (not directory) in `folder`. With
// `recursive`, descends into subfolders but never through reparse points
// (junctions, symlinks), so it cannot loop or leave the tree. The callback
// returns false to stop. Returns the error from listing the top-level folder.
unsigned long ForEachFileRaw(std::wstring_view folder, bool recursive, ScanCallback callback,
                             void* context);

// Convenience wrapper: fn(const ScannedFile&) -> bool.
template <typename Fn>
unsigned long ForEachFile(std::wstring_view folder, bool recursive, Fn&& fn) {
    auto thunk = [](void* context, const ScannedFile& file) -> bool {
        return (*static_cast<std::remove_reference_t<Fn>*>(context))(file);
    };
    return ForEachFileRaw(folder, recursive, thunk,
                          const_cast<void*>(static_cast<const void*>(&fn)));
}

} // namespace tidy
