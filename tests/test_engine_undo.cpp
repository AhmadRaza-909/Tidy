// History and undo through the engine (M3 acceptance: undo restores correctly).
#include "check.h"
#include "test_util.h"

#include "core/engine.h"

#include <cstring>
#include <memory>
#include <string>

using namespace tidy;
using tidytest::Exists;
using tidytest::ReadAll;
using tidytest::TempDir;

namespace {

void Write(const std::wstring& path, const char* data) {
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD written = 0;
    WriteFile(h, data, static_cast<DWORD>(std::strlen(data)), &written, nullptr);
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

struct UndoFixture {
    TempDir temp;
    std::wstring in, out, data;
    Logger log;
    std::unique_ptr<Engine> engine;

    UndoFixture() {
        in = temp.File(L"in");
        out = temp.File(L"out");
        data = temp.File(L"data");
        for (const std::wstring& d : {in, out, data}) {
            CreateDirectoryW(d.c_str(), nullptr);
        }
        Start();
    }

    void Start() {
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
        EngineOptions options;
        options.dataDir = data;
        options.throttle = false;
        engine = std::make_unique<Engine>(log, options);
        engine->Start(s);
        engine->WaitUntilWatching(5000);
    }

    ~UndoFixture() {
        if (engine) {
            engine->Stop();
            engine.reset();
        }
        for (const std::wstring& d : {in, out, data}) {
            TempDir::RemoveTree(d);
        }
    }
};

} // namespace

TIDY_TEST(Undo_RestoresTheFileAndRecordsIt) {
    UndoFixture f;
    Write(f.in + L"\\a.pdf", "A");
    REQUIRE(WaitFor([&] { return f.engine->Stats().moved == 1; }));
    auto recent = f.engine->RecentHistory(10);
    REQUIRE(recent.size() == 1);
    CHECK(recent[0].from == f.in + L"\\a.pdf");
    CHECK(recent[0].to == f.out + L"\\a.pdf");
    CHECK(recent[0].rule == L"Docs");
    CHECK(f.engine->MovedToday() == 1);

    f.engine->Undo(recent[0].id);
    REQUIRE(WaitFor([&] { return Exists(f.in + L"\\a.pdf"); }));
    CHECK(!Exists(f.out + L"\\a.pdf"));
    CHECK(ReadAll(f.in + L"\\a.pdf") == "A");
    REQUIRE(WaitFor([&] { return f.engine->RecentHistory(1)[0].state == UndoState::Undone; }));

    // The restored file is not organized again, even after its quiet period.
    Sleep(1200);
    CHECK(Exists(f.in + L"\\a.pdf"));
    CHECK(f.engine->Stats().moved == 1);
}

TIDY_TEST(Undo_TakenNameGetsRestoredSuffix) {
    UndoFixture f;
    Write(f.in + L"\\b.pdf", "moved one");
    REQUIRE(WaitFor([&] { return f.engine->Stats().moved == 1; }));
    // Another file now has the original name. Hidden, so the engine skips it.
    const std::wstring blocker = f.in + L"\\b.pdf";
    Write(blocker, "blocker");
    REQUIRE(SetFileAttributesW(blocker.c_str(), FILE_ATTRIBUTE_HIDDEN));
    f.engine->UndoLast();
    REQUIRE(WaitFor([&] { return Exists(f.in + L"\\b (restored).pdf"); }));
    CHECK(ReadAll(f.in + L"\\b (restored).pdf") == "moved one");
    CHECK(ReadAll(blocker) == "blocker"); // never overwritten
    REQUIRE(WaitFor(
        [&] { return f.engine->RecentHistory(1)[0].restoredTo == f.in + L"\\b (restored).pdf"; }));
}

TIDY_TEST(Undo_MissingFileIsMarkedNotUndoable) {
    UndoFixture f;
    Write(f.in + L"\\c.pdf", "C");
    REQUIRE(WaitFor([&] { return f.engine->Stats().moved == 1; }));
    REQUIRE(DeleteFileW((f.out + L"\\c.pdf").c_str()));
    f.engine->UndoLast();
    REQUIRE(WaitFor([&] { return f.engine->RecentHistory(1)[0].state == UndoState::NotUndoable; }));
    CHECK(!Exists(f.in + L"\\c.pdf"));
    CHECK(f.engine->Running());
}

TIDY_TEST(Undo_HistorySurvivesARestartAndUndoSince) {
    UndoFixture f;
    Write(f.in + L"\\d1.pdf", "1");
    Write(f.in + L"\\d2.pdf", "2");
    REQUIRE(WaitFor([&] { return f.engine->Stats().moved == 2; }));
    f.engine->Stop();
    f.engine.reset();
    const std::string text = ReadAll(f.data + L"\\history.jsonl");
    CHECK(tidytest::CountOccurrences(text, "\"op\":\"move\"") == 2);

    f.Start();
    REQUIRE(WaitFor([&] { return f.engine->RecentHistory(10).size() == 2; }));
    f.engine->UndoSince(5); // everything from the last 5 minutes
    REQUIRE(WaitFor([&] { return Exists(f.in + L"\\d1.pdf") && Exists(f.in + L"\\d2.pdf"); }));
    CHECK(f.engine->RecentHistory(10)[0].state == UndoState::Undone);
    CHECK(f.engine->RecentHistory(10)[1].state == UndoState::Undone);
}

TIDY_TEST(Undo_OrganizeExistingMovesAConfirmedPlan) {
    UndoFixture f;
    // Present before the engine cared (created while setup is irrelevant: the
    // live pipeline would also move it, so stop watching first).
    Settings s;
    s.setupComplete = true;
    WatchedFolder folder;
    folder.path = f.in;
    s.folders.push_back(folder);
    Rule r;
    r.name = L"Docs";
    r.extensions = {L"pdf"};
    r.destination = f.out;
    s.rules.push_back(r);
    Settings unwatched = s;
    unwatched.folders[0].enabled = false;
    f.engine->ApplySettings(unwatched);
    Sleep(200);
    Write(f.in + L"\\old1.pdf", "x");
    Write(f.in + L"\\old2.pdf", "y");
    Write(f.in + L"\\keep.txt", "z");
    const OrganizePlan plan = f.engine->PlanExisting(s);
    REQUIRE(plan.moves.size() == 2);
    CHECK(Exists(f.in + L"\\old1.pdf")); // dry run only
    f.engine->OrganizeNow(plan.moves);
    REQUIRE(WaitFor([&] { return f.engine->Stats().moved == 2; }));
    CHECK(Exists(f.out + L"\\old1.pdf") && Exists(f.out + L"\\old2.pdf"));
    CHECK(Exists(f.in + L"\\keep.txt"));
    CHECK(f.engine->RecentHistory(10).size() == 2);
}

TIDY_TEST(Undo_AskBeforeMovingQueuesForApproval) {
    UndoFixture f;
    Settings s;
    s.setupComplete = true;
    s.askBeforeMoving = true;
    s.quietPeriodMs = 200;
    WatchedFolder folder;
    folder.path = f.in;
    s.folders.push_back(folder);
    Rule r;
    r.name = L"Docs";
    r.extensions = {L"pdf"};
    r.destination = f.out;
    s.rules.push_back(r);
    f.engine->ApplySettings(s);
    Sleep(200);
    Write(f.in + L"\\ask.pdf", "?");
    REQUIRE(WaitFor([&] { return f.engine->PendingApprovals().size() == 1; }));
    CHECK(Exists(f.in + L"\\ask.pdf"));
    f.engine->ApprovePending();
    REQUIRE(WaitFor([&] { return Exists(f.out + L"\\ask.pdf"); }));
    CHECK(f.engine->PendingApprovals().empty());
}
