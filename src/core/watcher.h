// Folder watcher: one overlapped ReadDirectoryChangesExW per folder, all
// completing on one I/O completion port serviced by one thread (SPEC.md 3, 4.1).
// The extended records carry each file's size and last-write time, so the
// worker needs no extra query for its first stability snapshot; folders on
// file systems without extended records fall back to ReadDirectoryChangesW.
//
// Division of labour:
//  - Add() runs on the worker thread. Opening a directory can block for a
//    long time (offline network share), so the watcher thread never does it.
//  - The watcher thread only issues ReadDirectoryChangesW, decodes the
//    FILE_NOTIFY_INFORMATION records and pushes them into the EventQueue. It
//    never logs, never touches files and never waits on the worker.
//  - Folder objects are owned by the watcher thread once handed over; they
//    are freed only after their last I/O has completed, as overlapped I/O
//    requires.
#pragma once

#include "core/event_queue.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace tidy {

struct WatchSpec {
    std::uint32_t id = 0; // non-zero, unique for the engine's lifetime
    std::wstring path;    // normalized folder path (display form)
    bool recursive = false;
};

class Watcher {
  public:
    static constexpr unsigned long kDefaultBufferBytes = 64 * 1024; // FR-W3; network maximum

    explicit Watcher(EventQueue& queue, unsigned long bufferBytes = kDefaultBufferBytes);
    ~Watcher();
    Watcher(const Watcher&) = delete;
    Watcher& operator=(const Watcher&) = delete;

    unsigned long Start(); // creates the completion port and the watcher thread
    void Stop();           // cancels all watches and joins the thread

    // Opens the folder and starts watching it. Returns ERROR_SUCCESS or the
    // Win32 error that made the folder unavailable. On success, the volume
    // serial number of the folder is stored in *volumeSerial (if given).
    unsigned long Add(const WatchSpec& spec, unsigned long* volumeSerial = nullptr);

    // Stops watching folder `id` (asynchronous; no events for it after the
    // watcher thread processes the request).
    void Remove(std::uint32_t id);

    unsigned long ThreadId() const { return threadId_; }
    int ActiveWatches() const { return active_.load(); }

  private:
    struct Folder;
    static unsigned __stdcall ThreadMain(void* self);
    void Run() noexcept;
    bool Arm(Folder& folder);
    void OnCompletion(Folder& folder, unsigned long bytes, unsigned long error);
    void Decode(const Folder& folder, const void* buffer, unsigned long bytes, std::uint64_t qpc);
    void DecodeExtended(const Folder& folder, const void* buffer, unsigned long bytes,
                        std::uint64_t qpc);
    void Fail(Folder& folder, unsigned long error);
    void Destroy(Folder* folder);

    EventQueue& queue_;
    const unsigned long bufferBytes_;
    HANDLE port_ = nullptr;
    HANDLE thread_ = nullptr;
    unsigned threadId_ = 0;
    std::atomic<int> active_{0};
    std::vector<Folder*> folders_; // watcher thread only
};

} // namespace tidy
