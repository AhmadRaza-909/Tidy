// tidy_watch: console harness for the M1 watcher (development tool, not shipped).
//
// Watches one folder with Tidy's real engine (IOCP watcher, event queue,
// debounce) and prints every file whose quiet period has passed. On exit it
// prints one JSON line with latency statistics, CPU time and memory, which
// tools/bench_watchers.ps1 uses to compare against polling and Python watchdog.
//
//   tidy_watch <folder> [--recursive] [--quiet MS] [--buffer BYTES]
//              [--count N] [--seconds S] [--quiet-output]
//
// Latency columns (the statistics count each file once, at its first
// notification; with --quiet 0 a new file is reported for its creation and
// again for its first write):
//   detect  = time the watcher saw the last event - file creation time
//   ready   = time the quiet period ended - file creation time

#include "core/engine.h"
#include "core/log.h"
#include "core/path.h"
#include "core/text.h"
#include "core/win.h"

#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <string>
#include <unordered_set>
#include <vector>

namespace {

HANDLE g_done = nullptr;

BOOL WINAPI OnCtrl(DWORD) {
    SetEvent(g_done);
    return TRUE;
}

struct Clock {
    std::uint64_t qpc0 = 0;
    std::uint64_t ft0 = 0;
    std::uint64_t frequency = 1;
    // QPC ticks -> FILETIME (100 ns), anchored once at startup.
    std::uint64_t ToFileTime(std::uint64_t qpc) const {
        const std::uint64_t delta = qpc - qpc0;
        return ft0 + (delta / frequency) * 10000000ull +
               (delta % frequency) * 10000000ull / frequency;
    }
};

double Percentile(std::vector<double> values, double p) {
    if (values.empty()) {
        return 0;
    }
    std::sort(values.begin(), values.end());
    const std::size_t index =
        static_cast<std::size_t>(p * static_cast<double>(values.size() - 1) + 0.5);
    return values[std::min(index, values.size() - 1)];
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) {
        std::fwprintf(stderr,
                      L"usage: tidy_watch <folder> [--recursive] [--quiet MS] [--buffer BYTES] "
                      L"[--count N] [--seconds S] [--quiet-output]\n");
        return 2;
    }
    tidy::Settings settings;
    tidy::WatchedFolder folder;
    folder.path = argv[1];
    unsigned long buffer = tidy::Watcher::kDefaultBufferBytes;
    std::uint64_t stopAfter = 0;
    unsigned long seconds = 0;
    bool printEach = true;
    for (int i = 2; i < argc; ++i) {
        const std::wstring_view arg = argv[i];
        const bool hasValue = i + 1 < argc;
        if (arg == L"--recursive") {
            folder.recursive = true;
        } else if (arg == L"--quiet" && hasValue) {
            settings.quietPeriodMs = static_cast<std::uint32_t>(_wtoi(argv[++i]));
        } else if (arg == L"--buffer" && hasValue) {
            buffer = static_cast<unsigned long>(_wtoi(argv[++i]));
        } else if (arg == L"--count" && hasValue) {
            stopAfter = static_cast<std::uint64_t>(_wtoi64(argv[++i]));
        } else if (arg == L"--seconds" && hasValue) {
            seconds = static_cast<unsigned long>(_wtoi(argv[++i]));
        } else if (arg == L"--quiet-output") {
            printEach = false;
        }
    }
    settings.folders.push_back(folder);
    settings.setupComplete = true;

    Clock timeBase;
    LARGE_INTEGER value{};
    QueryPerformanceFrequency(&value);
    timeBase.frequency = static_cast<std::uint64_t>(value.QuadPart);
    QueryPerformanceCounter(&value);
    timeBase.qpc0 = static_cast<std::uint64_t>(value.QuadPart);
    FILETIME now{};
    GetSystemTimePreciseAsFileTime(&now);
    timeBase.ft0 = tidy::FileTimeToU64(now.dwLowDateTime, now.dwHighDateTime);

    g_done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    SetConsoleCtrlHandler(&OnCtrl, TRUE);

    std::vector<double> detect;
    std::vector<double> ready;
    std::atomic<std::uint64_t> count{0};         // distinct files
    std::atomic<std::uint64_t> notifications{0}; // ready notifications
    std::unordered_set<std::wstring, tidy::PathKeyHash, tidy::PathKeyEqual> seen;
    SRWLOCK lock = SRWLOCK_INIT;

