// Hand-off from the watcher thread to the worker thread (SPEC.md section 3).
//
// The watcher appends compact records into one growing wchar_t buffer under a
// short SRW lock. The worker swaps the whole buffer out and decodes it. Both
// buffers keep their capacity, so after warm-up neither side allocates per
// event (SPEC.md section 8, "no per-event heap churn"). If the worker falls
// far behind, new events for a folder are replaced by one "overflow" marker,
// which makes the worker rescan that folder instead of growing without bound.
#pragma once

#include "core/win.h"

#include <cstdint>
#include <string_view>
#include <vector>

namespace tidy {

enum class EventKind : std::uint16_t {
    Candidate = 0,    // a file was added, renamed into place or modified
    Overflow = 1,     // events were lost; rescan the folder
    FolderFailed = 2, // the watch ended (folder deleted, drive removed, ...)
};

// File facts that came with a change notification (ReadDirectoryChangesExW
// extended information) or a directory listing. They save the worker one
// metadata query per file (the "size and time at the last event" snapshot).
struct EventInfo {
    bool valid = false;
    std::uint64_t size = 0;
    std::uint64_t lastWrite = 0; // FILETIME as integer
    std::uint32_t attributes = 0;
};

struct RawEvent {
    std::uint32_t folderId = 0;
    EventKind kind = EventKind::Candidate;
    std::uint32_t detail = 0;   // Win32 error code for FolderFailed
    std::uint64_t qpcTicks = 0; // QueryPerformanceCounter when the watcher saw it
    std::wstring_view path;     // full path (Candidate) or folder path; valid during Drain only
    EventInfo info;             // Candidate only; info.valid is false if unknown
};

class EventQueue {
  public:
    static constexpr std::size_t kDefaultMaxChars = 2 * 1024 * 1024; // 4 MB of UTF-16

    explicit EventQueue(std::size_t maxChars = kDefaultMaxChars);
    ~EventQueue();
    EventQueue(const EventQueue&) = delete;
    EventQueue& operator=(const EventQueue&) = delete;

    // Producer side. The record's path is dir + '\' + name (or just dir when
    // name is empty). Never blocks on I/O and never logs.
    void Push(std::uint32_t folderId, EventKind kind, std::uint32_t detail, std::uint64_t qpc,
              std::wstring_view dir, std::wstring_view name, const EventInfo& info = {});

    // Auto-reset event, signaled when the queue goes from empty to non-empty.
    HANDLE ReadyEvent() const { return ready_; }

    // Consumer side: calls fn(const RawEvent&) for every queued record in
    // arrival order, then one Overflow per folder whose events were dropped.
    template <typename Fn> void Drain(Fn&& fn) {
        TakeAll();
        std::size_t pos = 0;
        RawEvent event;
        while (Decode(draining_, pos, event)) {
            fn(static_cast<const RawEvent&>(event));
        }
        for (const std::uint32_t id : drainingOverflow_) {
            RawEvent overflow;
            overflow.folderId = id;
            overflow.kind = EventKind::Overflow;
            fn(static_cast<const RawEvent&>(overflow));
        }
        draining_.clear();
        drainingOverflow_.clear();
    }

    // Number of Push calls turned into an overflow marker (for tests and logs).
    std::uint64_t DroppedEvents() const;

  private:
    void TakeAll();
    static bool Decode(const std::vector<wchar_t>& buffer, std::size_t& pos, RawEvent& out);

    mutable SRWLOCK lock_ = SRWLOCK_INIT;
    std::vector<wchar_t> pending_;                // guarded by lock_
    std::vector<std::uint32_t> overflowIds_;      // guarded by lock_
    std::uint64_t dropped_ = 0;                   // guarded by lock_
    std::vector<wchar_t> draining_;               // consumer only
    std::vector<std::uint32_t> drainingOverflow_; // consumer only
    std::size_t maxChars_;
    HANDLE ready_ = nullptr;
};

} // namespace tidy
