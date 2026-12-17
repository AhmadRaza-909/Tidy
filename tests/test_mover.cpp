#include "check.h"
#include "test_util.h"

#include "core/destination.h"
#include "core/mover.h"
#include "core/path.h"

#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>

using namespace tidy;
using tidytest::Exists;
using tidytest::ReadAll;
using tidytest::TempDir;

namespace {

void Write(const std::wstring& path, const std::string& data) {
    const std::wstring extended = ToExtendedPath(path);
    const HANDLE h = CreateFileW(extended.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD written = 0;
    WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &written, nullptr);
    CloseHandle(h);
}

std::string ReadExtended(const std::wstring& path) {
    return ReadAll(ToExtendedPath(path));
}

bool ExistsExtended(const std::wstring& path) {
    return GetFileAttributesW(ToExtendedPath(path).c_str()) != INVALID_FILE_ATTRIBUTES;
}

MoveRequest Request(const std::wstring& source, const std::wstring& dir, std::uint64_t size,
                    DuplicateHandling dup = DuplicateHandling::Keep) {
    MoveRequest r;
    r.source = source;
    r.destinationDir = dir;
    r.name.assign(FileNameOf(source));
    r.expectedSize = size;
    r.duplicates = dup;
    return r;
}

// A fixed drive other than the one holding %TEMP%, if the machine has one
// (GitHub's Windows runners have C: and D:).
std::wstring OtherFixedDrive(const std::wstring& tempPath) {
    wchar_t drives[256] = {};
    const DWORD length = GetLogicalDriveStringsW(255, drives);
    for (const wchar_t* d = drives; d < drives + length && *d; d += wcslen(d) + 1) {
        if (GetDriveTypeW(d) == DRIVE_FIXED && !SameVolume(d, tempPath)) {
            std::wstring dir = std::wstring(d) + L"tidy-xvol-test";
            CreateDirectoryW(dir.c_str(), nullptr);
            if (GetFileAttributesW(dir.c_str()) != INVALID_FILE_ATTRIBUTES) {
                return dir;
            }
        }
    }
    return {};
}

} // namespace

TIDY_TEST(Mover_ConflictNames) {
    CHECK(ConflictName(L"report.pdf", 1, ConflictStyle::Numbered) == L"report (1).pdf");
    CHECK(ConflictName(L"report.pdf", 12, ConflictStyle::Numbered) == L"report (12).pdf");
    CHECK(ConflictName(L"report.final.pdf", 2, ConflictStyle::Numbered) == L"report.final (2).pdf");
    CHECK(ConflictName(L"README", 1, ConflictStyle::Numbered) == L"README (1)");
    CHECK(ConflictName(L".bashrc", 1, ConflictStyle::Numbered) == L".bashrc (1)");
    CHECK(ConflictName(L"a.pdf", 1, ConflictStyle::Restored) == L"a (restored).pdf");
    CHECK(ConflictName(L"a.pdf", 2, ConflictStyle::Restored) == L"a (restored 2).pdf");
    CHECK(ConflictName(L"a.pdf", 1, ConflictStyle::Duplicate) == L"a (duplicate).pdf");
}

TIDY_TEST(Mover_CreatesNestedDestinations) {
    TempDir temp;
    const std::wstring deep = temp.File(L"a\\b\\c\\d");
    CHECK(CreateDirectoryTree(deep) == ERROR_SUCCESS);
    CHECK(Exists(deep));
    CHECK(CreateDirectoryTree(deep) == ERROR_SUCCESS);
    Write(temp.File(L"file"), "x");
    CHECK(CreateDirectoryTree(temp.File(L"file")) == ERROR_DIRECTORY);
    CHECK(CreateDirectoryTree(temp.File(L"file\\sub")) != ERROR_SUCCESS);
    for (const wchar_t* d : {L"a\\b\\c\\d", L"a\\b\\c", L"a\\b"}) {
        RemoveDirectoryW(temp.File(d).c_str());
    }
}

TIDY_TEST(Mover_SameVolumeMoveIsARename) {
    TempDir temp;
    const std::wstring source = temp.File(L"doc.pdf");
    Write(source, "content");
    const MoveResult r = MoveFileSafely(Request(source, temp.File(L"Sorted"), 7));
    CHECK(r.outcome == MoveOutcome::Moved);
    CHECK(!r.crossVolume);
    CHECK(r.finalPath == temp.File(L"Sorted\\doc.pdf"));
    CHECK(!Exists(source));
    CHECK(ReadAll(r.finalPath) == "content");
    DeleteFileW(r.finalPath.c_str());
    RemoveDirectoryW(temp.File(L"Sorted").c_str());
}

TIDY_TEST(Mover_NeverOverwritesExistingFiles) {
    TempDir temp;
    const std::wstring out = temp.File(L"out");
    CreateDirectoryW(out.c_str(), nullptr);
    Write(out + L"\\a.pdf", "original");
    Write(out + L"\\a (1).pdf", "first copy");
    const std::wstring source = temp.File(L"a.pdf");
    Write(source, "newcomer");
    const MoveResult r = MoveFileSafely(Request(source, out, 8));
    REQUIRE(r.outcome == MoveOutcome::Moved);
    CHECK(r.finalPath == out + L"\\a (2).pdf");
    CHECK(ReadAll(out + L"\\a.pdf") == "original");
    CHECK(ReadAll(out + L"\\a (1).pdf") == "first copy");
    CHECK(ReadAll(r.finalPath) == "newcomer");
    for (const wchar_t* n : {L"\\a.pdf", L"\\a (1).pdf", L"\\a (2).pdf"}) {
        DeleteFileW((out + n).c_str());
    }
    RemoveDirectoryW(out.c_str());
}

