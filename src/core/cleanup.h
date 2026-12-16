// Scheduled cleanup (FR-C1 to FR-C4): opt-in, previewed, Recycle Bin only.
//
// Files go to the Recycle Bin through IFileOperation with
// FOFX_RECYCLEONDELETE. A progress sink refuses any item the shell would
// delete permanently instead (no Recycle Bin on that drive, file too big for
// it): PreDeleteItem without TSF_DELETE_RECYCLE_IF_POSSIBLE cancels it. The
// only exception is the explicit "delete permanently" option, which is
// honoured for the user's temporary folder and nowhere else.
#pragma once

#include "core/known_folders.h"
#include "core/settings.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace tidy {

struct CleanupItem {
    std::wstring path;
    std::uint64_t size = 0;
    std::uint64_t lastWrite = 0;
};

struct CleanupPreview {
    std::wstring folder; // expanded
    std::vector<CleanupItem> items;
    std::uint64_t bytes = 0;
    bool permanent = false; // the task deletes permanently (temp folder only)
    std::wstring problem;   // why the task cannot run, if it cannot
};

struct CleanupResult {
    std::uint32_t recycled = 0;
    std::uint32_t deleted = 0; // permanent (temp folder option only)
    std::uint32_t skipped = 0; // in use, changed, or not recyclable
    std::uint64_t bytes = 0;
};

// True if `folder` is the user's temporary folder (GetTempPathW).
bool IsTempFolder(const std::wstring& folder);

// Lists what the task would remove now (FR-C3 preview). Nothing is touched.
CleanupPreview PreviewCleanup(const CleanupTask& task, const KnownFolders& folders,
                              const ProtectedLocations& protectedLocations,
                              std::uint64_t nowFileTime, std::size_t maxItems = 50000);

// Removes the previewed items that still qualify (same size and time, not in
// use). Calls onRemoved(item, permanent) for each one. Runs COM in a
// single-threaded apartment on the calling thread for the duration.
CleanupResult RunCleanup(const CleanupPreview& preview, const volatile long* cancel,
                         const std::function<void(const CleanupItem&, bool permanent)>& onRemoved);

} // namespace tidy
