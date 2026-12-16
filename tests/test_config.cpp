#include "check.h"
#include "test_util.h"

#include "core/config.h"
#include "core/defaults.h"

#include <string>

using namespace tidy;
using tidytest::Exists;
using tidytest::ReadAll;
using tidytest::TempDir;

namespace {

KnownFolders Folders() {
    KnownFolders f;
    f.downloads = L"C:\\Users\\ana\\Downloads";
    f.desktop = L"C:\\Users\\ana\\OneDrive\\Desktop";
    f.documents = L"C:\\Users\\ana\\OneDrive\\Documents";
    f.pictures = L"C:\\Users\\ana\\OneDrive\\Pictures";
    f.videos = L"C:\\Users\\ana\\Videos";
    f.music = L"C:\\Users\\ana\\Music";
    return f;
}

void WriteText(const std::wstring& path, const std::string& text) {
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD written = 0;
    WriteFile(h, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    CloseHandle(h);
}

std::size_t CountFiles(const std::wstring& dir, const std::wstring& pattern) {
    WIN32_FIND_DATAW d{};
    const HANDLE f = FindFirstFileW((dir + L"\\" + pattern).c_str(), &d);
    if (f == INVALID_HANDLE_VALUE) {
        return 0;
    }
    std::size_t n = 0;
    do {
        ++n;
    } while (FindNextFileW(f, &d));
    FindClose(f);
    return n;
}

} // namespace

TIDY_TEST(Config_MissingFileGivesFirstRunDefaults) {
    TempDir temp;
    const ConfigLoad load = LoadConfig(temp.File(L"config.json"), Folders());
    CHECK(!load.existed);
    CHECK(!load.settings.setupComplete);
    REQUIRE(load.settings.folders.size() == 2);
    CHECK(load.settings.folders[0].path == L"C:\\Users\\ana\\Downloads");
    CHECK(load.settings.folders[0].enabled);
    CHECK(load.settings.folders[1].path == L"C:\\Users\\ana\\OneDrive\\Desktop"); // redirected
    CHECK(!load.settings.folders[1].enabled); // Desktop off by default
    CHECK(load.settings.rules.size() == 9);
    CHECK(load.settings.quietPeriodMs == 1500);
    CHECK(load.settings.notifications == Notifications::Off);
    CHECK(load.settings.cleanup.size() == 2 && !load.settings.cleanup[0].enabled);
}

TIDY_TEST(Config_SaveLoadRoundTripKeepsEverything) {
    TempDir temp;
    const std::wstring path = temp.File(L"config.json");
    Settings s = DefaultSettings(Folders());
    s.setupComplete = true;
    s.quietPeriodMs = 2500;
    s.duplicates = DuplicateHandling::Skip;
    s.notifications = Notifications::Summary;
    s.exclusions = {L"*.iso", L"C:\\Users\\ana\\Downloads\\Keep"};
    s.rules[0].olderThanDays = 3;
    s.rules[0].sourceDomains = {L"github.com"};
    s.rules[1].enabled = false;
    s.dismissedSuggestions = {L"parquet"};
    REQUIRE(SaveConfig(path, s) == ERROR_SUCCESS);
    CHECK(!Exists(path + L".tmp"));

    const ConfigLoad load = LoadConfig(path, Folders());
    CHECK(load.existed && load.warnings.empty());
    const Settings& r = load.settings;
    CHECK(r.setupComplete);
    CHECK(r.quietPeriodMs == 2500);
    CHECK(r.duplicates == DuplicateHandling::Skip);
    CHECK(r.notifications == Notifications::Summary);
    CHECK(r.exclusions == s.exclusions);
    CHECK(r.rules.size() == s.rules.size());
    CHECK(r.rules[0].olderThanDays == 3);
    CHECK(r.rules[0].sourceDomains == s.rules[0].sourceDomains);
    CHECK(r.rules[0].namePatterns == s.rules[0].namePatterns);
    CHECK(!r.rules[1].enabled);
    CHECK(r.dismissedSuggestions == s.dismissedSuggestions);
    CHECK(r.folders.size() == 2 && !r.folders[1].enabled);
}

TIDY_TEST(Config_UnknownKeysArePreserved) {
    TempDir temp;
    const std::wstring path = temp.File(L"config.json");
    WriteText(path, R"({"version":1,"setupComplete":true,"futureFeature":{"x":[1,2]},
        "folders":[{"path":"C:\\Data","enabled":true,"color":"blue"}],
        "rules":[{"name":"Pdf","extensions":["pdf"],"destination":"C:\\Out","priority":7}]})");
    ConfigLoad load = LoadConfig(path, Folders());
    CHECK(load.warnings.empty());
    REQUIRE(load.settings.rules.size() == 1);
    REQUIRE(SaveConfig(path, load.settings) == ERROR_SUCCESS);
    const std::string saved = ReadAll(path);
    CHECK(tidytest::Contains(saved, "\"futureFeature\""));
    CHECK(tidytest::Contains(saved, "\"color\": \"blue\""));
    CHECK(tidytest::Contains(saved, "\"priority\": 7"));
}

