#include "check.h"

#include "core/filters.h"

using namespace tidy;

TIDY_TEST(Glob_StarsAndQuestionMarks) {
    CHECK(GlobMatch(L"Screenshot*", L"Screenshot 2026-12-16 101500.png"));
    CHECK(GlobMatch(L"screenshot*", L"SCREENSHOT.PNG")); // case-insensitive
    CHECK(!GlobMatch(L"Screenshot*", L"My Screenshot.png"));
    CHECK(GlobMatch(L"*.pdf", L"a.pdf"));
    CHECK(GlobMatch(L"*.pdf", L".pdf"));
    CHECK(!GlobMatch(L"*.pdf", L"a.pdf.part"));
    CHECK(GlobMatch(L"a?c", L"abc"));
    CHECK(!GlobMatch(L"a?c", L"ac"));
    CHECK(GlobMatch(L"*a*b*c*", L"xxaxxbxxcxx"));
    CHECK(!GlobMatch(L"*a*b*c*", L"xxcxxbxxaxx"));
    CHECK(GlobMatch(L"*", L""));
    CHECK(GlobMatch(L"", L""));
    CHECK(!GlobMatch(L"", L"a"));
    CHECK(GlobMatch(L"caf\u00c9*", L"caf\u00e9 menu.txt")); // non-ASCII case folding
}

TIDY_TEST(Filters_TemporaryNamesFromSpec) {
    CHECK(IsTemporaryName(L"setup.exe.crdownload"));
    CHECK(IsTemporaryName(L"Unconfirmed 123456.crdownload"));
    CHECK(IsTemporaryName(L"movie.mkv.part"));
    CHECK(IsTemporaryName(L"x.PARTIAL"));
    CHECK(IsTemporaryName(L"x.download"));
    CHECK(IsTemporaryName(L"x.tmp"));
    CHECK(IsTemporaryName(L"~$report.docx"));
    CHECK(IsTemporaryName(L".~lock.sheet.ods#"));
    CHECK(IsTemporaryName(L"desktop.ini"));
    CHECK(IsTemporaryName(L"Thumbs.db"));
    CHECK(!IsTemporaryName(L"report.pdf"));
    CHECK(!IsTemporaryName(L"particle.png"));
    CHECK(!IsTemporaryName(L"my.tmpl"));
}

TIDY_TEST(Filters_Shortcuts) {
    CHECK(IsShortcutName(L"Game.lnk"));
    CHECK(IsShortcutName(L"Site.URL"));
    CHECK(!IsShortcutName(L"link.pdf"));
}

TIDY_TEST(Filters_ExclusionsByFolderAndPattern) {
    Exclusions exclusions;
    exclusions.Set({L"C:\\Downloads\\Keep", L"*.iso", L"", L"relative-is-ignored"});
    CHECK(exclusions.Excludes(L"C:\\Downloads\\Keep\\a.pdf", L"a.pdf"));
    CHECK(exclusions.Excludes(L"C:\\Downloads\\big.ISO", L"big.ISO"));
    CHECK(!exclusions.Excludes(L"C:\\Downloads\\Keeper\\a.pdf", L"a.pdf"));
    CHECK(!exclusions.Excludes(L"C:\\Downloads\\a.pdf", L"a.pdf"));
}
