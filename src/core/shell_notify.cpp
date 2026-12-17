#include "core/shell_notify.h"

#include "core/path.h"
#include "core/win.h"

#include <shlobj.h>

#include <algorithm>

namespace tidy {
namespace {

constexpr std::size_t kMaxFolders = 32;

// SHCNF_FLUSHNOWAIT starts delivery at once but never waits for Explorer, so
// a hung Explorer cannot stall the worker (SHCNF_FLUSH would).
constexpr UINT kFlags = SHCNF_PATHW | SHCNF_FLUSHNOWAIT;

} // namespace

void ShellNotifier::Moved(std::wstring_view from, std::wstring_view to) {
    if (items_ < kMaxItemsPerBatch) {
        // SHChangeNotify needs NUL-terminated strings.
        const std::wstring source(from);
        const std::wstring target(to);
        SHChangeNotify(SHCNE_DELETE, kFlags, source.c_str(), nullptr);
        SHChangeNotify(SHCNE_CREATE, kFlags, target.c_str(), nullptr);
        sent_ += 2;
    }
    ++items_;
    RememberFolder(ParentOf(from));
    RememberFolder(ParentOf(to));
}

void ShellNotifier::RememberFolder(std::wstring_view folder) {
    if (folder.empty()) {
        return;
    }
    const bool known = std::any_of(folders_.begin(), folders_.end(), [&](const std::wstring& f) {
        return PathKeyEqual{}(f, folder);
    });
    if (known) {
        return;
    }
    if (folders_.size() < kMaxFolders) {
        folders_.emplace_back(folder);
    }
}

void ShellNotifier::Flush() {
    if (items_ > kMaxItemsPerBatch) {
        // Some moves were not reported one by one: ask every view of an
        // affected folder to re-read it, once.
        for (const std::wstring& folder : folders_) {
            SHChangeNotify(SHCNE_UPDATEDIR, kFlags, folder.c_str(), nullptr);
            ++sent_;
        }
    }
    items_ = 0;
    folders_.clear(); // keeps the capacity
}

} // namespace tidy
