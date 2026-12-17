#include "core/history.h"

#include "core/config.h"
#include "core/path.h"
#include "core/paths.h"
#include "core/text.h"

#include <algorithm>

namespace tidy {
namespace {

using json::Value;

const wchar_t* KindName(HistoryKind kind) {
    switch (kind) {
    case HistoryKind::Recycle:
        return L"recycle";
    case HistoryKind::Delete:
        return L"delete";
    case HistoryKind::Move:
        break;
    }
    return L"move";
}

std::uint64_t Now() {
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    return FileTimeToU64(ft.dwLowDateTime, ft.dwHighDateTime);
}

Value TimeValue(std::uint64_t ft) {
    return Value(json::Utf8ToWide(History::FormatTime(ft)));
}

Value EntryRecord(const HistoryEntry& e) {
    Value record = Value::MakeObject();
    record.Set(L"op", Value(KindName(e.kind)));
    record.Set(L"id", e.id);
    record.Set(L"t", TimeValue(e.time));
    record.Set(L"from", Value(e.from));
    if (e.kind == HistoryKind::Move) {
        record.Set(L"to", Value(e.to));
    }
    record.Set(L"rule", Value(e.rule));
    record.Set(L"size", e.size);
    return record;
}

bool Digits(std::wstring_view s, std::size_t pos, std::size_t count, unsigned& out) {
    out = 0;
    if (pos + count > s.size()) {
        return false;
    }
    for (std::size_t i = pos; i < pos + count; ++i) {
        if (s[i] < L'0' || s[i] > L'9') {
            return false;
        }
        out = out * 10 + static_cast<unsigned>(s[i] - L'0');
    }
    return true;
}

} // namespace

History::History(std::wstring path, std::uint32_t limit) : path_(std::move(path)), limit_(limit) {}

History::~History() {
    AcquireSRWLockExclusive(&lock_);
    if (file_ != INVALID_HANDLE_VALUE) {
        if (dirty_) {
            FlushFileBuffers(file_);
        }
        CloseHandle(file_);
        file_ = INVALID_HANDLE_VALUE;
    }
    ReleaseSRWLockExclusive(&lock_);
}

std::string History::FormatTime(std::uint64_t fileTime) {
    FILETIME ft{};
    ft.dwLowDateTime = static_cast<DWORD>(fileTime & 0xFFFFFFFFu);
    ft.dwHighDateTime = static_cast<DWORD>(fileTime >> 32);
    SYSTEMTIME t{};
    FileTimeToSystemTime(&ft, &t);
    std::string s;
    AppendDecimal(s, t.wYear, 4);
    s += '-';
    AppendDecimal(s, t.wMonth, 2);
    s += '-';
    AppendDecimal(s, t.wDay, 2);
    s += 'T';
    AppendDecimal(s, t.wHour, 2);
    s += ':';
    AppendDecimal(s, t.wMinute, 2);
    s += ':';
    AppendDecimal(s, t.wSecond, 2);
    s += '.';
    AppendDecimal(s, t.wMilliseconds, 3);
    s += 'Z';
    return s;
}

bool History::ParseTime(std::wstring_view text, std::uint64_t& fileTime) {
    // YYYY-MM-DDTHH:MM:SS.mmmZ
    unsigned y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0, ms = 0;
    if (text.size() < 24 || !Digits(text, 0, 4, y) || text[4] != L'-' || !Digits(text, 5, 2, mo) ||
        text[7] != L'-' || !Digits(text, 8, 2, d) || text[10] != L'T' || !Digits(text, 11, 2, h) ||
        text[13] != L':' || !Digits(text, 14, 2, mi) || text[16] != L':' ||
        !Digits(text, 17, 2, s) || text[19] != L'.' || !Digits(text, 20, 3, ms) ||
        text[23] != L'Z') {
        return false;
    }
    SYSTEMTIME t{};
    t.wYear = static_cast<WORD>(y);
    t.wMonth = static_cast<WORD>(mo);
    t.wDay = static_cast<WORD>(d);
    t.wHour = static_cast<WORD>(h);
    t.wMinute = static_cast<WORD>(mi);
    t.wSecond = static_cast<WORD>(s);
    t.wMilliseconds = static_cast<WORD>(ms);
    FILETIME ft{};
    if (!SystemTimeToFileTime(&t, &ft)) {
        return false;
    }
    fileTime = FileTimeToU64(ft.dwLowDateTime, ft.dwHighDateTime);
    return true;
}

std::size_t History::Load() {
    AcquireSRWLockExclusive(&lock_);
    entries_.clear();
    linesInFile_ = 0;
    std::size_t skipped = 0;
    std::string bytes;
    if (!path_.empty() && ReadWholeFile(path_, bytes, 256u * 1024u * 1024u) == ERROR_SUCCESS) {
        std::size_t start = 0;
        while (start < bytes.size()) {
            std::size_t end = bytes.find('\n', start);
            if (end == std::string::npos) {
                end = bytes.size();
            }
            std::string_view line(bytes.data() + start, end - start);
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
                line.remove_suffix(1);
            }
            if (!line.empty()) {
                ++linesInFile_;
                Value record;
                if (json::Parse(line, record) && record.IsObject()) {
                    ApplyRecord(record);
                } else {
                    ++skipped; // e.g. the last line torn by a power cut
                }
            }
            start = end + 1;
        }
    }
    TrimLocked();
    ReleaseSRWLockExclusive(&lock_);
    return skipped;
}

