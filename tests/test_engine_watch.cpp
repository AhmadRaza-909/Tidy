// Engine with the ready hook: watcher + event queue + debounce, end to end
// (M1 acceptance: create/rename/modify, zero idle CPU, overflow rescan,
// 1,000-file burst without loss).
#include "check.h"
#include "test_util.h"

#include "core/engine.h"

#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using namespace tidy;
using tidytest::TempDir;

namespace {

class ReadySink {
  public:
    ReadySink() { event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr); }
    ~ReadySink() { CloseHandle(event_); }

    void Add(const ReadyFile& file) {
        AcquireSRWLockExclusive(&lock_);
        files_.push_back(file);
        ReleaseSRWLockExclusive(&lock_);
        SetEvent(event_);
    }

    std::vector<ReadyFile> Snapshot() {
        AcquireSRWLockShared(&lock_);
        std::vector<ReadyFile> copy = files_;
        ReleaseSRWLockShared(&lock_);
        return copy;
    }

    bool WaitForCount(std::size_t count, DWORD timeoutMs) {
        const ULONGLONG deadline = GetTickCount64() + timeoutMs;
        for (;;) {
            if (Snapshot().size() >= count) {
                return true;
            }
            const ULONGLONG now = GetTickCount64();
            if (now >= deadline) {
                return false;
            }
            WaitForSingleObject(event_, static_cast<DWORD>(deadline - now));
        }
    }

  private:
    SRWLOCK lock_ = SRWLOCK_INIT;
    std::vector<ReadyFile> files_;
    HANDLE event_ = nullptr;
};

Settings WatchOne(const std::wstring& folder, std::uint32_t quietMs, bool recursive = false) {
    Settings s;
    WatchedFolder f;
    f.path = folder;
    f.recursive = recursive;
    s.folders.push_back(f);
    s.quietPeriodMs = quietMs;
    s.setupComplete = true;
    return s;
}

EngineOptions HookOptions(ReadySink& sink) {
    EngineOptions options;
    options.readyHook = [&sink](const ReadyFile& file) { sink.Add(file); };
    return options;
}

void Touch(const std::wstring& path, const char* data = "x") {
    const HANDLE h = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                                 OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(h, data, static_cast<DWORD>(std::strlen(data)), &written, nullptr);
        CloseHandle(h);
    }
}

std::uint64_t ThreadCycles(DWORD threadId) {
    const HANDLE thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, threadId);
    ULONG64 cycles = 0;
    if (thread != nullptr) {
        QueryThreadCycleTime(thread, &cycles);
        CloseHandle(thread);
    }
    return cycles;
}

double QpcToMs(std::uint64_t ticks) {
    LARGE_INTEGER f{};
    QueryPerformanceFrequency(&f);
    return static_cast<double>(ticks) * 1000.0 / static_cast<double>(f.QuadPart);
}

} // namespace

TIDY_TEST(EngineWatch_FileIsReadyOnceAfterTheQuietPeriod) {
    TempDir temp;
    ReadySink sink;
    Logger log;
    Engine engine(log, HookOptions(sink));
    REQUIRE(engine.Start(WatchOne(temp.Path(), 300)) == ERROR_SUCCESS);
    REQUIRE(engine.WaitUntilWatching(5000));

    const std::wstring file = temp.File(L"report.pdf");
    Touch(file);
    REQUIRE(sink.WaitForCount(1, 5000));
    Sleep(500);
    const auto ready = sink.Snapshot();
    REQUIRE(ready.size() == 1);
    CHECK(ready[0].path == file);
    const double waited = QpcToMs(ready[0].readyQpc - ready[0].lastEventQpc);
    CHECK(waited >= 290.0); // quiet period honoured (timer granularity aside)
    CHECK(waited < 1500.0);
    engine.Stop();
}

TIDY_TEST(EngineWatch_RepeatedWritesAreCoalesced) {
    TempDir temp;
    ReadySink sink;
    Logger log;
    Engine engine(log, HookOptions(sink));
    REQUIRE(engine.Start(WatchOne(temp.Path(), 400)) == ERROR_SUCCESS);
    REQUIRE(engine.WaitUntilWatching(5000));

    const std::wstring file = temp.File(L"growing.bin");
    for (int i = 0; i < 8; ++i) {
        Touch(file, "chunk");
        Sleep(60); // each write restarts the 400 ms quiet period
    }
    REQUIRE(sink.WaitForCount(1, 5000));
    Sleep(600);
    const auto ready = sink.Snapshot();
    REQUIRE(ready.size() == 1);
    CHECK(ready[0].events >= 2);
    engine.Stop();
}

