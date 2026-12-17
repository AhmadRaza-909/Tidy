#include "check.h"

#include "core/cli.h"

TIDY_TEST(ParseCommandLine_NoArguments) {
    const wchar_t* argv[] = {L"C:\\Tools\\tidy.exe"};
    const tidy::CommandLine cl = tidy::ParseCommandLine(1, argv);
    CHECK(!cl.verbose);
    CHECK(!cl.headless);
    CHECK(!cl.portable);
    CHECK(cl.unknown.empty());
}

TIDY_TEST(ParseCommandLine_KnownFlags) {
    const wchar_t* argv[] = {L"tidy.exe", L"--verbose", L"--portable", L"--headless"};
    const tidy::CommandLine cl = tidy::ParseCommandLine(4, argv);
    CHECK(cl.verbose);
    CHECK(cl.portable);
    CHECK(cl.headless);
    CHECK(cl.unknown.empty());
}

TIDY_TEST(ParseCommandLine_FlagsAreCaseInsensitive) {
    const wchar_t* argv[] = {L"tidy.exe", L"--VERBOSE", L"--Portable"};
    const tidy::CommandLine cl = tidy::ParseCommandLine(3, argv);
    CHECK(cl.verbose);
    CHECK(cl.portable);
}

TIDY_TEST(ParseCommandLine_CollectsUnknownArguments) {
    const wchar_t* argv[] = {L"tidy.exe", L"--frobnicate", L"--verbose", L"extra"};
    const tidy::CommandLine cl = tidy::ParseCommandLine(4, argv);
    CHECK(cl.verbose);
    REQUIRE(cl.unknown.size() == 2);
    CHECK(cl.unknown[0] == L"--frobnicate");
    CHECK(cl.unknown[1] == L"extra");
}

TIDY_TEST(ParseCommandLine_ProgramNameIsNotAnOption) {
    const wchar_t* argv[] = {L"--verbose"}; // argv[0] is always the program
    const tidy::CommandLine cl = tidy::ParseCommandLine(1, argv);
    CHECK(!cl.verbose);
    CHECK(cl.unknown.empty());
}
