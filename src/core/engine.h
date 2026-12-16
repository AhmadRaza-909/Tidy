// The engine's worker thread (SPEC.md section 3).
//
// In M0 the worker only drains the log queue. M1 and M2 add the debounce
// timer, stability checks, rule matching and moves to the same wait loop, so
// Tidy never runs more than its three threads (UI, watcher, worker).
#pragma once

#include "core/log.h"

namespace tidy {

class Engine {
  public:
    explicit Engine(Logger& log);
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // Starts the worker thread. Returns ERROR_SUCCESS or a Win32 error code.
    unsigned long Start();

    // Asks the worker to finish, waits up to `timeoutMs` for it, then flushes
    // the log from the calling thread. Safe to call more than once.
    void Stop(unsigned long timeoutMs = 5000);

    bool Running() const { return thread_ != nullptr; }
    unsigned long WorkerThreadId() const { return threadId_; }

  private:
    static unsigned __stdcall ThreadMain(void* self);
    void Run() noexcept;

    Logger& log_;
    HANDLE stop_ = nullptr; // manual-reset: stays signaled once Stop() is called
    HANDLE thread_ = nullptr;
    unsigned threadId_ = 0;
};

} // namespace tidy
