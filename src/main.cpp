// tidy.exe entry point: single-instance check, logging, engine, tray UI.

#include "core/win.h"

#include <psapi.h>
#include <shellapi.h>

#include "core/cli.h"
#include "core/engine.h"
#include "core/log.h"
#include "core/paths.h"
#include "core/text.h"
#include "ui/single_instance.h"
#include "ui/tray_app.h"
#include "version.h"

namespace {

// Process exit codes (documented in README.md).
constexpr int kExitOk = 0;
constexpr int kExitRunningInstanceDidNotRespond = 2;
constexpr int kExitStartupFailed = 3;

constexpr wchar_t kTag[] = L"app";

tidy::CommandLine ReadCommandLine() {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv == nullptr) {
        return {};
    }
    tidy::CommandLine result = tidy::ParseCommandLine(argc, argv);
    LocalFree(argv);
    return result;
}

std::uint64_t ToUInt64(const FILETIME& time) {
    return (static_cast<std::uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
}

// Startup time is measured from the moment the kernel created the process
// object, so it includes image loading and DLL initialization, not just our
// own code. tools/measure_idle.ps1 parses this line.
void LogStartupMetrics() {
    FILETIME now{};
    GetSystemTimePreciseAsFileTime(&now);
    std::wstring message = L"ready:";
    FILETIME created{}, exited{}, kernel{}, user{};
    if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) {
        const std::uint64_t start = ToUInt64(created);
        const std::uint64_t end = ToUInt64(now);
        message += L" startup_us=";
        tidy::AppendDecimal(message, end > start ? (end - start) / 10 : 0); // 100 ns units
    }
    PROCESS_MEMORY_COUNTERS_EX memory{};
    memory.cb = sizeof(memory);
    if (GetProcessMemoryInfo(GetCurrentProcess(),
                             reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory))) {
        message += L" working_set_kb=";
        tidy::AppendDecimal(message, memory.WorkingSetSize / 1024);
        message += L" private_kb=";
        tidy::AppendDecimal(message, memory.PrivateUsage / 1024);
    }
    tidy::LogInfo(kTag, message);
}

void OpenLog(const tidy::CommandLine& options) {
    tidy::Logger& log = tidy::AppLog();
    log.SetMinLevel(options.verbose ? tidy::LogLevel::Debug : tidy::LogLevel::Info);

    const std::wstring dataDir = tidy::DataDirectory(options.portable);
    unsigned long error = ERROR_PATH_NOT_FOUND;
    if (!dataDir.empty()) {
        error = tidy::EnsureDirectory(dataDir);
    }
    if (error == ERROR_SUCCESS) {
        error = log.Open(tidy::JoinPath(dataDir, L"tidy.log"));
    }
    // If the log cannot be opened, Tidy still runs; lines are discarded. The
    // settings window (M4) will surface this to the user.
    (void)error;

    std::wstring message = L"Tidy " TIDY_VERSION_WSTRING L" starting";
    if (options.portable) {
        message += L" (portable)";
    }
    message += L", data folder: ";
    message += dataDir;
    tidy::LogInfo(kTag, message);
    for (const std::wstring& arg : options.unknown) {
        tidy::LogWarn(kTag, L"ignoring unknown command-line argument: " + arg);
    }
}

} // namespace

int WINAPI wWinMain(_In_ HINSTANCE, _In_opt_ HINSTANCE, _In_ LPWSTR, _In_ int) {
    const tidy::CommandLine options = ReadCommandLine();

    // Before anything else: if Tidy is already running in this session, hand
    // over to it and exit without touching the log or data folder.
    tidy::ui::SingleInstance instance;
    switch (instance.Acquire()) {
    case tidy::ui::SingleInstance::Role::Second:
        return instance.NotifyFirstInstance(5000) ? kExitOk : kExitRunningInstanceDidNotRespond;
    case tidy::ui::SingleInstance::Role::Error:
        return kExitStartupFailed;
    case tidy::ui::SingleInstance::Role::First:
        break;
    }

    OpenLog(options);
    tidy::Logger& log = tidy::AppLog();

    // M3 loads config.json here; until then nothing is watched.
    tidy::Settings settings;
    tidy::Engine engine(log);
    if (const unsigned long error = engine.Start(settings); error != ERROR_SUCCESS) {
        std::wstring message = L"could not start the worker thread, error ";
        tidy::AppendDecimal(message, error);
        tidy::LogError(kTag, message);
        log.Close();
        return kExitStartupFailed;
    }

    int exitCode = kExitStartupFailed;
    {
        tidy::ui::TrayApp app(engine, options.headless);
        if (app.Create()) {
            instance.SignalReady();
            LogStartupMetrics();
            exitCode = app.Run();
        }
    }

    tidy::LogInfo(kTag, L"exiting");
    engine.Stop();
    log.Close();
    return exitCode;
}
