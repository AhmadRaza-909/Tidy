#include "check.h"
#include "test_util.h"

#include "core/engine.h"
#include "core/log.h"

#include <string>

using tidy::Engine;
using tidy::Logger;
using tidy::LogLevel;
using tidytest::Contains;
using tidytest::ReadAll;
using tidytest::TempDir;

namespace {

// Test-side polling is fine here; the engine itself never polls.
bool WaitForFileToContain(const std::wstring& path, std::string_view text, DWORD timeoutMs) {
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    do {
        if (Contains(ReadAll(path), text)) {
            return true;
        }
        Sleep(10);
    } while (GetTickCount64() < deadline);
    return false;
}

} // namespace

TIDY_TEST(Engine_WorkerFlushesQueuedLinesWithoutBeingAsked) {
    TempDir temp;
    const std::wstring path = temp.File(L"tidy.log");
    Logger log;
    REQUIRE(log.Open(path) == ERROR_SUCCESS);
    Engine engine(log);
    REQUIRE(engine.Start(tidy::Settings{}) == ERROR_SUCCESS);
    CHECK(engine.Running());

    log.Write(LogLevel::Info, L"t", L"written by the worker");
    CHECK(WaitForFileToContain(path, "[t] written by the worker", 2000));
    engine.Stop();
    CHECK(!engine.Running());
}

TIDY_TEST(Engine_StopFlushesEverything) {
    TempDir temp;
    const std::wstring path = temp.File(L"tidy.log");
    Logger log;
    REQUIRE(log.Open(path) == ERROR_SUCCESS);
    Engine engine(log);
    REQUIRE(engine.Start(tidy::Settings{}) == ERROR_SUCCESS);
    for (int i = 0; i < 100; ++i) {
        log.Write(LogLevel::Info, L"t", L"burst");
    }
    log.Write(LogLevel::Info, L"t", L"last line");
    engine.Stop();
    CHECK(Contains(ReadAll(path), "[t] last line"));
    engine.Stop(); // second Stop is harmless
}

TIDY_TEST(Engine_WorkerThreadIsNamedForDiagnostics) {
    TempDir temp;
    Logger log;
    REQUIRE(log.Open(temp.File(L"tidy.log")) == ERROR_SUCCESS);
    log.SetMinLevel(LogLevel::Debug);
    Engine engine(log);
    REQUIRE(engine.Start(tidy::Settings{}) == ERROR_SUCCESS);
    // The worker names itself before logging "worker thread started".
    CHECK(WaitForFileToContain(temp.File(L"tidy.log"), "worker thread started", 2000));

    const HANDLE thread =
        OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, engine.WorkerThreadId());
    REQUIRE(thread != nullptr);
    PWSTR name = nullptr;
    const HRESULT hr = GetThreadDescription(thread, &name);
    CHECK(SUCCEEDED(hr));
    if (SUCCEEDED(hr)) {
        CHECK(std::wstring_view(name) == L"tidy-worker");
        LocalFree(name);
    }
    CloseHandle(thread);
    engine.Stop();
}
