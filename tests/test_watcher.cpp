// Watcher against a real temporary folder: ReadDirectoryChangesW on an I/O
// completion port, decoded into the event queue.
#include "check.h"
#include "test_util.h"

#include "core/event_queue.h"
#include "core/watcher.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace tidy;
using tidytest::TempDir;

namespace {

struct Collected {
    std::vector<std::wstring> candidates;
    std::vector<EventInfo> infos; // parallel to candidates
    int overflows = 0;
    int failures = 0;
    std::uint32_t lastError = 0;
};

// Drains the queue until `done(collected)` is true or the timeout passes.
template <typename Pred>
bool CollectUntil(EventQueue& queue, Collected& c, DWORD timeoutMs, Pred done) {
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    for (;;) {
        queue.Drain([&](const RawEvent& e) {
            if (e.kind == EventKind::Candidate) {
                c.candidates.emplace_back(e.path);
                c.infos.push_back(e.info);
            } else if (e.kind == EventKind::Overflow) {
                ++c.overflows;
            } else {
                ++c.failures;
                c.lastError = e.detail;
            }
        });
        if (done(c)) {
            return true;
        }
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline) {
            return false;
        }
        WaitForSingleObject(queue.ReadyEvent(), static_cast<DWORD>(deadline - now));
    }
}

// Watch counts change without a queue event, so poll them briefly.
bool WaitActive(const Watcher& watcher, int count, DWORD timeoutMs = 3000) {
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    while (watcher.ActiveWatches() != count) {
        if (GetTickCount64() >= deadline) {
            return false;
        }
        Sleep(5);
    }
    return true;
}

bool Has(const Collected& c, const std::wstring& path) {
    for (const std::wstring& p : c.candidates) {
        if (p == path) {
            return true;
        }
    }
    return false;
}

void WriteFileBytes(const std::wstring& path, const char* data, DWORD flags = CREATE_ALWAYS) {
    const HANDLE h = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, flags,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(h, data, static_cast<DWORD>(std::strlen(data)), &written, nullptr);
        CloseHandle(h);
    }
}

} // namespace

TIDY_TEST(Watcher_ReportsCreateRenameAndModify) {
    TempDir temp;
    EventQueue queue;
    Watcher watcher(queue);
    REQUIRE(watcher.Start() == ERROR_SUCCESS);
    unsigned long serial = 0;
    REQUIRE(watcher.Add(WatchSpec{1, temp.Path(), false}, &serial) == ERROR_SUCCESS);
    CHECK(serial != 0);

    Collected c;
    // Give the watcher thread a moment to issue the first read.
    CHECK(WaitActive(watcher, 1));

    const std::wstring a = temp.File(L"a.txt");
    WriteFileBytes(a, "hello");
    CHECK(CollectUntil(queue, c, 5000, [&](const Collected& x) { return Has(x, a); }));

    const std::wstring b = temp.File(L"b.txt");
    REQUIRE(MoveFileExW(a.c_str(), b.c_str(), 0));
    CHECK(CollectUntil(queue, c, 5000, [&](const Collected& x) { return Has(x, b); }));

    c.candidates.clear();
    WriteFileBytes(b, " more", OPEN_EXISTING);
    CHECK(CollectUntil(queue, c, 5000, [&](const Collected& x) { return Has(x, b); }));
    CHECK(c.overflows == 0 && c.failures == 0);

    watcher.Stop();
}

TIDY_TEST(Watcher_EventsCarrySizeAndLastWriteTime) {
    // ReadDirectoryChangesExW extended records: the last event for a file
    // must agree with what GetFileAttributesExW reports afterwards, or the
    // worker would see a "change" and wait one more quiet period.
    TempDir temp;
    EventQueue queue;
    Watcher watcher(queue);
    REQUIRE(watcher.Start() == ERROR_SUCCESS);
    REQUIRE(watcher.Add(WatchSpec{1, temp.Path(), false}) == ERROR_SUCCESS);
    CHECK(WaitActive(watcher, 1));
    const std::wstring path = temp.File(L"sized.txt");
    WriteFileBytes(path, "0123456789");
    WIN32_FILE_ATTRIBUTE_DATA data{};
    REQUIRE(GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data));
    const std::uint64_t lastWrite =
        FileTimeToU64(data.ftLastWriteTime.dwLowDateTime, data.ftLastWriteTime.dwHighDateTime);
    Collected c;
    // Wait until an event reports the final size, then let any later events in.
    CHECK(CollectUntil(queue, c, 5000, [&](const Collected& x) {
        for (std::size_t i = 0; i < x.candidates.size(); ++i) {
            if (x.candidates[i] == path && x.infos[i].valid && x.infos[i].size == 10) {
                return true;
            }
        }
        return false;
    }));
    CollectUntil(queue, c, 300, [](const Collected&) { return false; });
    const EventInfo* last = nullptr;
    int events = 0;
    for (std::size_t i = 0; i < c.candidates.size(); ++i) {
        if (c.candidates[i] == path) {
            last = &c.infos[i];
            ++events;
        }
    }
    REQUIRE(last != nullptr);
    CHECK(last->valid);
    CHECK(last->size == 10);
    CHECK(last->lastWrite == lastWrite);
    CHECK((last->attributes & FILE_ATTRIBUTE_DIRECTORY) == 0);
    std::wstring message = L"events for one written file: ";
    tidy::AppendDecimal(message, static_cast<std::uint64_t>(events));
    std::fwprintf(stdout, L"    %ls\n", message.c_str());
    watcher.Stop();
}