    tidy::EngineOptions options;
    options.watchBufferBytes = buffer;
    options.readyHook = [&](const tidy::ReadyFile& file) {
        WIN32_FILE_ATTRIBUTE_DATA data{};
        const std::wstring extended = tidy::ToExtendedPath(file.path);
        double detectMs = -1;
        double readyMs = -1;
        if (GetFileAttributesExW(extended.c_str(), GetFileExInfoStandard, &data)) {
            const auto created = static_cast<double>(tidy::FileTimeToU64(
                data.ftCreationTime.dwLowDateTime, data.ftCreationTime.dwHighDateTime));
            detectMs =
                (static_cast<double>(timeBase.ToFileTime(file.lastEventQpc)) - created) / 10000.0;
            readyMs = (static_cast<double>(timeBase.ToFileTime(file.readyQpc)) - created) / 10000.0;
        }
        AcquireSRWLockExclusive(&lock);
        const bool first = seen.insert(file.path).second;
        if (first && detectMs >= 0) {
            detect.push_back(detectMs);
            ready.push_back(readyMs);
        }
        ReleaseSRWLockExclusive(&lock);
        ++notifications;
        if (printEach) {
            std::fwprintf(stdout, L"ready  events=%u  detect=%.1f ms  ready=%.1f ms  %ls\n",
                          file.events, detectMs, readyMs, file.path.c_str());
            std::fflush(stdout);
        }
        if (first && ++count == stopAfter) {
            SetEvent(g_done);
        }
    };

    tidy::Logger logger; // never opened: lines stay queued (bounded) and are discarded
    tidy::Engine engine(logger, options);
    if (const unsigned long error = engine.Start(settings); error != ERROR_SUCCESS) {
        std::fwprintf(stderr, L"engine failed to start: error %lu\n", error);
        return 1;
    }
    engine.WaitUntilWatching(10000);
    const auto folders = engine.Folders();
    if (folders.empty() || !folders[0].available) {
        std::fwprintf(stderr, L"cannot watch %ls (error %lu)\n", folder.path.c_str(),
                      folders.empty() ? 0ul : folders[0].error);
        return 1;
    }
    std::fwprintf(stderr, L"watching %ls; quiet period %u ms. Ctrl+C to stop.\n",
                  folders[0].path.c_str(), settings.quietPeriodMs);
    std::fflush(stderr);

    WaitForSingleObject(g_done, seconds != 0 ? seconds * 1000 : INFINITE);
    engine.Stop();

    FILETIME created{}, exited{}, kernel{}, user{};
    GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
    const double cpuMs =
        static_cast<double>(tidy::FileTimeToU64(kernel.dwLowDateTime, kernel.dwHighDateTime) +
                            tidy::FileTimeToU64(user.dwLowDateTime, user.dwHighDateTime)) /
        10000.0;
    PROCESS_MEMORY_COUNTERS_EX memory{};
    memory.cb = sizeof(memory);
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),
                         sizeof(memory));
    std::fwprintf(
        stdout,
        L"{\"tool\":\"tidy\",\"files\":%llu,\"notifications\":%llu,\"dropped_events\":%llu,"
        L"\"detect_p50_ms\":%.1f,\"detect_p95_ms\":%.1f,\"detect_p99_ms\":%.1f,"
        L"\"ready_p50_ms\":%.1f,\"ready_p95_ms\":%.1f,\"ready_p99_ms\":%.1f,"
        L"\"cpu_ms\":%.1f,\"peak_working_set_kb\":%llu,\"private_kb\":%llu}\n",
        static_cast<unsigned long long>(count.load()),
        static_cast<unsigned long long>(notifications.load()),
        static_cast<unsigned long long>(engine.EventsDropped()), Percentile(detect, 0.50),
        Percentile(detect, 0.95), Percentile(detect, 0.99), Percentile(ready, 0.50),
        Percentile(ready, 0.95), Percentile(ready, 0.99), cpuMs,
        static_cast<unsigned long long>(memory.PeakWorkingSetSize / 1024),
        static_cast<unsigned long long>(memory.PrivateUsage / 1024));
    return 0;
}