TIDY_TEST(Config_InvalidValuesFallBackWithWarnings) {
    TempDir temp;
    const std::wstring path = temp.File(L"config.json");
    WriteText(path, R"({"version":1,"quietPeriodMs":-5,"skipShortcuts":"yes","duplicates":"burn",
        "folders":[{"path":"relative\\x"},{"path":"C:\\Ok"}],"rules":"not a list",
        "historyLimit":10})");
    const ConfigLoad load = LoadConfig(path, Folders());
    CHECK(load.warnings.size() >= 5);
    CHECK(load.settings.quietPeriodMs == 1500);
    CHECK(load.settings.skipShortcuts);
    CHECK(load.settings.duplicates == DuplicateHandling::Keep);
    CHECK(load.settings.historyLimit == 1000);
    REQUIRE(load.settings.folders.size() == 1);
    CHECK(load.settings.folders[0].path == L"C:\\Ok");
    CHECK(load.settings.rules.size() == 9); // invalid list: default rules kept
}

TIDY_TEST(Config_CorruptFileIsSetAsideNeverDeleted) {
    TempDir temp;
    const std::wstring path = temp.File(L"config.json");
    WriteText(path, "{ \"version\": 1, \"rules\": [ {\"name\": "); // torn write
    const ConfigLoad load = LoadConfig(path, Folders());
    CHECK(load.existed && load.recovered);
    CHECK(!load.setAsidePath.empty());
    CHECK(Exists(load.setAsidePath));
    CHECK(!Exists(path)); // moved aside, defaults returned
    CHECK(ReadAll(load.setAsidePath) == "{ \"version\": 1, \"rules\": [ {\"name\": ");
    CHECK(load.settings.rules.size() == 9);
    REQUIRE(!load.warnings.empty());
    CHECK(load.warnings[0].find(L"could not be read") != std::wstring::npos);
    CHECK(CountFiles(temp.Path(), L"config.json.corrupt-*") == 1);
}

TIDY_TEST(Config_MigratesVersionZero) {
    TempDir temp;
    const std::wstring path = temp.File(L"config.json");
    WriteText(path, R"({"watch":["C:\\Old\\Downloads"],"quietMs":3000})");
    const ConfigLoad load = LoadConfig(path, Folders());
    REQUIRE(load.settings.folders.size() == 1);
    CHECK(load.settings.folders[0].path == L"C:\\Old\\Downloads");
    CHECK(load.settings.quietPeriodMs == 3000);
    CHECK(load.settings.version == Settings::kCurrentVersion);
    CHECK(!load.warnings.empty());
}

TIDY_TEST(Config_AtomicWriteReplacesOldContent) {
    TempDir temp;
    const std::wstring path = temp.File(L"stats.json");
    REQUIRE(WriteFileAtomically(path, "old") == ERROR_SUCCESS);
    REQUIRE(WriteFileAtomically(path, "new content") == ERROR_SUCCESS);
    CHECK(ReadAll(path) == "new content");
    CHECK(!Exists(path + L".tmp"));
}
