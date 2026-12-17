// End-to-end: real folders, real files, the full pipeline (M2 acceptance:
// browser-style rename, locked file waits then moves, no overwrites).
#include "check.h"
#include "test_util.h"

#include "core/engine.h"
#include "core/path.h"

#include <psapi.h>

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace tidy;
using tidytest::Exists;
using tidytest::ReadAll;
using tidytest::TempDir;

namespace {

void Write(const std::wstring& path, const char* data, DWORD disposition = CREATE_ALWAYS) {
    const HANDLE h = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                                 disposition, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(h, data, static_cast<DWORD>(std::strlen(data)), &written, nullptr);
        CloseHandle(h);
    }
}

// Watches <temp>\in; rule "Documents": pdf/txt -> <temp>\out (or `destination`).
struct Fixture {
    TempDir temp;
    std::wstring in;
    std::wstring out;
    Logger log;
    std::unique_ptr<Engine> engine;

    explicit Fixture(std::uint32_t quietMs = 300, bool setupComplete = true,
                     std::wstring destination = L"", bool recursive = false,
                     bool throttle = false) {
        in = temp.File(L"in");
        out = temp.File(L"out");
        CreateDirectoryW(in.c_str(), nullptr);
        Settings s;
        WatchedFolder folder;
        folder.path = in;
        folder.recursive = recursive;
        s.folders.push_back(folder);
        Rule rule;
        rule.name = L"Documents";
        rule.extensions = {L"pdf", L"txt"};
        rule.destination = destination.empty() ? out : destination;
        s.rules.push_back(rule);
        s.quietPeriodMs = quietMs;
        s.setupComplete = setupComplete;
        EngineOptions options;
        options.throttle = throttle;
        engine = std::make_unique<Engine>(log, options);
        engine->Start(s);
        engine->WaitUntilWatching(5000);
    }

    ~Fixture() {
        engine->Stop();
        for (const std::wstring& dir : {in, out}) {
            tidytest::TempDir::RemoveTree(dir);
        }
    }

    bool WaitMoved(std::uint64_t count, DWORD timeoutMs = 10000) {
        const ULONGLONG deadline = GetTickCount64() + timeoutMs;
        while (engine->Stats().moved < count) {
            if (GetTickCount64() > deadline) {
                return false;
            }
            Sleep(20);
        }
        return true;
    }
};

} // namespace

TIDY_TEST(EngineMove_MovesAMatchingFile) {
    Fixture f;
    Write(f.in + L"\\report.pdf", "pdf bytes");
    Write(f.in + L"\\photo.png", "not matched");
    REQUIRE(f.WaitMoved(1));
    Sleep(400);
    CHECK(ReadAll(f.out + L"\\report.pdf") == "pdf bytes");
    CHECK(!Exists(f.in + L"\\report.pdf"));
    CHECK(Exists(f.in + L"\\photo.png")); // no rule: left alone
    CHECK(f.engine->Stats().unmatched == 1);
    CHECK(f.engine->Stats().moved == 1);
}

TIDY_TEST(EngineMove_NothingMovesBeforeSetupIsComplete) {
    Fixture f(200, false);
    Write(f.in + L"\\report.pdf", "x");
    Sleep(1000);
    CHECK(Exists(f.in + L"\\report.pdf"));
    CHECK(f.engine->Stats().moved == 0);
}

TIDY_TEST(EngineMove_BrowserStyleDownloadMovesOnlyAfterRename) {
    Fixture f(300);
    const std::wstring partial = f.in + L"\\manual.pdf.crdownload";
    for (int i = 0; i < 5; ++i) {
        Write(partial, "chunk", OPEN_ALWAYS);
        Sleep(100);
    }
    Sleep(600); // longer than the quiet period: still not touched
    CHECK(Exists(partial));
    CHECK(f.engine->Stats().moved == 0);
    REQUIRE(MoveFileExW(partial.c_str(), (f.in + L"\\manual.pdf").c_str(), 0));
    REQUIRE(f.WaitMoved(1));
    CHECK(ReadAll(f.out + L"\\manual.pdf") == "chunkchunkchunkchunkchunk");
}

