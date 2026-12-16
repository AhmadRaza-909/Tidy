// Pause/resume (FR-U2) and learning suggestions (FR-D5) through the engine.
#include "check.h"
#include "test_util.h"

#include "core/engine.h"

#include <cstring>
#include <memory>
#include <string>

using namespace tidy;
using tidytest::Exists;
using tidytest::TempDir;

namespace {

void Write(const std::wstring& path) {
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD written = 0;
    WriteFile(h, "x", 1, &written, nullptr);
    CloseHandle(h);
}

template <typename Pred> bool WaitFor(Pred pred, DWORD timeoutMs = 10000) {
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    while (!pred()) {
        if (GetTickCount64() > deadline) {
            return false;
        }
        Sleep(20);
    }
    return true;
}

Settings OneFolder(const std::wstring& in, const std::wstring& out) {
    Settings s;
    WatchedFolder f;
    f.path = in;
    s.folders.push_back(f);
    Rule r;
    r.name = L"Docs";
    r.extensions = {L"pdf"};
    r.destination = out;
    s.rules.push_back(r);
    s.quietPeriodMs = 200;
    s.setupComplete = true;
    s.suggestionThreshold = 3;
    return s;
}

} // namespace

TIDY_TEST(Pause_NewFilesWaitUntilResume) {
    TempDir temp;
    const std::wstring in = temp.File(L"in");
    const std::wstring out = temp.File(L"out");
    CreateDirectoryW(in.c_str(), nullptr);
    Logger log;
    EngineOptions options;
    options.throttle = false;
    Engine engine(log, options);
    REQUIRE(engine.Start(OneFolder(in, out)) == ERROR_SUCCESS);
    REQUIRE(engine.WaitUntilWatching(5000));

    engine.Pause(0);
    REQUIRE(WaitFor([&] { return engine.Status().paused; }));
    Write(in + L"\\during.pdf");
    Sleep(800);
    CHECK(Exists(in + L"\\during.pdf")); // paused: not moved
    CHECK(engine.Stats().moved == 0);

    engine.Resume(); // the rescan picks up what arrived meanwhile
    REQUIRE(WaitFor([&] { return Exists(out + L"\\during.pdf"); }));
    CHECK(!engine.Status().paused);
    engine.Stop();
    TempDir::RemoveTree(in);
    TempDir::RemoveTree(out);
}

TIDY_TEST(Pause_TimedPauseEndsByItself) {
    TempDir temp;
    const std::wstring in = temp.File(L"in");
    CreateDirectoryW(in.c_str(), nullptr);
    Logger log;
    Engine engine(log);
    REQUIRE(engine.Start(OneFolder(in, temp.File(L"out"))) == ERROR_SUCCESS);
    REQUIRE(engine.WaitUntilWatching(5000));
    engine.Pause(1);
    REQUIRE(WaitFor([&] { return engine.Status().paused; }));
    CHECK(engine.Status().pausedUntil != 0);
    engine.Stop();
    TempDir::RemoveTree(in);
}

TIDY_TEST(Suggestions_AppearAtTheThresholdAndPersist) {
    TempDir temp;
    const std::wstring in = temp.File(L"in");
    const std::wstring data = temp.File(L"data");
    CreateDirectoryW(in.c_str(), nullptr);
    CreateDirectoryW(data.c_str(), nullptr);
    {
        Logger log;
        EngineOptions options;
        options.dataDir = data;
        options.throttle = false;
        Engine engine(log, options);
        REQUIRE(engine.Start(OneFolder(in, temp.File(L"out"))) == ERROR_SUCCESS);
        REQUIRE(engine.WaitUntilWatching(5000));
        Write(in + L"\\a.epub");
        Write(in + L"\\b.epub");
        REQUIRE(WaitFor([&] { return engine.Stats().unmatched == 2; }));
        CHECK(!engine.CurrentSuggestion().has_value()); // threshold is 3
        Write(in + L"\\c.epub");
        REQUIRE(WaitFor([&] { return engine.CurrentSuggestion().has_value(); }));
        CHECK(engine.CurrentSuggestion()->extension == L"epub");
        CHECK(engine.CurrentSuggestion()->count == 3);
        engine.Stop();
    }
    CHECK(tidytest::Contains(tidytest::ReadAll(data + L"\\stats.json"), "\"epub\": 3"));
    {
        // Counters survive a restart; a rule for the type ends the suggestion.
        Logger log;
        EngineOptions options;
        options.dataDir = data;
        Engine engine(log, options);
        Settings s = OneFolder(in, temp.File(L"out"));
        REQUIRE(engine.Start(s) == ERROR_SUCCESS);
        REQUIRE(WaitFor([&] { return engine.CurrentSuggestion().has_value(); }));
        s.rules[0].extensions.push_back(L"epub");
        engine.ApplySettings(s);
        REQUIRE(WaitFor([&] { return !engine.CurrentSuggestion().has_value(); }));
        engine.Stop();
    }
    TempDir::RemoveTree(in);
    TempDir::RemoveTree(data);
    TempDir::RemoveTree(temp.File(L"out"));
}
