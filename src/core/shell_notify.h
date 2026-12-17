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
    // affected folders are refreshed as a whole once. Each notification costs
    // about 0.3 ms of CPU per path on the CI machines (the shell turns the
    // path into an item ID list), so a burst of 1,000 files costs a few
    // folder refreshes instead of 2,000 notifications (D-068).
    static constexpr std::uint32_t kMaxItemsPerBatch = 16;

    // Queues a move: `from` no longer exists, `to` does. Nothing is sent yet,
    // so a slow shell never delays the file being processed.
    void Moved(std::wstring_view from, std::wstring_view to);

    // Sends what is queued; call at the end of each batch of moves. Removes
    // the items from views of their source folders and adds them to views of
    // their destinations.
    void Flush();

    std::uint64_t Sent() const { return sent_; } // SHChangeNotify calls (tests, log)

  private:
    void RememberFolder(std::wstring_view folder);

    std::uint32_t items_ = 0;
    std::vector<std::wstring> moves_;   // from, to, from, to, ... (at most kMaxItemsPerBatch pairs)
    std::vector<std::wstring> folders_; // distinct folders touched in this batch (at most 32)
    std::uint64_t sent_ = 0;
};

} // namespace tidy
