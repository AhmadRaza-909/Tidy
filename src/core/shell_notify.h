// Tells Explorer about the files Tidy moved (SHChangeNotify).
//
// Explorer watches the folders it shows, but it coalesces those low-level
// file-system notifications and sometimes misses changes made by other
// programs. The desktop is where this is most visible: a file Tidy moved away
// stays on screen as a "ghost" icon until the user presses F5. Programs that
// change files outside the shell are expected to report them; Explorer does
// the same for its own copy and move operations. Worker thread only.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace tidy {

class ShellNotifier {
  public:
    // Per-item notifications up to this many moves per batch; beyond that the
    // affected folders are refreshed as a whole once (a burst of 1,000 files
    // costs a few folder refreshes, not 2,000 notifications).
    static constexpr std::uint32_t kMaxItemsPerBatch = 64;

    // `from` no longer exists, `to` does: removes the item from views of the
    // source folder and adds it to views of the destination.
    void Moved(std::wstring_view from, std::wstring_view to);

    // Sends what is queued; call at the end of each batch of moves.
    void Flush();

    std::uint64_t Sent() const { return sent_; } // SHChangeNotify calls (tests, log)

  private:
    void RememberFolder(std::wstring_view folder);

    std::uint32_t items_ = 0;
    std::vector<std::wstring> folders_; // distinct folders touched in this batch (at most 32)
    std::uint64_t sent_ = 0;
};

} // namespace tidy
