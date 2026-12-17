// Single-instance guard (FR-U4, SPEC.md section 6 "Single instance").
//
// The first tidy.exe in a session creates a named mutex. A later launch gets
// ERROR_ALREADY_EXISTS, finds the first instance's window with FindWindowW
// and posts it kMsgShowRequest, then exits. The kernel destroys the mutex when
// its last handle closes, including after a crash, so there is never a stale
// lock to clean up.
//
// A named manual-reset "ready" event closes the startup race: the first
// instance signals it once its window exists, and a second launch waits on it
// (bounded) instead of polling for the window.
#pragma once

#include "core/win.h"

namespace tidy::ui {

class SingleInstance {
  public:
    enum class Role {
        First,
        Second,
        Error
    };

    SingleInstance() = default;
    ~SingleInstance();
    SingleInstance(const SingleInstance&) = delete;
    SingleInstance& operator=(const SingleInstance&) = delete;

    Role Acquire();

    // First instance: the window exists and can receive kMsgShowRequest.
    void SignalReady();

    // Second instance: waits up to `timeoutMs` for the first instance to be
    // ready, then posts it kMsgShowRequest. Returns true if the message was posted.
    bool NotifyFirstInstance(DWORD timeoutMs);

    DWORD LastError() const { return error_; }

  private:
    HANDLE mutex_ = nullptr;
    HANDLE ready_ = nullptr;
    DWORD error_ = ERROR_SUCCESS;
};

} // namespace tidy::ui