void History::ApplyRecord(const Value& record) {
    const std::wstring& op = record.Find(L"op") ? record.Find(L"op")->AsString() : std::wstring();
    const Value* idValue = record.Find(L"id");
    const std::uint64_t id = idValue != nullptr ? static_cast<std::uint64_t>(idValue->AsInt(0)) : 0;
    if (id == 0) {
        return;
    }
    nextId_ = std::max(nextId_, id + 1);
    auto text = [&](const wchar_t* key) -> std::wstring {
        const Value* v = record.Find(key);
        return v != nullptr ? v->AsString() : std::wstring();
    };
    if (op == L"move" || op == L"recycle" || op == L"delete") {
        HistoryEntry e;
        e.id = id;
        ParseTime(text(L"t"), e.time);
        e.kind = op == L"move" ? HistoryKind::Move
                               : (op == L"recycle" ? HistoryKind::Recycle : HistoryKind::Delete);
        e.from = text(L"from");
        e.to = text(L"to");
        e.rule = text(L"rule");
        const Value* size = record.Find(L"size");
        e.size = size != nullptr ? static_cast<std::uint64_t>(size->AsInt(0)) : 0;
        // Cleanup entries are never undone through Tidy (Recycle Bin restores them).
        e.state = e.kind == HistoryKind::Move ? UndoState::Undoable : UndoState::NotUndoable;
        entries_.push_back(std::move(e));
    } else if (HistoryEntry* e = FindLocked(id)) {
        if (op == L"undo") {
            e->state = UndoState::Undone;
            e->restoredTo = text(L"to");
        } else if (op == L"lost") {
            e->state = UndoState::NotUndoable;
        }
    }
}

HistoryEntry* History::FindLocked(std::uint64_t id) {
    // Entries are in id order: binary search.
    auto it = std::lower_bound(entries_.begin(), entries_.end(), id,
                               [](const HistoryEntry& e, std::uint64_t v) { return e.id < v; });
    return it != entries_.end() && it->id == id ? &*it : nullptr;
}

void History::OpenLocked() {
    if (file_ != INVALID_HANDLE_VALUE || path_.empty()) {
        return;
    }
    file_ = CreateFileW(ToExtendedPath(path_).c_str(), FILE_APPEND_DATA | SYNCHRONIZE,
                        FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file_ != INVALID_HANDLE_VALUE) {
        UseNormalIoPriority(file_);
    }
}