TIDY_TEST(Watcher_RecursiveWatchSeesSubfolders) {
    TempDir temp;
    const std::wstring sub = temp.File(L"sub");
    REQUIRE(CreateDirectoryW(sub.c_str(), nullptr));
    EventQueue queue;
    Watcher watcher(queue);
    REQUIRE(watcher.Start() == ERROR_SUCCESS);
    REQUIRE(watcher.Add(WatchSpec{1, temp.Path(), true}) == ERROR_SUCCESS);
    Collected c;
    CHECK(WaitActive(watcher, 1));
    const std::wstring nested = sub + L"\\deep.txt";
    WriteFileBytes(nested, "x");
    CHECK(CollectUntil(queue, c, 5000, [&](const Collected& x) { return Has(x, nested); }));
    watcher.Stop();
    DeleteFileW(nested.c_str());
}

TIDY_TEST(Watcher_NonRecursiveIgnoresSubfolders) {
    TempDir temp;
    const std::wstring sub = temp.File(L"sub");
    REQUIRE(CreateDirectoryW(sub.c_str(), nullptr));
    EventQueue queue;
    Watcher watcher(queue);
    REQUIRE(watcher.Start() == ERROR_SUCCESS);
    REQUIRE(watcher.Add(WatchSpec{1, temp.Path(), false}) == ERROR_SUCCESS);
    Collected c;
    CHECK(WaitActive(watcher, 1));
    const std::wstring nested = sub + L"\\deep.txt";
    const std::wstring top = temp.File(L"top.txt");
    WriteFileBytes(nested, "x");
    WriteFileBytes(top, "x");
    CHECK(CollectUntil(queue, c, 5000, [&](const Collected& x) { return Has(x, top); }));
    CHECK(!Has(c, nested));
    watcher.Stop();
    DeleteFileW(nested.c_str());
}

TIDY_TEST(Watcher_RemoveStopsEvents) {
    TempDir temp;
    EventQueue queue;
    Watcher watcher(queue);
    REQUIRE(watcher.Start() == ERROR_SUCCESS);
    REQUIRE(watcher.Add(WatchSpec{5, temp.Path(), false}) == ERROR_SUCCESS);
    Collected c;
    CHECK(WaitActive(watcher, 1));
    watcher.Remove(5);
    CHECK(WaitActive(watcher, 0));
    WriteFileBytes(temp.File(L"after.txt"), "x");
    CollectUntil(queue, c, 300, [](const Collected&) { return false; });
    CHECK(c.candidates.empty());
    CHECK(c.failures == 0);
    watcher.Stop();
}

TIDY_TEST(Watcher_DeletedFolderEndsTheWatch) {
    TempDir temp;
    const std::wstring watched = temp.File(L"watched");
    REQUIRE(CreateDirectoryW(watched.c_str(), nullptr));
    EventQueue queue;
    Watcher watcher(queue);
    REQUIRE(watcher.Start() == ERROR_SUCCESS);
    REQUIRE(watcher.Add(WatchSpec{2, watched, false}) == ERROR_SUCCESS);
    Collected c;
    CHECK(WaitActive(watcher, 1));
    // The watch handle allows FILE_SHARE_DELETE, so the user can delete the folder.
    CHECK(RemoveDirectoryW(watched.c_str()));
    CHECK(CollectUntil(queue, c, 5000, [](const Collected& x) { return x.failures > 0; }));
    CHECK(watcher.ActiveWatches() == 0);
    std::wstring message = L"folder-deleted error code: ";
    tidy::AppendDecimal(message, c.lastError);
    std::fwprintf(stdout, L"    %ls\n", message.c_str());
    watcher.Stop();
}

TIDY_TEST(Watcher_AddFailsForMissingFolder) {
    TempDir temp;
    EventQueue queue;
    Watcher watcher(queue);
    REQUIRE(watcher.Start() == ERROR_SUCCESS);
    const unsigned long error = watcher.Add(WatchSpec{1, temp.File(L"nope"), false});
    CHECK(error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND);
    CHECK(watcher.ActiveWatches() == 0);
    watcher.Stop();
}

TIDY_TEST(Watcher_BufferOverflowIsReported) {
    // Suspend the watcher thread (it is idle in GetQueuedCompletionStatus and
    // holds no locks), make far more changes than the 64 KB buffer can hold,
    // then resume: the kernel must report the overflow (FR-W5).
    TempDir temp;
    EventQueue queue;
    Watcher watcher(queue);
    REQUIRE(watcher.Start() == ERROR_SUCCESS);
    REQUIRE(watcher.Add(WatchSpec{1, temp.Path(), false}) == ERROR_SUCCESS);
    Collected c;
    CHECK(WaitActive(watcher, 1));
    Sleep(100);
    const HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME, FALSE, watcher.ThreadId());
    REQUIRE(thread != nullptr);
    REQUIRE(SuspendThread(thread) != static_cast<DWORD>(-1));
    std::vector<std::wstring> created;
    for (int i = 0; i < 1500; ++i) {
        std::wstring name = L"overflow-test-file-with-a-long-name-to-fill-the-buffer-";
        tidy::AppendDecimal(name, static_cast<std::uint64_t>(i), 5);
        name += L".bin";
        created.push_back(temp.File(name));
        WriteFileBytes(created.back(), "x");
    }
    ResumeThread(thread);
    CloseHandle(thread);
    CHECK(CollectUntil(queue, c, 5000, [](const Collected& x) { return x.overflows > 0; }));
    CHECK(c.failures == 0);
    CHECK(watcher.ActiveWatches() == 1); // re-armed after the overflow
    watcher.Stop();
}
