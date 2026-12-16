#include "check.h"

#include "core/path.h"

#include <string>

using namespace tidy;

TIDY_TEST(Path_ToExtendedPathAddsTheRightPrefix) {
    CHECK(ToExtendedPath(L"C:\\a\\b.txt") == L"\\\\?\\C:\\a\\b.txt");
    CHECK(ToExtendedPath(L"\\\\server\\share\\x") == L"\\\\?\\UNC\\server\\share\\x");
    CHECK(ToExtendedPath(L"\\\\?\\C:\\a") == L"\\\\?\\C:\\a"); // already extended
    CHECK(ToExtendedPath(L"relative\\x") == L"relative\\x");
}

TIDY_TEST(Path_FromExtendedPathRoundTrips) {
    CHECK(FromExtendedPath(L"\\\\?\\C:\\a\\b.txt") == L"C:\\a\\b.txt");
    CHECK(FromExtendedPath(L"\\\\?\\UNC\\server\\share\\x") == L"\\\\server\\share\\x");
    CHECK(FromExtendedPath(ToExtendedPath(L"D:\\x y\\z.")) == L"D:\\x y\\z.");
}

TIDY_TEST(Path_NormalizeFolderPath) {
    CHECK(NormalizeFolderPath(L"C:\\Users\\me\\Downloads\\") == L"C:\\Users\\me\\Downloads");
    CHECK(NormalizeFolderPath(L"C:/Users/me/./Downloads/../Desktop") == L"C:\\Users\\me\\Desktop");
    CHECK(NormalizeFolderPath(L"C:\\") == L"C:\\");
    CHECK(NormalizeFolderPath(L"\\\\?\\C:\\data\\") == L"C:\\data");
    CHECK(NormalizeFolderPath(L"relative\\folder").empty());
    CHECK(NormalizeFolderPath(L"").empty());
}

TIDY_TEST(Path_NameParts) {
    CHECK(FileNameOf(L"C:\\a\\b.txt") == L"b.txt");
    CHECK(FileNameOf(L"b.txt") == L"b.txt");
    CHECK(ParentOf(L"C:\\a\\b.txt") == L"C:\\a");
    CHECK(ParentOf(L"C:\\b.txt") == L"C:\\");
    CHECK(ExtensionOf(L"b.tar.gz") == L"gz");
    CHECK(ExtensionOf(L".bashrc").empty());
    CHECK(ExtensionOf(L"README").empty());
    CHECK(ExtensionOf(L"trailing.").empty());
    CHECK(StemOf(L"b.tar.gz") == L"b.tar");
    CHECK(StemOf(L".bashrc") == L".bashrc");
    CHECK(StemOf(L"README") == L"README");
}

TIDY_TEST(Path_IsSameOrInsideRespectsComponentBoundaries) {
    CHECK(IsSameOrInside(L"C:\\Downloads\\a.pdf", L"C:\\Downloads"));
    CHECK(IsSameOrInside(L"C:\\downloads\\sub\\a.pdf", L"C:\\Downloads\\"));
    CHECK(IsSameOrInside(L"C:\\Downloads", L"C:\\Downloads"));
    CHECK(!IsSameOrInside(L"C:\\Downloads2\\a.pdf", L"C:\\Downloads"));
    CHECK(!IsSameOrInside(L"C:\\Down", L"C:\\Downloads"));
    CHECK(IsSameOrInside(L"C:\\x\\y", L"C:\\"));
}

TIDY_TEST(Path_KeyHashAndEqualityFoldAsciiOnly) {
    PathKeyHash hash;
    PathKeyEqual equal;
    CHECK(equal(L"C:\\Down\\A.PDF", L"c:\\down\\a.pdf"));
    CHECK(hash(L"C:\\Down\\A.PDF") == hash(L"c:\\down\\a.pdf"));
    CHECK(!equal(L"C:\\a.pdf", L"C:\\b.pdf"));
    CHECK(!equal(L"a", L"ab"));
}

TIDY_TEST(Path_InvariantCaseMapping) {
    CHECK(ToUpperInvariant(L"pdf") == L"PDF");
    CHECK(ToLowerInvariant(L"JPG") == L"jpg");
    CHECK(ToLowerInvariant(L"\u00c9T\u00c9") == L"\u00e9t\u00e9");
}
