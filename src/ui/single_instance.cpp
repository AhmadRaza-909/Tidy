#include "single_instance.h"

#include "app_ids.h"

namespace tidy::ui {

SingleInstance::~SingleInstance() {
    if (ready_ != nullptr) {
        CloseHandle(ready_);
    }
    if (mutex_ != nullptr) {
        CloseHandle(mutex_);
    }
}

SingleInstance::Role SingleInstance::Acquire() {
    // Create (or open) the ready event before the mutex, so whichever process
    // turns out to be second always has the event to wait on.
    ready_ = CreateEventW(nullptr, TRUE, FALSE, kReadyEventName);

    SetLastError(ERROR_SUCCESS);
    mutex_ = CreateMutexW(nullptr, FALSE, kInstanceMutexName);
    const DWORD error = GetLastError();
    if (mutex_ == nullptr) {
        error_ = error;
        // An elevated instance created the mutex with a DACL this process
        // cannot open. That is still "another instance is running".
        return error == ERROR_ACCESS_DENIED ? Role::Second : Role::Error;
    }
    if (error == ERROR_ALREADY_EXISTS) {
        return Role::Second;
    }
    // A previous instance's event can outlive it while a second launch still
    // holds a handle; make sure "ready" starts out clear for this instance.
    if (ready_ != nullptr) {
        ResetEvent(ready_);
    }
    return Role::First;
}

void SingleInstance::SignalReady() {
    if (ready_ != nullptr) {
        SetEvent(ready_);
    }
}

bool SingleInstance::NotifyFirstInstance(DWORD timeoutMs) {
    if (ready_ != nullptr && WaitForSingleObject(ready_, timeoutMs) != WAIT_OBJECT_0) {
        error_ = WAIT_TIMEOUT;
        return false;
    }
    const HWND window = FindWindowW(kWindowClassName, nullptr);
    if (window == nullptr) {
        error_ = ERROR_NOT_FOUND;
        return false;
    }
    // This process was just started by the user, so it may pass its right to
    // set the foreground window on to the running instance; the popup (M4)
    // can then come to the front instead of flashing in the taskbar.
    DWORD processId = 0;
    GetWindowThreadProcessId(window, &processId);
    if (processId != 0) {
        AllowSetForegroundWindow(processId);
    }
    if (!PostMessageW(window, kMsgShowRequest, 0, 0)) {
        error_ = GetLastError();
        return false;
    }
    return true;
}

} // namespace tidy::ui
