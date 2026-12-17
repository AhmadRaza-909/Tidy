#include "core/pending.h"

#include <algorithm>

namespace tidy {

PendingFile& PendingSet::Touch(std::wstring_view path, std::uint32_t folderId, std::uint64_t nowMs,
                               std::uint32_t quietMs, std::uint64_t eventQpc) {
    auto it = files_.find(path); // heterogeneous lookup: no allocation
    if (it == files_.end()) {
        PendingFile file;
        file.path.assign(path);
        file.folderId = folderId;
        file.firstEventQpc = eventQpc;
        std::wstring key(path);
        it = files_.emplace(std::move(key), std::move(file)).first;
    }
    PendingFile& file = it->second;
    file.folderId = folderId;
    file.dueMs = nowMs + quietMs;
    file.lastEventQpc = eventQpc;
    file.attempts = 0;
    ++file.events;
    return file;
}

void PendingSet::TakeDue(std::uint64_t nowMs, std::vector<PendingFile>& out) {
    const std::size_t start = out.size();
    for (auto it = files_.begin(); it != files_.end();) {
        if (it->second.dueMs <= nowMs) {
            out.push_back(std::move(it->second));
            it = files_.erase(it);
        } else {
            ++it;
        }
    }
    std::sort(out.begin() + static_cast<std::ptrdiff_t>(start), out.end(),
              [](const PendingFile& a, const PendingFile& b) { return a.dueMs < b.dueMs; });
}

void PendingSet::Reschedule(PendingFile&& file, std::uint64_t dueMs) {
    if (files_.find(std::wstring_view(file.path)) != files_.end()) {
        return; // a newer event already re-added this path
    }
    file.dueMs = dueMs;
    std::wstring key = file.path;
    files_.emplace(std::move(key), std::move(file));
}

std::uint64_t PendingSet::NextDueMs() const {
    std::uint64_t next = kNever;
    for (const auto& entry : files_) {
        next = std::min(next, entry.second.dueMs);
    }
    return next;
}

void PendingSet::RemoveFolder(std::uint32_t folderId) {
    for (auto it = files_.begin(); it != files_.end();) {
        if (it->second.folderId == folderId) {
            it = files_.erase(it);
        } else {
            ++it;
        }
    }
}

PendingFile* PendingSet::Find(std::wstring_view path) {
    const auto it = files_.find(path);
    return it == files_.end() ? nullptr : &it->second;
}

} // namespace tidy
