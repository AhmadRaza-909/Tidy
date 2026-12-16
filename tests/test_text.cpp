#include "check.h"

#include "core/text.h"

#include <cstdint>
#include <string>

TIDY_TEST(AppendDecimal_FormatsZeroAndLargeValues) {
    std::string s;
    tidy::AppendDecimal(s, 0);
    CHECK(s == "0");

    s.clear();
    tidy::AppendDecimal(s, 1234567890123ull);
    CHECK(s == "1234567890123");

    s.clear();
    tidy::AppendDecimal(s, UINT64_MAX);
    CHECK(s == "18446744073709551615");
}

TIDY_TEST(AppendDecimal_PadsToMinimumWidth) {
    std::string s = "x";
    tidy::AppendDecimal(s, 7, 3);
    CHECK(s == "x007");

    s.clear();
    tidy::AppendDecimal(s, 1234, 2); // wider than minWidth: no truncation
    CHECK(s == "1234");

    std::wstring w;
    tidy::AppendDecimal(w, 42, 4);
    CHECK(w == L"0042");
}

TIDY_TEST(AppendUtf8_EncodesAsciiAccentsAndSurrogatePairs) {
    std::string s = "prefix:";
    tidy::AppendUtf8(s, L"abc");
    CHECK(s == "prefix:abc");

    s.clear();
    tidy::AppendUtf8(s, L"caf\u00e9");
    CHECK(s == "caf\xC3\xA9");

    s.clear();
    tidy::AppendUtf8(s, L"\U0001F600"); // one emoji = two UTF-16 code units
    CHECK(s == "\xF0\x9F\x98\x80");

    s.clear();
    tidy::AppendUtf8(s, L"");
    CHECK(s.empty());
}

TIDY_TEST(AppendUtf8_ReplacesUnpairedSurrogate) {
    // NTFS allows names with unpaired surrogates; they must not break logging.
    const wchar_t lone[] = {L'a', static_cast<wchar_t>(0xD800), L'b', L'\0'};
    std::string s;
    tidy::AppendUtf8(s, lone);
    CHECK(s == "a\xEF\xBF\xBD"
               "b");
}

TIDY_TEST(EqualsIgnoreCase_UsesOrdinalRules) {
    CHECK(tidy::EqualsIgnoreCase(L"--Verbose", L"--verbose"));
    CHECK(tidy::EqualsIgnoreCase(L"", L""));
    CHECK(!tidy::EqualsIgnoreCase(L"--verbose", L"--verbos"));
    CHECK(tidy::EqualsIgnoreCase(L"\u00c9T\u00c9", L"\u00e9t\u00e9")); // non-ASCII upper/lower
}
