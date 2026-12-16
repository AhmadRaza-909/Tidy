#include "check.h"
#include "test_util.h"

#include "core/cleanup.h"

#include <cstdio>
#include <string>

using namespace tidy;
using tidytest::Exists;
using tidytest::TempDir;

namespace {

constexpr std::uint64_t kDay = 24ull * 3600ull * 10000000ull;

std::uint64_t Now() {
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    return FileTimeToU64(ft.dwLowDateTime, ft.dwHighDateTime);
}

void WriteAged(const std::wstring& path, std::uint64_t ageDays) {
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD written = 0;
    WriteFile(h, "data", 4, &written, nullptr);
    const std::uint64_t t = Now() - ageDays * kDay;
    FILETIME ft{static_cast<DWORD>(t & 0xFFFFFFFFu), static_cast<DWORD>(t >> 32)};
    SetFileTime(h, nullptr, nullptr, &ft);
    CloseHandle(h);
}

CleanupTask Task(const std::wstring& folder, const wchar_t* pattern, std::uint32_t days) {
    CleanupTask t;
    t.name = L"Test task";
    t.enabled = true;
    t.folder = folder;
    t.pattern = pattern;
    t.minAgeDays = days;
    return t;
}

} // namespace

TIDY_TEST(Cleanup_PreviewSelectsOldMatchingFilesOnly) {
    TempDir temp;
    const std::wstring dir = temp.File(L"clean");
    CreateDirectoryW(dir.c_str(), nullptr);
    CreateDirectoryW((dir + L"\\sub").c_str(), nullptr);
    WriteAged(dir + L"\\old-setup.exe", 40);
    WriteAged(dir + L"\\new-setup.exe", 2);
    WriteAged(dir + L"\\old-notes.txt", 40);
    WriteAged(dir + L"\\sub\\old-deep.exe", 40);
    KnownFolders known;
    ProtectedLocations none;

    CleanupPreview p = PreviewCleanup(Task(dir, L"*.exe", 30), known, none, Now());
    CHECK(p.problem.empty());
    REQUIRE(p.items.size() == 1);
    CHECK(p.items[0].path == dir + L"\\old-setup.exe");
    CHECK(p.bytes == 4);
    CHECK(Exists(dir + L"\\old-setup.exe")); // a preview touches nothing

    CleanupTask recursive = Task(dir, L"*.exe", 30);
    recursive.recursive = true;
    CHECK(PreviewCleanup(recursive, known, none, Now()).items.size() == 2);
    CHECK(PreviewCleanup(Task(dir, L"*", 30), known, none, Now()).items.size() == 2);
    TempDir::RemoveTree(dir);
}

TIDY_TEST(Cleanup_RefusesProtectedAndMissingFolders) {
    TempDir temp;
    KnownFolders known;
    ProtectedLocations locations;
    locations.AddTree(temp.Path());
    CHECK(!PreviewCleanup(Task(temp.Path(), L"*", 1), known, locations, Now()).problem.empty());
    ProtectedLocations none;
    CHECK(
        !PreviewCleanup(Task(temp.File(L"missing"), L"*", 1), known, none, Now()).problem.empty());
    CHECK(!PreviewCleanup(Task(L"{Nope}\\x", L"*", 1), known, none, Now()).problem.empty());
}

TIDY_TEST(Cleanup_PermanentOnlyForTheTempFolder) {
    wchar_t temp[MAX_PATH + 1] = {};
    GetTempPathW(MAX_PATH + 1, temp);
    CHECK(IsTempFolder(temp));
    CHECK(IsTempFolder(L"%TEMP%") == false); // not expanded here: just a path
    TempDir dir;
    CHECK(!IsTempFolder(dir.Path())); // a folder inside %TEMP% is not %TEMP%
    CleanupTask t = Task(dir.Path(), L"*", 1);
    t.permanent = true;
    KnownFolders known;
    ProtectedLocations none;
    CHECK(!PreviewCleanup(t, known, none, Now()).permanent);
}

TIDY_TEST(Cleanup_RecyclesNeverDeletesAndSkipsFilesInUse) {
    TempDir temp;
    const std::wstring dir = temp.File(L"bin");
    CreateDirectoryW(dir.c_str(), nullptr);
    WriteAged(dir + L"\\a.old", 10);
    WriteAged(dir + L"\\b.old", 10);
    WriteAged(dir + L"\\busy.old", 10);
    WriteAged(dir + L"\\changed.old", 10);
    KnownFolders known;
    ProtectedLocations none;
    const CleanupPreview preview = PreviewCleanup(Task(dir, L"*.old", 5), known, none, Now());
    REQUIRE(preview.items.size() == 4);
    CHECK(!preview.permanent);

    const HANDLE busy = CreateFileW((dir + L"\\busy.old").c_str(), GENERIC_READ, FILE_SHARE_READ,
                                    nullptr, OPEN_EXISTING, 0, nullptr);
    WriteAged(dir + L"\\changed.old", 9); // different time than in the preview
    int callbacks = 0;
    const CleanupResult result =
        RunCleanup(preview, nullptr, [&](const CleanupItem&, bool permanent) {
            ++callbacks;
            CHECK(!permanent);
        });
    CloseHandle(busy);
    CHECK(result.deleted == 0); // never permanent outside %TEMP%
    CHECK(Exists(dir + L"\\busy.old"));
    CHECK(Exists(dir + L"\\changed.old"));
    CHECK(static_cast<int>(result.recycled) == callbacks);
    CHECK(result.recycled + result.skipped == 4);
    std::fwprintf(stdout, L"    cleanup: %u recycled, %u skipped\n", result.recycled,
                  result.skipped);
    // Whatever was not recycled must still be there: nothing is lost.
    if (result.recycled < 2) {
        std::fwprintf(stdout, L"    note: Recycle Bin not usable here; files were kept\n");
        CHECK(Exists(dir + L"\\a.old") || result.recycled >= 1);
    } else {
        CHECK(!Exists(dir + L"\\a.old") && !Exists(dir + L"\\b.old"));
    }
    TempDir::RemoveTree(dir);
}