TIDY_TEST(EngineMove_FirefoxPlaceholderWaitsForThePartFile) {
    Fixture f(200);
    const std::wstring placeholder = f.in + L"\\paper.pdf";
    Write(placeholder, "");                       // empty placeholder under the final name
    Write(placeholder + L".part", "downloading"); // data goes here
    Sleep(900);
    CHECK(Exists(placeholder));
    CHECK(f.engine->Stats().moved == 0);
    // Firefox finishes: the .part file replaces the placeholder.
    REQUIRE(MoveFileExW((placeholder + L".part").c_str(), placeholder.c_str(),
                        MOVEFILE_REPLACE_EXISTING));
    REQUIRE(f.WaitMoved(1, 15000));
    CHECK(ReadAll(f.out + L"\\paper.pdf") == "downloading");
}

TIDY_TEST(EngineMove_LockedFileWaitsThenMoves) {
    Fixture f(200);
    const std::wstring path = f.in + L"\\locked.txt";
    Write(path, "data");
    const HANDLE holder = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(holder != INVALID_HANDLE_VALUE);
    Sleep(1200); // quiet period passed; the open handle blocks the move
    CHECK(Exists(path));
    CHECK(f.engine->Stats().moved == 0);
    CloseHandle(holder);
    REQUIRE(f.WaitMoved(1, 15000)); // next backoff retry (1.5 s, 3 s, ...) moves it
    CHECK(ReadAll(f.out + L"\\locked.txt") == "data");
}

TIDY_TEST(EngineMove_ConflictGetsANewNameAndNothingIsOverwritten) {
    Fixture f(200);
    CreateDirectoryW(f.out.c_str(), nullptr);
    Write(f.out + L"\\notes.txt", "existing");
    Write(f.in + L"\\notes.txt", "incoming");
    REQUIRE(f.WaitMoved(1));
    CHECK(ReadAll(f.out + L"\\notes.txt") == "existing");
    CHECK(ReadAll(f.out + L"\\notes (1).txt") == "incoming");
}

TIDY_TEST(EngineMove_DestinationInsideTheWatchedFolderIsNotReprocessed) {
    Fixture f(200, true, L"", true);
    // Re-target the rule into a subfolder of the (recursively) watched folder.
    Settings s;
    WatchedFolder folder;
    folder.path = f.in;
    folder.recursive = true;
    s.folders.push_back(folder);
    Rule rule;
    rule.name = L"Documents";
    rule.extensions = {L"pdf"};
    rule.destination = f.in + L"\\Sorted";
    s.rules.push_back(rule);
    s.quietPeriodMs = 200;
    s.setupComplete = true;
    f.engine->ApplySettings(s);
    Sleep(300);
    Write(f.in + L"\\loop.pdf", "x");
    REQUIRE(f.WaitMoved(1));
    Sleep(1500); // plenty of time for a (wrong) second round
    CHECK(f.engine->Stats().moved == 1);
    CHECK(Exists(f.in + L"\\Sorted\\loop.pdf"));
}

TIDY_TEST(EngineMove_InvalidDestinationIsFlaggedNotFatal) {
    Fixture f(200, true, L"{NoSuchToken}\\x");
    Write(f.in + L"\\a.pdf", "x");
    Sleep(1000);
    CHECK(Exists(f.in + L"\\a.pdf"));
    const auto problems = f.engine->RuleProblems();
    REQUIRE(problems.size() == 1);
    CHECK(problems[0].find(L"NoSuchToken") != std::wstring::npos);
    // The pipeline keeps working for other files after fixing the rule.
    CHECK(f.engine->Running());
}

