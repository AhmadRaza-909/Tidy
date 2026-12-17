#include "core/event_queue.h"

#include <algorithm>

namespace tidy {
namespace {

// Record layout in UTF-16 code units:
//   [0..1] folderId  [2] kind  [3..4] detail  [5..8] qpc  [9..10] length
//   [11] info valid  [12..15] size  [16..19] lastWrite  [20..21] attributes  [22..] path
constexpr std::size_t kHeaderUnits = 22;

void PutU32(std::vector<wchar_t>& b, std::uint32_t v) {
    b.push_back(static_cast<wchar_t>(v & 0xFFFF));
    b.push_back(static_cast<wchar_t>(v >> 16));
}

void PutU64(std::vector<wchar_t>& b, std::uint64_t v) {
    PutU32(b, static_cast<std::uint32_t>(v & 0xFFFFFFFFu));
    PutU32(b, static_cast<std::uint32_t>(v >> 32));
}

std::uint32_t GetU32(const wchar_t* p) {
    return static_cast<std::uint32_t>(static_cast<std::uint16_t>(p[0])) |
           (static_cast<std::uint32_t>(static_cast<std::uint16_t>(p[1])) << 16);
}

std::uint64_t GetU64(const wchar_t* p) {
    return static_cast<std::uint64_t>(GetU32(p)) |
           (static_cast<std::uint64_t>(GetU32(p + 2)) << 32);
}

} // namespace

EventQueue::EventQueue(std::size_t maxChars) : maxChars_(maxChars) {
    ready_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
}

EventQueue::~EventQueue() {
    if (ready_ != nullptr) {
        CloseHandle(ready_);
    }
}

void EventQueue::Push(std::uint32_t folderId, EventKind kind, std::uint32_t detail,
                      std::uint64_t qpc, std::wstring_view dir, std::wstring_view name,
                      const EventInfo& info) {
    const std::size_t pathLength = dir.size() + (name.empty() ? 0 : 1 + name.size());
    const std::size_t needed = kHeaderUnits + pathLength;

    AcquireSRWLockExclusive(&lock_);
    const bool wasEmpty = pending_.empty() && overflowIds_.empty();
    if (kind == EventKind::Candidate && pending_.size() + needed > maxChars_) {
        ++dropped_;
        if (std::find(overflowIds_.begin(), overflowIds_.end(), folderId) == overflowIds_.end()) {
            overflowIds_.push_back(folderId);
        }
    } else {
        PutU32(pending_, folderId);
        pending_.push_back(static_cast<wchar_t>(kind));
        PutU32(pending_, detail);
        PutU64(pending_, qpc);
        PutU32(pending_, static_cast<std::uint32_t>(pathLength));
        pending_.push_back(info.valid ? L'\x0001' : L'\0');
        PutU64(pending_, info.size);
        PutU64(pending_, info.lastWrite);
        PutU32(pending_, info.attributes);
        pending_.insert(pending_.end(), dir.begin(), dir.end());
        if (!name.empty()) {
            pending_.push_back(L'\\');
            pending_.insert(pending_.end(), name.begin(), name.end());
        }
    }
    ReleaseSRWLockExclusive(&lock_);

    if (wasEmpty) {
        SetEvent(ready_);
    }
}

std::uint64_t EventQueue::DroppedEvents() const {
    AcquireSRWLockShared(&lock_);
    const std::uint64_t dropped = dropped_;
    ReleaseSRWLockShared(&lock_);
    return dropped;
}

void EventQueue::TakeAll() {
    AcquireSRWLockExclusive(&lock_);
    draining_.swap(pending_);
    drainingOverflow_.swap(overflowIds_);
    ReleaseSRWLockExclusive(&lock_);
}

bool EventQueue::Decode(const std::vector<wchar_t>& buffer, std::size_t& pos, RawEvent& out) {
    if (pos + kHeaderUnits > buffer.size()) {
        return false;
    }
    const wchar_t* p = buffer.data() + pos;
    out.folderId = GetU32(p);
    out.kind = static_cast<EventKind>(static_cast<std::uint16_t>(p[2]));
    out.detail = GetU32(p + 3);
    out.qpcTicks = GetU64(p + 5);
    const std::size_t length = GetU32(p + 9);
    out.info.valid = p[11] != L'\0';
    out.info.size = GetU64(p + 12);
    out.info.lastWrite = GetU64(p + 16);
    out.info.attributes = GetU32(p + 20);
    if (pos + kHeaderUnits + length > buffer.size()) {
        return false;
    }
    out.path = std::wstring_view(p + kHeaderUnits, length);
    pos += kHeaderUnits + length;
    return true;
}

} // namespace tidy
