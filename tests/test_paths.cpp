#include "check.h"
#include "test_util.h"

#include "core/paths.h"
#include "core/text.h"

#include <string>

using tidytest::TempDir;

TIDY_TEST(JoinPath_InsertsExactlyOneSeparator) {
    CHECK(tidy::JoinPath(L"C:\\a", L"b") == L"C:\\a\\b");
    CHECK(tidy::JoinPath(L"C:\\a\\", L"b") == L"C:\\a\\b");
    CHECK(tidy::JoinPath(L"C:/a/", L"b") == L"C:/a/b");
    CHECK(tidy::JoinPath(L"", L"b") == L"b");
}

TIDY_TEST(ExecutableDirectory_ContainsTheTestBinary) {
    const std::wstring dir = tidy::ExecutableDirectory();
    REQUIRE(!dir.empty());
    CHECK(dir.back() != L'\\');
    const DWORD attributes = GetFileAttributesW(dir.c_str());
    CHECK(attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
    CHECK(tidytest::Exists(tidy::JoinPath(dir, L"tidy_tests.exe")));
}

TIDY_TEST(DataDirectory_PortableIsTheExecutableFolder) {
    CHECK(tidy::DataDirectory(true) == tidy::ExecutableDirectory());
}

TIDY_TEST(DataDirectory_DefaultIsTidyUnderRoamingAppData) {
    const std::wstring dir = tidy::DataDirectory(false);
    REQUIRE(dir.size() > 5);
    CHECK(dir.compare(dir.size() - 5, 5, L"\\Tidy") == 0);

    // %APPDATA% is set by Windows from the same known folder.
    wchar_t appData[32768] = {};
    const DWORD length = GetEnvironmentVariableW(L"APPDATA", appData, 32768);
    REQUIRE(length > 0 && length < 32768);
    CHECK(tidy::EqualsIgnoreCase(std::wstring_view(dir).substr(0, dir.size() - 5),
                                 std::wstring_view(appData, length)));
}

TIDY_TEST(EnsureDirectory_CreatesOnceThenSucceedsAgain) {
    TempDir temp;
    const std::wstring dir = temp.File(L"data");
    CHECK(tidy::EnsureDirectory(dir) == ERROR_SUCCESS);
    CHECK(tidytest::Exists(dir));
    CHECK(tidy::EnsureDirectory(dir) == ERROR_SUCCESS); // already exists
}

TIDY_TEST(EnsureDirectory_RejectsExistingFile) {
    TempDir temp;
    const std::wstring path = temp.File(L"not-a-folder");
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(file != INVALID_HANDLE_VALUE);
    CloseHandle(file);
    CHECK(tidy::EnsureDirectory(path) == ERROR_FILE_EXISTS);
}

TIDY_TEST(EnsureDirectory_FailsWhenParentIsMissing) {
    TempDir temp;
    const std::wstring dir = temp.File(L"missing\\child");
    CHECK(tidy::EnsureDirectory(dir) == ERROR_PATH_NOT_FOUND);
}
