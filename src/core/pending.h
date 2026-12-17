// Coalescing debounce set (FR-S1): one entry per path; every new event for a
// path pushes its due time out to now + quiet period. The worker takes
// entries whose quiet period has passed. Pure data structure: no I/O, no
// locking (worker thread only), unit-tested on its own.
#pragma once

#include "core/path.h"

#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace tidy {

struct PendingFile {
    std::wstring path;
    std::uint32_t folderId = 0;
    std::uint64_t dueMs = 0;         // GetTickCount64 time when it may be checked
    std::uint64_t firstEventQpc = 0; // first event of this burst (latency measurement)
    std::uint64_t lastEventQpc = 0;
    std::uint32_t events = 0;       // raw events coalesced into this entry
    std::uint32_t attempts = 0;     // "in use" retries so far (FR-S3 backoff)
    std::uint32_t batch = 0;        // engine bookkeeping: last drain that touched it
    bool hasSnapshot = false;       // size/time seen at the last event
    bool snapshotFromEvent = false; // the last event carried size/time (no query needed)
    std::uint64_t size = 0;
    std::uint64_t lastWrite = 0;
};

class PendingSet {
  public:
    static constexpr std::uint64_t kNever = std::numeric_limits<std::uint64_t>::max();

    // Adds `path` or refreshes it: the due time becomes nowMs + quietMs and
    // any pending retry backoff is reset (a new event means new activity).
    PendingFile& Touch(std::wstring_view path, std::uint32_t folderId, std::uint64_t nowMs,
                       std::uint32_t quietMs, std::uint64_t eventQpc);

    // Moves every entry with dueMs <= nowMs into `out`, earliest due first.
    void TakeDue(std::uint64_t nowMs, std::vector<PendingFile>& out);

    // Puts an entry back with a new due time (snapshot changed, file in use).
    // If a newer event re-added the path meanwhile, the newer entry wins.
    void Reschedule(PendingFile&& file, std::uint64_t dueMs);

    std::uint64_t NextDueMs() const; // kNever when empty
    void RemoveFolder(std::uint32_t folderId);
    void Clear() { files_.clear(); }
    std::size_t Size() const { return files_.size(); }
    PendingFile* Find(std::wstring_view path);

  private:
    std::unordered_map<std::wstring, PendingFile, PathKeyHash, PathKeyEqual> files_;
};

} // namespace tidy
