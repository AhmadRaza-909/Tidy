#include "check.h"
#include "test_util.h"

#include "core/defaults.h"
#include "core/organize.h"

#include <cstring>
#include <string>

using namespace tidy;
using tidytest::TempDir;

namespace {

void Write(const std::wstring& path) {
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD written = 0;
    WriteFile(h, "data", 4, &written, nullptr);
    CloseHandle(h);
}

} // namespace

TIDY_TEST(Organize_PlanCountsPerRuleAndUnmatched) {
    TempDir temp;
    const std::wstring downloads = temp.File(L"Downloads");
    CreateDirectoryW(downloads.c_str(), nullptr);
    for (const wchar_t* name :
         {L"a.pdf", L"b.PDF", L"c.docx", L"pic.png", L"Screenshot 1.png", L"setup.exe",
          L"x.parquet", L"y.parquet", L"partial.zip.crdownload", L"link.lnk", L"desktop.ini"}) {
        Write(downloads + L"\\" + name);
    }
    KnownFolders known;
    known.downloads = downloads;
    known.documents = temp.File(L"Documents");
    known.pictures = temp.File(L"Pictures");
    Settings s = DefaultSettings(known);
    const auto rules = RuleSet::Compile(s.rules);
    ProtectedLocations none;
    const OrganizePlan plan = PlanOrganize(s, *rules, known, none);

    CHECK(plan.moves.size() == 6);
    CHECK(plan.filesScanned == 11);
    REQUIRE(plan.perRule.size() == 4);
    CHECK(plan.perRule[0].first == L"Screenshots" && plan.perRule[0].second == 1);
    CHECK(plan.perRule[1].first == L"Images" && plan.perRule[1].second == 1);
    CHECK(plan.perRule[2].first == L"Documents" && plan.perRule[2].second == 3);
    CHECK(plan.perRule[3].first == L"Installers" && plan.perRule[3].second == 1);
    CHECK(plan.unmatchedByExtension.at(L"parquet") == 2);
    CHECK(plan.bytes == 6 * 4);
    CHECK(DescribePlan(plan) == L"Found 1 Screenshots, 1 Images, 3 Documents and 1 Installers.");

    // A dry run moves nothing.
    CHECK(tidytest::Exists(downloads + L"\\a.pdf"));
    for (const PlannedMove& m : plan.moves) {
        if (m.rule == L"Installers") {
            CHECK(m.destinationDir == downloads + L"\\Installers");
        }
    }
    tidytest::TempDir::RemoveTree(downloads);
}

TIDY_TEST(Organize_DisabledFoldersAndExclusionsAreSkipped) {
    TempDir temp;
    const std::wstring folder = temp.File(L"Desk");
    CreateDirectoryW(folder.c_str(), nullptr);
    Write(folder + L"\\keep.pdf");
    Write(folder + L"\\move.pdf");
    Settings s;
    WatchedFolder f;
    f.path = folder;
    s.folders.push_back(f);
    Rule r;
    r.name = L"Pdf";
    r.extensions = {L"pdf"};
    r.destination = temp.File(L"Out");
    s.rules.push_back(r);
    s.exclusions = {L"keep.*"};
    KnownFolders known;
    ProtectedLocations none;
    auto rules = RuleSet::Compile(s.rules);
    CHECK(PlanOrganize(s, *rules, known, none).moves.size() == 1);
    s.folders[0].enabled = false;
    CHECK(PlanOrganize(s, *rules, known, none).moves.empty());
    CHECK(DescribePlan(OrganizePlan{}) == L"No files to organize were found.");
    tidytest::TempDir::RemoveTree(folder);
}
