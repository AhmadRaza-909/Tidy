#include "check.h"
#include "test_util.h"

#include "core/history.h"

#include <string>

using namespace tidy;
using tidytest::ReadAll;
using tidytest::TempDir;

namespace {

void Append(const std::wstring& path, const std::string& text) {
    const HANDLE h = CreateFileW(path.c_str(), FILE_APPEND_DATA, 0, nullptr, OPEN_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD written = 0;
    WriteFile(h, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    CloseHandle(h);
}

} // namespace

TIDY_TEST(History_TimeFormatRoundTrips) {
    std::uint64_t t = 0;
    REQUIRE(History::ParseTime(L"2026-12-16T20:15:03.123Z", t));
    CHECK(History::FormatTime(t) == "2026-12-16T20:15:03.123Z");
    CHECK(!History::ParseTime(L"2026-12-16 20:15:03", t));
}

TIDY_TEST(History_AppendsAndReloads) {
    TempDir temp;
    const std::wstring path = temp.File(L"history.jsonl");
    std::uint64_t first = 0;
    {
        History h(path, 1000);
        h.Load();
        first = h.AddMove(L"C:\\D\\a.pdf", L"C:\\Docs\\a.pdf", L"Documents", 10);
        h.AddMove(L"C:\\D\\b.png", L"C:\\Pics\\b.png", L"Images", 20);
        h.MarkUndone(first, L"C:\\D\\a.pdf");
        h.Sync();
    }
    const std::string text = ReadAll(path);
    CHECK(tidytest::CountOccurrences(text, "\n") == 3); // two moves, one undo record
    CHECK(tidytest::Contains(text, "\"op\":\"move\""));
    CHECK(tidytest::Contains(text, "\"rule\":\"Documents\""));

    History reloaded(path, 1000);
    CHECK(reloaded.Load() == 0);
    const auto recent = reloaded.Recent(10);
    REQUIRE(recent.size() == 2);
    CHECK(recent[0].from == L"C:\\D\\b.png"); // newest first
    CHECK(recent[0].state == UndoState::Undoable);
    CHECK(recent[1].state == UndoState::Undone);
    CHECK(recent[1].restoredTo == L"C:\\D\\a.pdf");
    CHECK(reloaded.NewestUndoable() == recent[0].id);
    // Ids continue after a restart.
    CHECK(reloaded.AddMove(L"x", L"y", L"r", 1) > recent[0].id);
}

TIDY_TEST(History_TornLastLineIsSkipped) {
    TempDir temp;
    const std::wstring path = temp.File(L"history.jsonl");
    Append(
        path,
        "{\"op\":\"move\",\"id\":1,\"t\":\"2026-01-01T00:00:00.000Z\",\"from\":\"a\",\"to\":\"b\","
        "\"rule\":\"r\",\"size\":1}\n"
        "{\"op\":\"move\",\"id\":2,\"t\":\"2026-01-01T00:00:01.000Z\",\"fr"); // power cut mid-line
    History h(path, 1000);
    CHECK(h.Load() == 1);
    CHECK(h.Recent(10).size() == 1);
    CHECK(h.AddMove(L"c", L"d", L"r", 1) == 2);
}

TIDY_TEST(History_LostEntriesAreNotUndoable) {
    History h(L"", 1000); // memory only
    const std::uint64_t id = h.AddMove(L"a", L"b", L"r", 1);
    h.MarkNotUndoable(id);
    HistoryEntry e;
    REQUIRE(h.Find(id, e));
    CHECK(e.state == UndoState::NotUndoable);
    CHECK(h.NewestUndoable() == 0);
}

TIDY_TEST(History_CapAndCompaction) {
    TempDir temp;
    const std::wstring path = temp.File(L"history.jsonl");
    History h(path, 50);
    h.Load();
    for (int i = 0; i < 400; ++i) {
        h.AddMove(L"C:\\in\\f", L"C:\\out\\f", L"r", static_cast<std::uint64_t>(i));
    }
    h.Sync();
    CHECK(h.Recent(1000).size() == 50);
    CHECK(h.Recent(1)[0].size == 399);
    // The file was rewritten when it passed 2 * limit + 100 lines.
    const std::size_t lines = tidytest::CountOccurrences(ReadAll(path), "\n");
    CHECK(lines < 2 * 50 + 100 + 1);
    History reloaded(path, 50);
    reloaded.Load();
    CHECK(reloaded.Recent(1000).size() == 50);
    CHECK(reloaded.Recent(1)[0].size == 399);
}

TIDY_TEST(History_UndoableSinceAndToday) {
    History h(L"", 100);
    const std::uint64_t a = h.AddMove(L"a", L"b", L"r", 1);
    const std::uint64_t b = h.AddMove(L"c", L"d", L"r", 1);
    h.MarkUndone(a, L"a");
    const auto ids = h.UndoableSince(0);
    REQUIRE(ids.size() == 1);
    CHECK(ids[0] == b);
    CHECK(h.MovesSince(0) == 2);
    h.AddCleanup(L"C:\\Temp\\x.tmp", L"Old temporary files", 5, false);
    CHECK(h.MovesSince(0) == 2); // cleanup is not a move
    CHECK(h.Recent(1)[0].kind == HistoryKind::Recycle);
    CHECK(h.Recent(1)[0].state == UndoState::NotUndoable);
}

TIDY_TEST(History_ClearEmptiesTheFile) {
    TempDir temp;
    const std::wstring path = temp.File(L"history.jsonl");
    History h(path, 100);
    h.AddMove(L"a", L"b", L"r", 1);
    h.Sync();
    CHECK(h.Clear() == ERROR_SUCCESS);
    CHECK(h.Recent(10).empty());
    CHECK(ReadAll(path).empty());
}
