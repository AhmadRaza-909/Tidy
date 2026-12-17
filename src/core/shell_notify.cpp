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
        moves_.emplace_back(from); // NUL-terminated copies for SHChangeNotify
        moves_.emplace_back(to);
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
    if (items_ == 0) {
        return;
    }
    if (items_ <= kMaxItemsPerBatch) {
        // One "renamed" notification per move: views of the source folder
        // drop the item, views of the destination add it. It costs one call
        // instead of two (DELETE + CREATE): 0.56 ms instead of 1.22 ms per
        // move on the CI machines (DECISIONS.md D-068).
        for (std::size_t i = 0; i + 1 < moves_.size(); i += 2) {
            SHChangeNotify(SHCNE_RENAMEITEM, kFlags, moves_[i].c_str(), moves_[i + 1].c_str());
            ++sent_;
        }
    } else {
        // Some moves were not reported one by one: ask every view of an
        // affected folder to re-read it, once.
        for (const std::wstring& folder : folders_) {
            SHChangeNotify(SHCNE_UPDATEDIR, kFlags, folder.c_str(), nullptr);
            ++sent_;
        }
    }
    items_ = 0;
    moves_.clear(); // both keep their capacity
    folders_.clear();
}

} // namespace tidy