TIDY_TEST(EngineWatch_PartialDownloadIsIgnoredUntilRenamed) {
    TempDir temp;
    ReadySink sink;
    Logger log;
    Engine engine(log, HookOptions(sink));
    REQUIRE(engine.Start(WatchOne(temp.Path(), 200)) == ERROR_SUCCESS);
    REQUIRE(engine.WaitUntilWatching(5000));

    const std::wstring partial = temp.File(L"setup.exe.crdownload");
    const std::wstring done = temp.File(L"setup.exe");
    Touch(partial, "downloading");
    Sleep(500);
    CHECK(sink.Snapshot().empty());
    REQUIRE(MoveFileExW(partial.c_str(), done.c_str(), 0)); // what browsers do at the end
    REQUIRE(sink.WaitForCount(1, 5000));
    Sleep(300);
    const auto ready = sink.Snapshot();
    REQUIRE(ready.size() == 1);
    CHECK(ready[0].path == done);
    engine.Stop();
}

TIDY_TEST(EngineWatch_BurstOf1000FilesLosesNothing) {
    TempDir temp;
    ReadySink sink;
    Logger log;
    Engine engine(log, HookOptions(sink));
    REQUIRE(engine.Start(WatchOne(temp.Path(), 500)) == ERROR_SUCCESS);
    REQUIRE(engine.WaitUntilWatching(5000));

    std::vector<std::wstring> created;
    for (int i = 0; i < 1000; ++i) {
        std::wstring name = L"burst-";
        AppendDecimal(name, static_cast<std::uint64_t>(i), 4);
        name += L".txt";
        created.push_back(temp.File(name));
        Touch(created.back());
    }
    CHECK(sink.WaitForCount(1000, 20000));
    Sleep(800);
    const auto ready = sink.Snapshot();
    std::map<std::wstring, int> counts;
    for (const ReadyFile& f : ready) {
        ++counts[f.path];
    }
    int missing = 0;
    int duplicates = 0;
    for (const std::wstring& path : created) {
        const int n = counts[path];
        missing += n == 0 ? 1 : 0;
        duplicates += n > 1 ? 1 : 0;
    }
    CHECK(missing == 0);
    CHECK(duplicates == 0);
    CHECK(engine.EventsDropped() == 0);
    std::fwprintf(stdout, L"    burst: %zu ready, %d missing, %d duplicates\n", ready.size(),
                  missing, duplicates);
    engine.Stop();
}

TIDY_TEST(EngineWatch_OverflowRescanFindsEveryFile) {
    TempDir temp;
    ReadySink sink;
    Logger log;
    Engine engine(log, HookOptions(sink));
    REQUIRE(engine.Start(WatchOne(temp.Path(), 300)) == ERROR_SUCCESS);
    REQUIRE(engine.WaitUntilWatching(5000));
    Sleep(200);

    // Freeze the watcher so the kernel buffer overflows (see test_watcher.cpp).
    const HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME, FALSE, engine.WatcherThreadId());
    REQUIRE(thread != nullptr);
    REQUIRE(SuspendThread(thread) != static_cast<DWORD>(-1));
    std::vector<std::wstring> created;
    for (int i = 0; i < 1000; ++i) {
        std::wstring name = L"overflow-rescan-file-with-a-long-name-so-the-buffer-fills-";
        AppendDecimal(name, static_cast<std::uint64_t>(i), 4);
        name += L".dat";
        created.push_back(temp.File(name));
        Touch(created.back());
    }
    ResumeThread(thread);
    CloseHandle(thread);

    CHECK(sink.WaitForCount(1000, 20000));
    Sleep(500);
    std::map<std::wstring, int> counts;
    for (const ReadyFile& f : sink.Snapshot()) {
        ++counts[f.path];
    }
    int missing = 0;
    for (const std::wstring& path : created) {
        missing += counts[path] == 0 ? 1 : 0;
    }
    CHECK(missing == 0);
    engine.Stop();
    log.Close();
}