TIDY_TEST(EngineMove_BurstOf1000FilesIsOrganized) {
    Fixture f(500);
    LARGE_INTEGER freq{}, start{}, end{};
    QueryPerformanceFrequency(&freq);
    PROCESS_MEMORY_COUNTERS_EX before{};
    before.cb = sizeof(before);
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&before),
                         sizeof(before));
    FILETIME c{}, e{}, k0{}, u0{}, k1{}, u1{};
    GetProcessTimes(GetCurrentProcess(), &c, &e, &k0, &u0);
    QueryPerformanceCounter(&start);
    for (int i = 0; i < 1000; ++i) {
        std::wstring name = f.in + L"\\burst-";
        AppendDecimal(name, static_cast<std::uint64_t>(i), 4);
        name += L".txt";
        Write(name, "burst");
    }
    CHECK(f.WaitMoved(1000, 60000));
    QueryPerformanceCounter(&end);
    GetProcessTimes(GetCurrentProcess(), &c, &e, &k1, &u1);
    PROCESS_MEMORY_COUNTERS_EX after{};
    after.cb = sizeof(after);
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&after),
                         sizeof(after));
    const double wallMs = static_cast<double>(end.QuadPart - start.QuadPart) * 1000.0 /
                          static_cast<double>(freq.QuadPart);
    const double cpuMs = static_cast<double>(FileTimeToU64(k1.dwLowDateTime, k1.dwHighDateTime) -
                                             FileTimeToU64(k0.dwLowDateTime, k0.dwHighDateTime) +
                                             FileTimeToU64(u1.dwLowDateTime, u1.dwHighDateTime) -
                                             FileTimeToU64(u0.dwLowDateTime, u0.dwHighDateTime)) /
                         10000.0;
    int present = 0;
    for (int i = 0; i < 1000; ++i) {
        std::wstring name = f.out + L"\\burst-";
        AppendDecimal(name, static_cast<std::uint64_t>(i), 4);
        name += L".txt";
        present += Exists(name) ? 1 : 0;
    }
    std::fwprintf(
        stdout,
        L"    burst 1000: %d moved, wall %.0f ms (incl. 500 ms quiet), process CPU %.0f ms, "
        L"private bytes +%lld KB\n",
        present, wallMs, cpuMs,
        (static_cast<long long>(after.PrivateUsage) - static_cast<long long>(before.PrivateUsage)) /
            1024);
    CHECK(present == 1000);
    CHECK(f.engine->Stats().failed == 0);
}

TIDY_TEST(EngineMove_ThrottledBurstIsPacedAndComplete) {
    // With throttling (the default in tidy.exe), the worker uses at most 12 ms
    // of CPU per 100 ms window (D-069): a large batch is spread out, and every
    // file still moves, once.
    // Files created while paused are found together by the rescan on resume,
    // so they form one batch.
    Fixture f(200, true, L"", false, true);
    constexpr int kFiles = 600;
    f.engine->Pause(0);
    for (int i = 0; i < 100 && !f.engine->Status().paused; ++i) {
        Sleep(10);
    }
    REQUIRE(f.engine->Status().paused);
    for (int i = 0; i < kFiles; ++i) {
        std::wstring name = f.in + L"\\paced-";
        AppendDecimal(name, static_cast<std::uint64_t>(i), 3);
        name += L".txt";
        Write(name, "paced");
    }
    f.engine->Resume();
    REQUIRE(f.WaitMoved(kFiles, 120000));
    Sleep(300);
    int present = 0;
    for (int i = 0; i < kFiles; ++i) {
        std::wstring name = f.out + L"\\paced-";
        AppendDecimal(name, static_cast<std::uint64_t>(i), 3);
        name += L".txt";
        present += Exists(name) ? 1 : 0;
    }
    const EngineStats stats = f.engine->Stats();
    std::wstring message = L"throttled batch of 600: pauses ";
    AppendDecimal(message, stats.burstPauses);
    std::fwprintf(stdout, L"    %ls\n", message.c_str());
    CHECK(present == kFiles);
    CHECK(stats.moved == static_cast<std::uint64_t>(kFiles) && stats.failed == 0);
    CHECK(stats.burstPauses > 0);
}
