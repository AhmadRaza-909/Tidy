// Moving files safely (FR-M1 to FR-M5).
//
//  - Never overwrites: MOVEFILE_REPLACE_EXISTING is never passed, so the
//    file system itself refuses to replace an existing name; on a conflict
//    Tidy picks the next free name, "a (1).pdf", "a (2).pdf", ...
//  - Same volume: MoveFileExW is a rename, a metadata-only change.
//  - Other volume: MoveFileWithProgressW copies, then deletes the source.
//    The progress routine verifies the main stream's size before the API
//    removes the source, and lets shutdown cancel the copy.
#pragma once

#include "core/settings.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace tidy {

enum class ConflictStyle {
    Numbered,  // "a (1).pdf"
    Duplicate, // "a (duplicate).pdf", "a (duplicate 2).pdf"
    Restored,  // "a (restored).pdf", "a (restored 2).pdf" (undo, FR-H3)
};

// Name for the n-th alternative (n >= 1). The suffix goes before the last
// extension: "report.final.pdf" -> "report.final (1).pdf".
std::wstring ConflictName(std::wstring_view name, std::uint32_t n, ConflictStyle style);

// Creates `dir` and any missing parents (long-path safe).
unsigned long CreateDirectoryTree(const std::wstring& dir);

// Byte-by-byte comparison (FR-M2 duplicate detection). False on any error.
bool FilesIdentical(const std::wstring& a, const std::wstring& b);

struct MoveRequest {
    std::wstring source;
    std::wstring destinationDir;
    std::wstring name; // desired file name in destinationDir
    std::uint64_t expectedSize = 0;
    DuplicateHandling duplicates = DuplicateHandling::Keep;
    ConflictStyle style = ConflictStyle::Numbered;
    const volatile long* cancel = nullptr; // non-zero: abort a cross-volume copy
};

enum class MoveOutcome {
    Moved,
    SkippedDuplicate,
    Failed
};

struct MoveResult {
    MoveOutcome outcome = MoveOutcome::Failed;
    unsigned long error = 0;
    std::wstring finalPath; // where the file is now (or the identical existing file)
    bool crossVolume = false;
    bool verifyFailed = false;       // cross-volume: destination size differs (logged)
    bool destinationProblem = false; // the failure is about the destination folder
    std::uint64_t elapsedUs = 0;
};

MoveResult MoveFileSafely(const MoveRequest& request);

} // namespace tidy
