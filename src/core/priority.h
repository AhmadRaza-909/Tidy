// Short exits from background mode for Tidy's own bookkeeping I/O.
//
// The worker runs in THREAD_MODE_BACKGROUND_BEGIN so that moving user files
// never competes with foreground work (SPEC.md section 3). In that mode every
// small cached write to Tidy's own files (one history line, the log, the
// group-commit flush) waited 1.4 to 5 ms on the CI machines, which delayed
// every following file; a per-handle I/O priority hint did not change it
// (DECISIONS.md D-066). The few microseconds of bookkeeping I/O therefore run
// at normal priority, and the thread returns to background mode at once.
#pragma once

#include "core/win.h"

namespace tidy {

class NormalPriorityScope {
  public:
    // `active` false (throttling disabled, or the thread is not in background
    // mode) makes this a no-op.
    explicit NormalPriorityScope(bool active)
        : left_(active && SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END) != 0) {}
    ~NormalPriorityScope() {
        if (left_) {
            SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
        }
    }
    NormalPriorityScope(const NormalPriorityScope&) = delete;
    NormalPriorityScope& operator=(const NormalPriorityScope&) = delete;

  private:
    bool left_; // true if this scope left background mode and must re-enter it
};

} // namespace tidy
