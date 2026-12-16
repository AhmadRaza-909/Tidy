#include "check.h"
#include "test_util.h"

#include "core/source_info.h"

#include <cstdio>
#include <cstring>
#include <string>

using namespace tidy;
using tidytest::TempDir;

namespace {

bool WriteStream(const std::wstring& path, const std::string& text) {
    // "<file>:Zone.Identifier" addresses an alternate data stream of <file>.
    const HANDLE h = CreateFileW((path + L":Zone.Identifier").c_str(), GENERIC_WRITE, 0, nullptr,
                                 CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0;
    WriteFile(h, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    CloseHandle(h);
    return true;
}

void WriteFileText(const std::wstring& path, const char* text) {
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD written = 0;
    WriteFile(h, text, static_cast<DWORD>(std::strlen(text)), &written, nullptr);
    CloseHandle(h);
}

} // namespace

TIDY_TEST(Source_DomainFromUrl) {
    CHECK(DomainFromUrl(L"https://github.com/owner/repo/releases") == L"github.com");
    CHECK(DomainFromUrl(L"HTTPS://User:pw@Gist.GitHub.com:443/x?y#z") == L"gist.github.com");
    CHECK(DomainFromUrl(L"http://example.org.") == L"example.org");
    CHECK(DomainFromUrl(L"https://[2001:db8::1]:8443/file") == L"[2001:db8::1]");
    CHECK(DomainFromUrl(L"about:internet").empty());
    CHECK(DomainFromUrl(L"file:///C:/x").empty());
    CHECK(DomainFromUrl(L"").empty());
}

TIDY_TEST(Source_ParsesTheStreamFormat) {
    const ZoneInfo info =
        ParseZoneIdentifier(L"[ZoneTransfer]\r\nZoneId=3\r\nReferrerUrl=https://github.com/a/b\r\n"
                            L"HostUrl=https://objects.githubusercontent.com/x\r\n");
    CHECK(info.zoneId == 3);
    CHECK(info.referrerUrl == L"https://github.com/a/b");
    CHECK(info.hostUrl == L"https://objects.githubusercontent.com/x");
}

TIDY_TEST(Source_ReadsTheAlternateDataStream) {
    TempDir temp;
    const std::wstring file = temp.File(L"tool.zip");
    WriteFileText(file, "zip bytes");
    if (!WriteStream(file, "[ZoneTransfer]\r\nZoneId=3\r\nReferrerUrl=https://github.com/a/b\r\n"
                           "HostUrl=https://objects.githubusercontent.com/x\r\n")) {
        std::fwprintf(stdout, L"    skipped: the temp volume has no alternate data streams\n");
        return;
    }
    ZoneInfo info;
    REQUIRE(ReadZoneIdentifier(file, info));
    CHECK(info.zoneId == 3);
    ZoneLookup lookup(file);
    REQUIRE(lookup.Domains().size() == 2);
    CHECK(lookup.Domains()[0] == L"github.com");
    CHECK(lookup.Domains()[1] == L"objects.githubusercontent.com");
    CHECK(lookup.PrimaryDomain() == L"github.com");
    CHECK(tidytest::ReadAll(file) == "zip bytes"); // the main stream is untouched

    const std::wstring plain = temp.File(L"local.txt");
    WriteFileText(plain, "made here");
    ZoneLookup none(plain);
    CHECK(none.Domains().empty()); // FR-Z2: no stream, no domain
    CHECK(!ReadZoneIdentifier(plain, info));
}
