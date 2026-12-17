// "Is this file finished and unlocked?" (FR-S3, FR-S4).
#pragma once

#include <cstdint>
#include <string>

namespace tidy {

enum class Readiness {
    Ready,   // complete, unlocked, unchanged since the last event
    Changed, // size or time differs from the last event: wait another quiet period
    InUse,   // another process has it open, or a partial download sits next to it
    Gone,    // deleted or renamed away
    Skip,    // directory, reparse point, hidden or system file
};

struct FileSnapshot {
    bool valid = false;
    std::uint64_t size = 0;
    std::uint64_t lastWrite = 0;
};

struct StableFile {
    std::uint32_t attributes = 0;
    std::uint64_t size = 0;
    std::uint64_t lastWrite = 0;
    std::uint64_t creation = 0;
    std::uint32_t volumeSerial = 0;
    std::uint64_t fileIndex = 0; // NTFS file ID: stable across renames
};

// Checks `path` against the snapshot taken at its last event:
//  1. attributes (skip directories, reparse points, hidden, system),
//  2. size and last-write time unchanged since the event,
//  3. exclusive open (share mode 0): fails with a sharing violation while
//     any other process has the file open for reading, writing or deleting,
//  4. no "<name>.part" / ".crdownload" / ... sibling (Firefox keeps an
//     empty placeholder under the final name while it downloads).
// On Ready, `out` describes the file; `error` holds the Win32 error behind
// InUse or Gone.
Readiness CheckReady(const std::wstring& path, const FileSnapshot& atLastEvent, StableFile& out,
                     unsigned long& error);

// FR-S3 retry schedule for files in use: 1.5 s, 3 s, 6 s, ... capped at 60 s.
// Returns 0 when Tidy should give up (until the next event for the file).
std::uint32_t InUseBackoffMs(std::uint32_t attempt);

} // namespace tidy