TIDY_TEST(Mover_DuplicateHandling) {
    TempDir temp;
    const std::wstring out = temp.File(L"out");
    CreateDirectoryW(out.c_str(), nullptr);
    Write(out + L"\\same.bin", "identical");
    CHECK(FilesIdentical(out + L"\\same.bin", out + L"\\same.bin"));

    const std::wstring skipSource = temp.File(L"same.bin");
    Write(skipSource, "identical");
    MoveResult r = MoveFileSafely(Request(skipSource, out, 9, DuplicateHandling::Skip));
    CHECK(r.outcome == MoveOutcome::SkippedDuplicate);
    CHECK(Exists(skipSource)); // left where it was

    r = MoveFileSafely(Request(skipSource, out, 9, DuplicateHandling::Rename));
    CHECK(r.outcome == MoveOutcome::Moved);
    CHECK(r.finalPath == out + L"\\same (duplicate).bin");

    Write(skipSource, "different");
    r = MoveFileSafely(Request(skipSource, out, 9, DuplicateHandling::Skip));
    CHECK(r.outcome == MoveOutcome::Moved);
    CHECK(r.finalPath == out + L"\\same (1).bin"); // same size, other content: a conflict

    for (const wchar_t* n : {L"\\same.bin", L"\\same (duplicate).bin", L"\\same (1).bin"}) {
        DeleteFileW((out + n).c_str());
    }
    RemoveDirectoryW(out.c_str());
}

TIDY_TEST(Mover_LongUnicodeAndAwkwardNames) {
    TempDir temp;
    std::wstring longDir = temp.Path();
    while (longDir.size() < 320) {
        longDir += L"\\a-rather-long-folder-name-to-pass-MAX_PATH";
    }
    // Names Win32 normally rejects or rewrites: trailing dot, reserved device
    // name, and non-BMP characters. Created and moved via \\?\ paths.
    for (const std::wstring name : {std::wstring(L"r\u00e9sum\u00e9 \U0001F4C4.pdf"),
                                    std::wstring(L"trailing dot."), std::wstring(L"CON.txt")}) {
        const std::wstring source = temp.File(name);
        Write(source, "x");
        REQUIRE(ExistsExtended(source));
        const MoveResult r = MoveFileSafely(Request(source, longDir, 1));
        CHECK(r.outcome == MoveOutcome::Moved);
        CHECK(r.finalPath.size() > MAX_PATH);
        CHECK(ExistsExtended(r.finalPath));
        CHECK(!ExistsExtended(source));
        CHECK(ReadExtended(r.finalPath) == "x");
        DeleteFileW(ToExtendedPath(r.finalPath).c_str());
    }
    std::wstring dir = longDir;
    while (dir.size() > temp.Path().size()) {
        RemoveDirectoryW(ToExtendedPath(dir).c_str());
        dir = std::wstring(ParentOf(dir));
    }
}

TIDY_TEST(Mover_CrossVolumeCopiesThenDeletes) {
    TempDir temp;
    const std::wstring other = OtherFixedDrive(temp.Path());
    if (other.empty()) {
        std::fwprintf(stdout, L"    skipped: no second fixed drive\n");
        return;
    }
    const std::wstring source = temp.File(L"big.bin");
    std::string data(3 * 1024 * 1024, 'z');
    data[12345] = 'q';
    Write(source, data);
    const MoveResult r = MoveFileSafely(Request(source, other, data.size()));
    CHECK(r.outcome == MoveOutcome::Moved);
    CHECK(r.crossVolume);
    CHECK(!r.verifyFailed);
    CHECK(!Exists(source));
    CHECK(ReadAll(r.finalPath) == data);
    std::fwprintf(stdout, L"    cross-volume 3 MB: %.1f ms to %ls\n",
                  static_cast<double>(r.elapsedUs) / 1000.0, other.c_str());
    DeleteFileW(r.finalPath.c_str());

    // Cancellation (shutdown) keeps the source and leaves no partial copy.
    Write(source, data);
    volatile long cancel = 1;
    MoveRequest cancelled = Request(source, other, data.size());
    cancelled.cancel = &cancel;
    const MoveResult c = MoveFileSafely(cancelled);
    CHECK(c.outcome == MoveOutcome::Failed);
    CHECK(Exists(source));
    CHECK(!Exists(other + L"\\big.bin"));

    // A wrong expected size is caught before the source is deleted (FR-M4).
    const MoveResult wrong = MoveFileSafely(Request(source, other, data.size() + 1));
    CHECK(wrong.outcome == MoveOutcome::Failed);
    CHECK(Exists(source));
    CHECK(!Exists(other + L"\\big.bin"));
    RemoveDirectoryW(other.c_str());
}

TIDY_TEST(Mover_FailureLeavesTheFileInPlace) {
    TempDir temp;
    const std::wstring source = temp.File(L"stay.txt");
    Write(source, "x");
    Write(temp.File(L"blocker"), "a file where a folder should be");
    const MoveResult r = MoveFileSafely(Request(source, temp.File(L"blocker\\sub"), 1));
    CHECK(r.outcome == MoveOutcome::Failed);
    CHECK(r.destinationProblem);
    CHECK(Exists(source));
}