TIDY_TEST(EngineWatch_IdleThreadsUseZeroCycles) {
    TempDir temp;
    ReadySink sink;
    Logger log;
    Engine engine(log, HookOptions(sink));
    REQUIRE(engine.Start(WatchOne(temp.Path(), 300)) == ERROR_SUCCESS);
    REQUIRE(engine.WaitUntilWatching(5000));
    Sleep(500); // let startup work finish

    const std::uint64_t worker0 = ThreadCycles(engine.WorkerThreadId());
    const std::uint64_t watcher0 = ThreadCycles(engine.WatcherThreadId());
    Sleep(2000);
    const std::uint64_t worker = ThreadCycles(engine.WorkerThreadId()) - worker0;
    const std::uint64_t watcher = ThreadCycles(engine.WatcherThreadId()) - watcher0;
    std::fwprintf(stdout, L"    idle 2 s: worker %llu cycles, watcher %llu cycles\n",
                  static_cast<unsigned long long>(worker),
                  static_cast<unsigned long long>(watcher));
    CHECK(worker0 > 0 && watcher0 > 0); // the threads exist and did run at startup
    CHECK(worker == 0);
    CHECK(watcher == 0);
    engine.Stop();
}

TIDY_TEST(EngineWatch_DeletedFolderBecomesUnavailableThenRecovers) {
    TempDir temp;
    const std::wstring watched = temp.File(L"watched");
    REQUIRE(CreateDirectoryW(watched.c_str(), nullptr));
    ReadySink sink;
    Logger log;
    EngineOptions options = HookOptions(sink);
    options.retryIntervalMs = 3600 * 1000; // only explicit retries in this test
    Engine engine(log, options);
    REQUIRE(engine.Start(WatchOne(watched, 200)) == ERROR_SUCCESS);
    REQUIRE(engine.WaitUntilWatching(5000));
    REQUIRE(engine.Folders().size() == 1);
    CHECK(engine.Folders()[0].available);

    REQUIRE(RemoveDirectoryW(watched.c_str()));
    bool unavailable = false;
    for (int i = 0; i < 100 && !unavailable; ++i) {
        Sleep(50);
        unavailable = !engine.Folders()[0].available;
    }
    CHECK(unavailable);

    // The folder comes back (like a drive being plugged in again).
    REQUIRE(CreateDirectoryW(watched.c_str(), nullptr));
    const std::wstring early = watched + L"\\arrived-while-away.txt";
    Touch(early);
    engine.RetryUnavailableFolders();
    bool available = false;
    for (int i = 0; i < 100 && !available; ++i) {
        Sleep(50);
        available = engine.Folders()[0].available;
    }
    CHECK(available);
    const std::wstring later = watched + L"\\after.txt";
    Touch(later);
    CHECK(sink.WaitForCount(2, 5000)); // rescan found the early file, the watch the later one
    engine.Stop();
    DeleteFileW(early.c_str());
    DeleteFileW(later.c_str());
}

TIDY_TEST(EngineWatch_ApplySettingsChangesFolders) {
    TempDir a;
    TempDir b;
    ReadySink sink;
    Logger log;
    Engine engine(log, HookOptions(sink));
    REQUIRE(engine.Start(WatchOne(a.Path(), 200)) == ERROR_SUCCESS);
    REQUIRE(engine.WaitUntilWatching(5000));

    engine.ApplySettings(WatchOne(b.Path(), 200));
    bool switched = false;
    for (int i = 0; i < 100 && !switched; ++i) {
        Sleep(20);
        const auto folders = engine.Folders();
        switched = folders.size() == 1 && folders[0].available &&
                   EqualsIgnoreCase(folders[0].path, NormalizeFolderPath(b.Path()));
    }
    REQUIRE(switched);
    Sleep(100);
    Touch(a.File(L"old.txt"));
    Touch(b.File(L"new.txt"));
    REQUIRE(sink.WaitForCount(1, 5000));
    Sleep(500);
    const auto ready = sink.Snapshot();
    REQUIRE(ready.size() == 1);
    CHECK(ready[0].path == b.File(L"new.txt"));
    engine.Stop();
}
