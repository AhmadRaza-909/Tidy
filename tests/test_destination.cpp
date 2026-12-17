#include "check.h"
#include "test_util.h"

#include "core/destination.h"
#include "core/known_folders.h"

#include <string>

using namespace tidy;

namespace {

KnownFolders OneDriveFolders() {
    // What SHGetKnownFolderPath returns after OneDrive "Known Folder Move".
    KnownFolders f;
    f.downloads = L"C:\\Users\\ana\\Downloads";
    f.desktop = L"C:\\Users\\ana\\OneDrive\\Desktop";
    f.documents = L"C:\\Users\\ana\\OneDrive\\Documents";
    f.pictures = L"C:\\Users\\ana\\OneDrive\\Pictures";
    f.videos = L"D:\\Media\\Videos";
    f.music = L"D:\\Media\\Music";
    return f;
}

std::wstring Expand(std::wstring_view pattern, std::wstring_view ext = L"pdf",
                    std::wstring_view domain = L"", std::wstring* error = nullptr) {
    const KnownFolders folders = OneDriveFolders();
    TemplateValues v;
    v.folders = &folders;
    v.year = 2026;
    v.month = 3;
    v.day = 7;
    v.extension = ext;
    v.domain = domain;
    std::wstring out;
    if (!ExpandDestination(pattern, v, out, error)) {
        return L"<fail>";
    }
    return out;
}

} // namespace

TIDY_TEST(Destination_KnownFolderTokensFollowRedirection) {
    CHECK(Expand(L"{Pictures}\\Screenshots\\{yyyy}-{MM}") ==
          L"C:\\Users\\ana\\OneDrive\\Pictures\\Screenshots\\2026-03");
    CHECK(Expand(L"{documents}\\Downloaded Documents") ==
          L"C:\\Users\\ana\\OneDrive\\Documents\\Downloaded Documents");
    CHECK(Expand(L"{Videos}\\{yyyy}\\{MM}\\{dd}") == L"D:\\Media\\Videos\\2026\\03\\07");
    CHECK(Expand(L"{Downloads}\\By type\\{ext}", L"zip") ==
          L"C:\\Users\\ana\\Downloads\\By type\\zip");
}

TIDY_TEST(Destination_ValuesAreSanitized) {
    CHECK(Expand(L"C:\\Sorted\\{ext}", L"") == L"C:\\Sorted\\no extension");
    CHECK(Expand(L"C:\\Sites\\{domain}", L"pdf", L"") == L"C:\\Sites\\unknown source");
    CHECK(Expand(L"C:\\Sites\\{domain}", L"pdf", L"evil\\..\\x:y") == L"C:\\Sites\\evil_.._x_y");
    CHECK(Expand(L"C:\\Sites\\{domain}", L"pdf", L"..") == L"C:\\Sites\\unknown source");
}

TIDY_TEST(Destination_EnvironmentVariables) {
    wchar_t profile[1024] = {};
    REQUIRE(GetEnvironmentVariableW(L"USERPROFILE", profile, 1024) > 0);
    const std::wstring expected = NormalizeFolderPath(std::wstring(profile) + L"\\Pictures\\Shots");
    CHECK(EqualsIgnoreCase(Expand(L"%USERPROFILE%\\Pictures\\Shots"), expected));
}

TIDY_TEST(Destination_ErrorsAreReported) {
    std::wstring error;
    CHECK(Expand(L"{Nope}\\x", L"pdf", L"", &error) == L"<fail>");
    CHECK(error.find(L"{Nope}") != std::wstring::npos);
    CHECK(Expand(L"{Pictures\\x", L"pdf", L"", &error) == L"<fail>");
    CHECK(Expand(L"%TIDY_SURELY_UNDEFINED_VAR%\\x", L"pdf", L"", &error) == L"<fail>");
    CHECK(Expand(L"relative\\folder", L"pdf", L"", &error) == L"<fail>");
    CHECK(!error.empty());
}

TIDY_TEST(Destination_DateFromFileTime) {
    SYSTEMTIME local{};
    local.wYear = 2025;
    local.wMonth = 11;
    local.wDay = 30;
    local.wHour = 12;
    SYSTEMTIME utc{};
    REQUIRE(TzSpecificLocalTimeToSystemTime(nullptr, &local, &utc));
    FILETIME ft{};
    REQUIRE(SystemTimeToFileTime(&utc, &ft));
    TemplateValues v;
    SetDateFromFileTime(v, FileTimeToU64(ft.dwLowDateTime, ft.dwHighDateTime));
    CHECK(v.year == 2025 && v.month == 11 && v.day == 30);
}

TIDY_TEST(Destination_ChecksProtectedWatchedAndVolume) {
    tidytest::TempDir temp;
    ProtectedLocations locations;
    locations.AddTree(temp.File(L"Windows"));
    locations.AddExact(temp.File(L"ProgramData"));
    const std::vector<std::wstring> watched = {NormalizeFolderPath(temp.File(L"Downloads"))};

    CHECK(CheckDestination(temp.File(L"Windows\\System32\\x"), watched, locations).blocked);
    CHECK(CheckDestination(temp.File(L"ProgramData"), watched, locations).blocked);
    CHECK(!CheckDestination(temp.File(L"ProgramData\\Mine"), watched, locations).blocked);

    const DestinationCheck inside =
        CheckDestination(temp.File(L"Downloads\\Archives"), watched, locations);
    CHECK(inside.insideWatched && !inside.blocked && !inside.otherDrive);
    CHECK(!inside.messages.empty());

    const DestinationCheck plain = CheckDestination(temp.File(L"Sorted"), watched, locations);
    CHECK(!plain.blocked && !plain.insideWatched && !plain.otherDrive && plain.messages.empty());

    CHECK(SameVolume(temp.Path(), temp.File(L"not\\created\\yet")));
}

TIDY_TEST(Destination_SystemProtectedLocations) {
    const ProtectedLocations system = ProtectedLocations::FromSystem();
    wchar_t windows[MAX_PATH] = {};
    REQUIRE(GetWindowsDirectoryW(windows, MAX_PATH) > 0);
    CHECK(system.IsProtected(windows));
    CHECK(system.IsProtected(std::wstring(windows) + L"\\System32"));
    wchar_t programFiles[MAX_PATH] = {};
    REQUIRE(GetEnvironmentVariableW(L"ProgramFiles", programFiles, MAX_PATH) > 0);
    CHECK(system.IsProtected(std::wstring(programFiles) + L"\\App"));
    wchar_t programData[MAX_PATH] = {};
    REQUIRE(GetEnvironmentVariableW(L"ProgramData", programData, MAX_PATH) > 0);
    CHECK(system.IsProtected(programData));
    CHECK(!system.IsProtected(std::wstring(programData) + L"\\MyApp"));
    const KnownFolders known = KnownFolders::FromSystem();
    CHECK(!known.downloads.empty() && !known.documents.empty());
    CHECK(!system.IsProtected(known.documents));
}
