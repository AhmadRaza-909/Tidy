// Move history and undo log: %APPDATA%\Tidy\history.jsonl (FR-H1 to FR-H4).
//
// One JSON object per line, append-only:
//   {"op":"move","id":7,"t":"2026-12-16T20:15:03.123Z","from":"...","to":"...","rule":"Images","size":123}
//   {"op":"undo","id":7,"t":"...","to":"<where it was restored>"}
//   {"op":"lost","id":7,"t":"..."}        the file is gone from its destination: not undoable
//   {"op":"recycle","id":8,"t":"...","from":"...","size":1,"rule":"<cleanup task>"}
//   {"op":"delete", ...}                  permanent %TEMP% cleanup (opt-in), not undoable
// Lines are written with FILE_APPEND_DATA. Sync() flushes them to disk; the
// engine calls it once per batch of moves (group commit). A line torn by a
// power cut is skipped on load. When the file holds far more lines than the
// limit, it is rewritten atomically with only the newest entries.
#pragma once

#include "core/json.h"
#include "core/win.h"

#include <cstdint>
#include <string>
#include <vector>

namespace tidy {

enum class HistoryKind : std::uint8_t {
    Move,
    Recycle,
    Delete
};
enum class UndoState : std::uint8_t {
    Undoable,
    Undone,
    NotUndoable
};

struct HistoryEntry {
    std::uint64_t id = 0;
    std::uint64_t time = 0; // FILETIME, UTC
    HistoryKind kind = HistoryKind::Move;
    std::wstring from;
    std::wstring to;
    std::wstring rule; // rule name, or cleanup task name
    std::uint64_t size = 0;
    UndoState state = UndoState::Undoable;
    std::wstring restoredTo; // after undo
};

class History {
  public:
    // `path` empty: in memory only (tests, --headless without a data folder).
    History(std::wstring path, std::uint32_t limit);
    ~History();
    History(const History&) = delete;
    History& operator=(const History&) = delete;

    // Reads the file; returns the number of unreadable lines skipped.
    std::size_t Load();

    std::uint64_t AddMove(const std::wstring& from, const std::wstring& to,
                          const std::wstring& rule, std::uint64_t size);
    std::uint64_t AddCleanup(const std::wstring& path, const std::wstring& task, std::uint64_t size,
                             bool permanent);
    void MarkUndone(std::uint64_t id, const std::wstring& restoredTo);
    void MarkNotUndoable(std::uint64_t id);
    void Sync(); // FlushFileBuffers once for everything appended since the last Sync
    unsigned long Clear();

    bool Find(std::uint64_t id, HistoryEntry& out) const;
    std::vector<HistoryEntry> Recent(std::size_t count) const;              // newest first
    std::uint64_t NewestUndoable() const;                                   // 0 if none
    std::vector<std::uint64_t> UndoableSince(std::uint64_t fileTime) const; // newest first
    std::size_t MovesSince(std::uint64_t fileTime) const;
    void SetLimit(std::uint32_t limit);
    // Total time spent inside WriteFile for history lines (QueryPerformanceCounter ticks).
    std::uint64_t WriteTicks() const;

    static std::string FormatTime(std::uint64_t fileTime); // ISO 8601 UTC with ms
    static bool ParseTime(std::wstring_view text, std::uint64_t& fileTime);

  private:
    void ApplyRecord(const json::Value& record);
    void AppendLocked(const json::Value& record);
    void TrimLocked();
    void CompactLocked();
    void OpenLocked();
    HistoryEntry* FindLocked(std::uint64_t id);

    mutable SRWLOCK lock_ = SRWLOCK_INIT;
    std::wstring path_;
    std::uint32_t limit_;
    std::vector<HistoryEntry> entries_; // oldest first, at most limit_
    std::uint64_t nextId_ = 1;
    std::size_t linesInFile_ = 0;
    HANDLE file_ = INVALID_HANDLE_VALUE;
    bool dirty_ = false;
    std::uint64_t writeTicks_ = 0; // guarded by lock_
};

} // namespace tidy