void History::AppendLocked(const Value& record) {
    if (path_.empty()) {
        return;
    }
    OpenLocked();
    if (file_ == INVALID_HANDLE_VALUE) {
        return;
    }
    std::string line;
    json::Serialize(record, line, false);
    line.push_back('\n');
    // One WriteFile per record with FILE_APPEND_DATA: the line lands at the
    // end of the file as a unit.
    DWORD written = 0;
    LARGE_INTEGER before{};
    LARGE_INTEGER after{};
    QueryPerformanceCounter(&before);
    const BOOL ok =
        WriteFile(file_, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
    QueryPerformanceCounter(&after);
    writeTicks_ += static_cast<std::uint64_t>(after.QuadPart - before.QuadPart);
    if (ok) {
        ++linesInFile_;
        dirty_ = true;
    }
}

void History::TrimLocked() {
    if (entries_.size() > limit_) {
        entries_.erase(entries_.begin(),
                       entries_.begin() + static_cast<std::ptrdiff_t>(entries_.size() - limit_));
    }
}

void History::CompactLocked() {
    // FR-H4: rewrite only when the file has grown well past the limit, so
    // compaction is rare (amortized O(1) per record).
    if (path_.empty() || linesInFile_ <= static_cast<std::size_t>(limit_) * 2 + 100) {
        return;
    }
    std::string text;
    std::size_t lines = 0;
    for (const HistoryEntry& e : entries_) {
        json::Serialize(EntryRecord(e), text, false);
        text.push_back('\n');
        ++lines;
        if (e.state != UndoState::Undoable && e.kind == HistoryKind::Move) {
            Value state = Value::MakeObject();
            state.Set(L"op", Value(e.state == UndoState::Undone ? L"undo" : L"lost"));
            state.Set(L"id", e.id);
            state.Set(L"t", TimeValue(e.time));
            if (e.state == UndoState::Undone) {
                state.Set(L"to", Value(e.restoredTo));
            }
            json::Serialize(state, text, false);
            text.push_back('\n');
            ++lines;
        }
    }
    if (file_ != INVALID_HANDLE_VALUE) {
        FlushFileBuffers(file_);
        CloseHandle(file_);
        file_ = INVALID_HANDLE_VALUE;
    }
    if (WriteFileAtomically(path_, text) == ERROR_SUCCESS) {
        linesInFile_ = lines;
    }
    dirty_ = false;
}

std::uint64_t History::AddMove(const std::wstring& from, const std::wstring& to,
                               const std::wstring& rule, std::uint64_t size) {
    AcquireSRWLockExclusive(&lock_);
    HistoryEntry e;
    e.id = nextId_++;
    e.time = Now();
    e.kind = HistoryKind::Move;
    e.from = from;
    e.to = to;
    e.rule = rule;
    e.size = size;
    AppendLocked(EntryRecord(e));
    entries_.push_back(std::move(e));
    const std::uint64_t id = entries_.back().id;
    TrimLocked();
    CompactLocked();
    ReleaseSRWLockExclusive(&lock_);
    return id;
}

std::uint64_t History::AddCleanup(const std::wstring& path, const std::wstring& task,
                                  std::uint64_t size, bool permanent) {
    AcquireSRWLockExclusive(&lock_);
    HistoryEntry e;
    e.id = nextId_++;
    e.time = Now();
    e.kind = permanent ? HistoryKind::Delete : HistoryKind::Recycle;
    e.from = path;
    e.rule = task;
    e.size = size;
    e.state = UndoState::NotUndoable;
    AppendLocked(EntryRecord(e));
    entries_.push_back(std::move(e));
    const std::uint64_t id = entries_.back().id;
    TrimLocked();
    CompactLocked();
    ReleaseSRWLockExclusive(&lock_);
    return id;
}

void History::MarkUndone(std::uint64_t id, const std::wstring& restoredTo) {
    AcquireSRWLockExclusive(&lock_);
    if (HistoryEntry* e = FindLocked(id)) {
        e->state = UndoState::Undone;
        e->restoredTo = restoredTo;
        Value record = Value::MakeObject();
        record.Set(L"op", Value(L"undo"));
        record.Set(L"id", id);
        record.Set(L"t", TimeValue(Now()));
        record.Set(L"to", Value(restoredTo));
        AppendLocked(record);
    }
    ReleaseSRWLockExclusive(&lock_);
}

void History::MarkNotUndoable(std::uint64_t id) {
    AcquireSRWLockExclusive(&lock_);
    if (HistoryEntry* e = FindLocked(id); e != nullptr && e->state == UndoState::Undoable) {
        e->state = UndoState::NotUndoable;
        Value record = Value::MakeObject();
        record.Set(L"op", Value(L"lost"));
        record.Set(L"id", id);
        record.Set(L"t", TimeValue(Now()));
        AppendLocked(record);
    }
    ReleaseSRWLockExclusive(&lock_);
}

std::uint64_t History::WriteTicks() const {
    AcquireSRWLockShared(&lock_);
    const std::uint64_t ticks = writeTicks_;
    ReleaseSRWLockShared(&lock_);
    return ticks;
}

void History::Sync() {
    AcquireSRWLockExclusive(&lock_);
    if (dirty_ && file_ != INVALID_HANDLE_VALUE) {
        // Group commit: one disk flush for a whole batch of moves.
        FlushFileBuffers(file_);
        dirty_ = false;
    }
    ReleaseSRWLockExclusive(&lock_);
}

unsigned long History::Clear() {
    AcquireSRWLockExclusive(&lock_);
    entries_.clear();
    unsigned long error = ERROR_SUCCESS;
    if (!path_.empty()) {
        if (file_ != INVALID_HANDLE_VALUE) {
            CloseHandle(file_);
            file_ = INVALID_HANDLE_VALUE;
        }
        error = WriteFileAtomically(path_, std::string());
        linesInFile_ = 0;
        dirty_ = false;
    }
    ReleaseSRWLockExclusive(&lock_);
    return error;
}

bool History::Find(std::uint64_t id, HistoryEntry& out) const {
    AcquireSRWLockShared(&lock_);
    auto it = std::lower_bound(entries_.begin(), entries_.end(), id,
                               [](const HistoryEntry& e, std::uint64_t v) { return e.id < v; });
    const bool found = it != entries_.end() && it->id == id;
    if (found) {
        out = *it;
    }
    ReleaseSRWLockShared(&lock_);
    return found;
}

std::vector<HistoryEntry> History::Recent(std::size_t count) const {
    AcquireSRWLockShared(&lock_);
    std::vector<HistoryEntry> out;
    for (auto it = entries_.rbegin(); it != entries_.rend() && out.size() < count; ++it) {
        out.push_back(*it);
    }
    ReleaseSRWLockShared(&lock_);
    return out;
}

std::uint64_t History::NewestUndoable() const {
    AcquireSRWLockShared(&lock_);
    std::uint64_t id = 0;
    for (auto it = entries_.rbegin(); it != entries_.rend(); ++it) {
        if (it->kind == HistoryKind::Move && it->state == UndoState::Undoable) {
            id = it->id;
            break;
        }
    }
    ReleaseSRWLockShared(&lock_);
    return id;
}

std::vector<std::uint64_t> History::UndoableSince(std::uint64_t fileTime) const {
    AcquireSRWLockShared(&lock_);
    std::vector<std::uint64_t> ids;
    for (auto it = entries_.rbegin(); it != entries_.rend(); ++it) {
        if (it->time < fileTime) {
            break;
        }
        if (it->kind == HistoryKind::Move && it->state == UndoState::Undoable) {
            ids.push_back(it->id);
        }
    }
    ReleaseSRWLockShared(&lock_);
    return ids;
}

std::size_t History::MovesSince(std::uint64_t fileTime) const {
    AcquireSRWLockShared(&lock_);
    std::size_t count = 0;
    for (auto it = entries_.rbegin(); it != entries_.rend() && it->time >= fileTime; ++it) {
        count += it->kind == HistoryKind::Move ? 1 : 0;
    }
    ReleaseSRWLockShared(&lock_);
    return count;
}

void History::SetLimit(std::uint32_t limit) {
    AcquireSRWLockExclusive(&lock_);
    limit_ = limit;
    TrimLocked();
    ReleaseSRWLockExclusive(&lock_);
}

} // namespace tidy
