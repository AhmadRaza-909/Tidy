// SPEC.md section 9 edge cases and FR-Z2 source rules, end to end through the engine.
#include "check.h"
#include "test_util.h"

#include "core/engine.h"
#include "core/path.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

using namespace tidy;
using tidytest::TempDir;

namespace {

bool ExistsX(const std::wstring& path) {
    return GetFileAttributesW(ToExtendedPath(path).c_str()) != INVALID_FILE_ATTRIBUTES;
}

void Write(const std::wstring& path, const char* data = "x") {
    const HANDLE h = CreateFileW(ToExtendedPath(path).c_str(), GENERIC_WRITE, 0, nullptr,
                                 CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD written = 0;
    WriteFile(h, data, static_cast<DWORD>(std::strlen(data)), &written, nullptr);
    CloseHandle(h);
}

bool WriteZone(const std::wstring& path, const char* referrer) {
    const HANDLE h =
        CreateFileW((ToExtendedPath(path) + L":Zone.Identifier").c_str(), GENERIC_WRITE, 0, nullptr,
                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    std::string text = "[ZoneTransfer]\r\nZoneId=3\r\nReferrerUrl=";
    text += referrer;
    text += "\r\nHostUrl=https://objects.githubusercontent.com/x\r\n";
    DWORD written = 0;
    WriteFile(h, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    CloseHandle(h);
    return true;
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

struct Rig {
    TempDir temp;
    std::wstring in, out;
    Logger log;
    std::unique_ptr<Engine> engine;

    explicit Rig(std::vector<Rule> rules, std::wstring watched = L"") {
        in = watched.empty() ? temp.File(L"in") : watched;
        out = temp.File(L"out");
        CreateDirectoryTree(in); // long-path safe
        Settings s;
        WatchedFolder f;
        f.path = in;
        s.folders.push_back(f);
        for (Rule& r : rules) {
            if (r.destination.empty()) {
                r.destination = out;
            }
        }
        s.rules = std::move(rules);
        s.quietPeriodMs = 200;
        s.setupComplete = true;
        EngineOptions options;
        options.throttle = false;
        options.retryIntervalMs = 3600000;
        engine = std::make_unique<Engine>(log, options);
        engine->Start(s);
        engine->WaitUntilWatching(5000);
    }
    ~Rig() {
        engine->Stop();
        TempDir::RemoveTree(in);
        TempDir::RemoveTree(out);
    }
};

Rule Ext(const wchar_t* ext) {
    Rule r;
    r.name = L"R";
    r.extensions = {ext};
    return r;
}

} // namespace

TIDY_TEST(Edge_SourceDomainRuleAndDomainToken) {
    Rule fromGithub;
    fromGithub.name = L"From GitHub";
    fromGithub.sourceDomains = {L"github.com"};
    Rig rig({fromGithub});
    // Re-target into {domain} to exercise the token as well.
    Settings s;
    WatchedFolder f;
    f.path = rig.in;
    s.folders.push_back(f);
    fromGithub.destination = rig.out + L"\\{domain}";
    s.rules = {fromGithub};
    s.quietPeriodMs = 200;
    s.setupComplete = true;
    rig.engine->ApplySettings(s);
    Sleep(200);

    // Build the file with its stream first, then move it into the watched folder.
    const std::wstring staging = rig.temp.File(L"tool.zip");
    Write(staging, "zip");
    if (!WriteZone(staging, "https://github.com/owner/project/releases")) {
        std::fwprintf(stdout, L"    skipped: no alternate data streams on this volume\n");
        return;
    }
    Write(rig.in + L"\\local.zip", "made here"); // no stream: must not match (FR-Z2)
    REQUIRE(MoveFileExW(staging.c_str(), (rig.in + L"\\tool.zip").c_str(), 0));
    REQUIRE(WaitFor([&] { return ExistsX(rig.out + L"\\github.com\\tool.zip"); }));
    Sleep(500);
    CHECK(ExistsX(rig.in + L"\\local.zip"));
    CHECK(rig.engine->Stats().moved == 1);
}

TIDY_TEST(Edge_UnicodeTrailingDotAndReservedNames) {
    Rig rig({Ext(L"txt")});
    const std::wstring names[] = {L"r\u00e9sum\u00e9 \u65e5\u672c \U0001F4C4.txt", L"CON.txt",
                                  L"aux.txt", L"spaces at end .txt"};
    for (const std::wstring& name : names) {
        Write(rig.in + L"\\" + name);
    }
    REQUIRE(WaitFor([&] { return rig.engine->Stats().moved == 4; }));
    for (const std::wstring& name : names) {
        CHECK(ExistsX(rig.out + L"\\" + name));
    }
}

TIDY_TEST(Edge_LongPathWatchedFolder) {
    TempDir scratch;
    std::wstring deep = scratch.Path();
    while (deep.size() < 300) {
        deep += L"\\deep-folder-name-to-go-past-max-path";
    }
    Rig rig({Ext(L"pdf")}, deep);
    REQUIRE(rig.engine->Folders().size() == 1);
    CHECK(rig.engine->Folders()[0].available);
    Write(deep + L"\\far.pdf");
    REQUIRE(WaitFor([&] { return ExistsX(rig.out + L"\\far.pdf"); }));
    std::wstring dir = deep;
    while (dir.size() > scratch.Path().size()) {
        RemoveDirectoryW(ToExtendedPath(dir).c_str());
        dir = std::wstring(ParentOf(dir));
    }
}

TIDY_TEST(Edge_FileVanishingBeforeItsQuietPeriodIsHarmless) {
    Rig rig({Ext(L"txt")});
    for (int i = 0; i < 50; ++i) {
        std::wstring name = rig.in + L"\\flash-";
        AppendDecimal(name, static_cast<std::uint64_t>(i));
        name += L".txt";
        Write(name);
        DeleteFileW(name.c_str());
    }
    Sleep(800);
    CHECK(rig.engine->Stats().moved == 0);
    CHECK(rig.engine->Stats().failed == 0);
    CHECK(rig.engine->Running());
    Write(rig.in + L"\\after.txt"); // still working afterwards
    CHECK(WaitFor([&] { return rig.engine->Stats().moved == 1; }));
}

TIDY_TEST(Edge_SymbolicLinksAreNeverMoved) {
    Rig rig({Ext(L"txt")});
    const std::wstring target = rig.temp.File(L"real.txt");
    Write(target);
    const std::wstring link = rig.in + L"\\link.txt";
    if (!CreateSymbolicLinkW(link.c_str(), target.c_str(),
                             SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
        std::fwprintf(stdout, L"    skipped: cannot create symbolic links here (error %lu)\n",
                      GetLastError());
        return;
    }
    Sleep(1000);
    CHECK(ExistsX(link)); // a reparse point: skipped (FR-S4)
    CHECK(rig.engine->Stats().moved == 0);
    DeleteFileW(link.c_str());
}

TIDY_TEST(Edge_RenamedWatchedFolderBecomesUnavailable) {
    Rig rig({Ext(L"txt")});
    const std::wstring renamed = rig.in + L"-renamed";
    REQUIRE(MoveFileExW(rig.in.c_str(), renamed.c_str(), 0));
    Write(renamed + L"\\inside.txt"); // event arrives with the old path
    CHECK(WaitFor([&] { return !rig.engine->Folders()[0].available; }));
    CHECK(ExistsX(renamed + L"\\inside.txt")); // nothing moved from the wrong place
    TempDir::RemoveTree(renamed);
}

TIDY_TEST(Edge_SystemFoldersAreNeverWatched) {
    wchar_t windows[MAX_PATH] = {};
    GetWindowsDirectoryW(windows, MAX_PATH);
    Logger log;
    Engine engine(log);
    Settings s;
    WatchedFolder f;
    f.path = windows;
    s.folders.push_back(f);
    s.setupComplete = true;
    REQUIRE(engine.Start(s) == ERROR_SUCCESS);
    REQUIRE(engine.WaitUntilWatching(5000));
    CHECK(engine.Folders().empty()); // refused (SPEC.md section 9)
    engine.Stop();
}
