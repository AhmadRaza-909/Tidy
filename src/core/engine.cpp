#include "core/engine.h"

#include "core/text.h"

#include <process.h>

namespace tidy {

Engine::Engine(Logger& log) : log_(log) {}

Engine::~Engine() {
    Stop();
}

unsigned long Engine::Start() {
    if (thread_ != nullptr) {
        return ERROR_SUCCESS;
    }
    if (log_.PendingEvent() == nullptr) {
        return ERROR_INVALID_HANDLE;
    }
    stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (stop_ == nullptr) {
        return GetLastError();
    }
    // _beginthreadex rather than CreateThread: it is the documented way to
    // start a thread that uses the C runtime (see docs/DECISIONS.md).
    const std::uintptr_t handle =
        _beginthreadex(nullptr, 0, &Engine::ThreadMain, this, 0, &threadId_);
    if (handle == 0) {
        const DWORD error = GetLastError();
        CloseHandle(stop_);
        stop_ = nullptr;
        return error != ERROR_SUCCESS ? error : ERROR_NOT_ENOUGH_MEMORY;
    }
    thread_ = reinterpret_cast<HANDLE>(handle);
    return ERROR_SUCCESS;
}

void Engine::Stop(unsigned long timeoutMs) {
    if (thread_ != nullptr) {
        SetEvent(stop_);
        if (WaitForSingleObject(thread_, timeoutMs) != WAIT_OBJECT_0) {
            // The worker is stuck (for example in a slow disk write). Leave its
            // handles open: closing an object another thread is waiting on is
            // undefined, and the process is about to exit anyway.
            log_.Write(LogLevel::Warn, L"engine", L"worker thread did not stop in time");
            thread_ = nullptr;
            stop_ = nullptr;
            threadId_ = 0;
            log_.Flush();
            return;
        }
        CloseHandle(thread_);
        thread_ = nullptr;
        threadId_ = 0;
    }
    if (stop_ != nullptr) {
        CloseHandle(stop_);
        stop_ = nullptr;
    }
    log_.Flush();
}

unsigned __stdcall Engine::ThreadMain(void* self) {
    static_cast<Engine*>(self)->Run();
    return 0;
}

void Engine::Run() noexcept {
    // Shows up as the thread name in Process Explorer and debuggers.
    SetThreadDescription(GetCurrentThread(), L"tidy-worker");

    // Background mode lowers this thread's resource scheduling priorities
    // (very low I/O priority, low memory priority), so organizing files does
    // not compete with foreground work. Only a thread can apply it to itself.
    if (!SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN)) {
        std::wstring message = L"could not enter background mode, error ";
        AppendDecimal(message, GetLastError());
        log_.Write(LogLevel::Warn, L"engine", message);
    }
    log_.Write(LogLevel::Debug, L"engine", L"worker thread started");

    const HANDLE waits[] = {stop_, log_.PendingEvent()};
    for (;;) {
        // Blocks with zero CPU until Stop() or a queued log line wakes it.
        // With bWaitAll = FALSE the lowest signaled index wins, so a stop
        // request is never starved by log traffic.
        const DWORD result = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        if (result == WAIT_OBJECT_0 + 1) {
            log_.Flush();
            continue;
        }
        if (result != WAIT_OBJECT_0) {
            std::wstring message = L"worker wait failed, error ";
            AppendDecimal(message, GetLastError());
            log_.Write(LogLevel::Error, L"engine", message);
        }
        break;
    }
    log_.Write(LogLevel::Debug, L"engine", L"worker thread stopping");
    log_.Flush();
}

} // namespace tidy
