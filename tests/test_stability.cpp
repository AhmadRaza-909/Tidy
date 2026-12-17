#include "check.h"
#include "test_util.h"

#include "core/stability.h"

#include <cstring>
#include <string>

using namespace tidy;
using tidytest::TempDir;

namespace {

void Write(const std::wstring& path, const char* data) {
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD written = 0;
    WriteFile(h, data, static_cast<DWORD>(std::strlen(data)), &written, nullptr);
    CloseHandle(h);
}

FileSnapshot SnapshotOf(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA d{};
    FileSnapshot s;
    s.valid = GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &d) != FALSE;
    s.size = FileTimeToU64(d.nFileSizeLow, d.nFileSizeHigh);
    s.lastWrite = FileTimeToU64(d.ftLastWriteTime.dwLowDateTime, d.ftLastWriteTime.dwHighDateTime);
    return s;
}

} // namespace

TIDY_TEST(Stability_ClosedUnchangedFileIsReady) {
    TempDir temp;
    const std::wstring path = temp.File(L"done.pdf");
    Write(path, "complete");
    StableFile info;
    unsigned long error = 0;
    CHECK(CheckReady(path, SnapshotOf(path), info, error) == Readiness::Ready);
    CHECK(info.size == 8);
    CHECK(info.volumeSerial != 0);
}

TIDY_TEST(Stability_ChangedSinceTheEventMeansWait) {
    TempDir temp;
    const std::wstring path = temp.File(L"growing.bin");
    Write(path, "abc");
    FileSnapshot old = SnapshotOf(path);
    old.size -= 1;
    StableFile info;
    unsigned long error = 0;
    CHECK(CheckReady(path, old, info, error) == Readiness::Changed);
    CHECK(info.size == 3);
    FileSnapshot none;
    CHECK(CheckReady(path, none, info, error) == Readiness::Changed);
}

TIDY_TEST(Stability_OpenByAnotherHandleIsInUse) {
    TempDir temp;
    const std::wstring path = temp.File(L"writing.zip");
    Write(path, "partial");
    // A writer that allows others to read, as browsers do while downloading.
    const HANDLE writer = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(writer != INVALID_HANDLE_VALUE);
    StableFile info;
    unsigned long error = 0;
    CHECK(CheckReady(path, SnapshotOf(path), info, error) == Readiness::InUse);
    CHECK(error == ERROR_SHARING_VIOLATION);
    CloseHandle(writer);
    CHECK(CheckReady(path, SnapshotOf(path), info, error) == Readiness::Ready);
}

TIDY_TEST(Stability_PartialDownloadSiblingMeansInUse) {
    // Firefox keeps an empty placeholder under the final name while the data
    // goes into "<name>.part".
    TempDir temp;
    const std::wstring path = temp.File(L"movie.mkv");
    Write(path, "");
    Write(path + L".part", "downloading");
    StableFile info;
    unsigned long error = 0;
    CHECK(CheckReady(path, SnapshotOf(path), info, error) == Readiness::InUse);
    DeleteFileW((path + L".part").c_str());
    CHECK(CheckReady(path, SnapshotOf(path), info, error) == Readiness::Ready);
}

TIDY_TEST(Stability_NonEmptyFileIsNotAPlaceholder) {
    // A completed file whose name also has a stale ".part" next to it (an
    // interrupted earlier download) has data, so it cannot be a placeholder.
    TempDir temp;
    const std::wstring path = temp.File(L"report.pdf");
    Write(path, "complete content");
    Write(path + L".part", "old interrupted download");
    StableFile info;
    unsigned long error = 0;
    CHECK(CheckReady(path, SnapshotOf(path), info, error) == Readiness::Ready);
}

TIDY_TEST(Stability_SkipsDirectoriesHiddenAndSystemFiles) {
    TempDir temp;
    const std::wstring dir = temp.File(L"folder");
    REQUIRE(CreateDirectoryW(dir.c_str(), nullptr));
    const std::wstring hidden = temp.File(L"hidden.txt");
    Write(hidden, "x");
    REQUIRE(SetFileAttributesW(hidden.c_str(), FILE_ATTRIBUTE_HIDDEN));
    StableFile info;
    unsigned long error = 0;
    CHECK(CheckReady(dir, SnapshotOf(dir), info, error) == Readiness::Skip);
    CHECK(CheckReady(hidden, SnapshotOf(hidden), info, error) == Readiness::Skip);
    SetFileAttributesW(hidden.c_str(), FILE_ATTRIBUTE_NORMAL);
    CHECK(CheckReady(temp.File(L"missing.txt"), FileSnapshot{true, 0, 0}, info, error) ==
          Readiness::Gone);
}

TIDY_TEST(Stability_BackoffSchedule) {
    CHECK(InUseBackoffMs(0) == 1500);
    CHECK(InUseBackoffMs(1) == 3000);
    CHECK(InUseBackoffMs(2) == 6000);
    CHECK(InUseBackoffMs(5) == 48000);
    CHECK(InUseBackoffMs(6) == 60000);
    CHECK(InUseBackoffMs(7) == 0); // give up quietly; the next event retries
}
