// Queued, rotating text log (SPEC.md section 7).
//
// Write() formats one line and appends it to an in-memory queue under a short
// exclusive SRW lock, then signals PendingEvent(). It never touches the disk,
// so callers are not slowed by file I/O. Flush() moves the queue to disk; in
// tidy.exe only the worker thread calls it (Engine), which keeps logging off
// the hot path. The watcher thread (M1) must never log at all (SPEC.md 8).
//
// Lock order: ioLock_ before queueLock_. Write() takes only queueLock_.
#pragma once

#include "core/win.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>

namespace tidy {

enum class LogLevel : int {
    Debug = 0,
    Info = 1,
    Warn = 2,
    Error = 3
};

class Logger {
  public:
    static constexpr std::uint64_t kDefaultMaxBytes = 1024 * 1024; // per file; two files are kept
    static constexpr std::size_t kMaxQueuedBytes = 512 * 1024;     // lines beyond this are dropped

    Logger();
    ~Logger();
    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;

    // Opens `path` for appending, creating it if needed. When the file would
    // grow past `maxBytes`, it is renamed to `<path>.1` (replacing the older
    // rotation) and a new file is started. Lines written before Open() stay
    // queued and are written by the first Flush() after it.
    // Returns ERROR_SUCCESS or a Win32 error code.
    unsigned long Open(std::wstring_view path, std::uint64_t maxBytes = kDefaultMaxBytes);

    // Flushes the queue, then closes the file.
    void Close();

    void SetMinLevel(LogLevel level) {
        minLevel_.store(static_cast<int>(level), std::memory_order_relaxed);
    }
    bool Enabled(LogLevel level) const {
        return static_cast<int>(level) >= minLevel_.load(std::memory_order_relaxed);
    }

    // Thread-safe; never blocks on I/O.
    void Write(LogLevel level, std::wstring_view tag, std::wstring_view message);

    // Writes everything queued so far. Thread-safe; concurrent calls are serialized.
    void Flush();

    // Auto-reset event, signaled when the queue goes from empty to non-empty.
    HANDLE PendingEvent() const { return pending_; }

    // Total lines dropped because the queue was full (for tests and diagnostics).
    std::uint64_t DroppedLines() const;

  private:
    unsigned long OpenFileLocked();             // requires ioLock_
    void RotateLocked();                        // requires ioLock_
    void WriteLocked(const std::string& bytes); // requires ioLock_

    mutable SRWLOCK queueLock_ = SRWLOCK_INIT; // guards queue_, droppedPending_, droppedTotal_
    SRWLOCK ioLock_ = SRWLOCK_INIT;            // guards everything below it

    std::string queue_; // formatted UTF-8 lines waiting for Flush()
    std::uint64_t droppedPending_ = 0;
    std::uint64_t droppedTotal_ = 0;

    std::string writing_; // swapped with queue_ by Flush(); keeps its capacity between flushes
    std::wstring path_;
    std::wstring rotatedPath_;
    HANDLE file_ = INVALID_HANDLE_VALUE;
    std::uint64_t size_ = 0;
    std::uint64_t maxBytes_ = kDefaultMaxBytes;

    HANDLE pending_ = nullptr;
    std::atomic<int> minLevel_{static_cast<int>(LogLevel::Info)};
};

// The process-wide logger used by tidy.exe.
Logger& AppLog();

inline void LogDebug(std::wstring_view tag, std::wstring_view message) {
    AppLog().Write(LogLevel::Debug, tag, message);
}
inline void LogInfo(std::wstring_view tag, std::wstring_view message) {
    AppLog().Write(LogLevel::Info, tag, message);
}
inline void LogWarn(std::wstring_view tag, std::wstring_view message) {
    AppLog().Write(LogLevel::Warn, tag, message);
}
inline void LogError(std::wstring_view tag, std::wstring_view message) {
    AppLog().Write(LogLevel::Error, tag, message);
}

} // namespace tidy
