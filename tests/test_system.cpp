#include "check.h"

#include "core/system.h"
#include "core/win.h"

#include <string>

using namespace tidy;

TIDY_TEST(System_ParsesAndFormatsHotkeys) {
    Hotkey h;
    REQUIRE(ParseHotkey(L"Ctrl+Alt+T", h));
    CHECK(h.modifiers == static_cast<unsigned>(MOD_CONTROL | MOD_ALT));
    CHECK(h.key == static_cast<unsigned>('T'));
    CHECK(FormatHotkey(h) == L"Ctrl+Alt+T");
    REQUIRE(ParseHotkey(L" shift + win + f12 ", h));
    CHECK(h.key == static_cast<unsigned>(VK_F12));
    CHECK(FormatHotkey(h) == L"Shift+Win+F12");
    REQUIRE(ParseHotkey(L"Ctrl+Space", h));
    CHECK(FormatHotkey(h) == L"Ctrl+Space");
    CHECK(!ParseHotkey(L"T", h)); // no modifier: would steal a key
    CHECK(!ParseHotkey(L"Ctrl+", h));
    CHECK(!ParseHotkey(L"Ctrl+A+B", h));
    CHECK(!ParseHotkey(L"Ctrl+F99", h));
    CHECK(!ParseHotkey(L"", h));
}

TIDY_TEST(System_FriendlyErrorsAreSentencesWithDetails) {
    CHECK(FriendlyError(ERROR_DISK_FULL) == L"The destination drive is full.");
    CHECK(FriendlyError(ERROR_SHARING_VIOLATION) == L"The file is open in another program.");
    CHECK(!FriendlyError(12345).empty());
    const std::wstring details = ErrorDetails(ERROR_ACCESS_DENIED);
    CHECK(details.rfind(L"Error 5", 0) == 0);
    CHECK(details.size() > 9); // includes the system's text
}

TIDY_TEST(System_RunKeyRoundTripWithATestValue) {
    // Uses its own value name, never the real "Tidy" entry.
    const wchar_t* name = L"TidyUnitTestValue";
    const std::wstring command = L"\"C:\\Tools\\tidy.exe\" --portable";
    REQUIRE(SetRunValue(name, &command) == ERROR_SUCCESS);
    std::wstring read;
    CHECK(GetRunValue(name, read));
    CHECK(read == command);
    CHECK(SetRunValue(name, nullptr) == ERROR_SUCCESS);
    CHECK(!GetRunValue(name, read));
    CHECK(SetRunValue(name, nullptr) == ERROR_SUCCESS); // deleting twice is fine
    CHECK(AutoStartCommand(true).find(L"--portable") != std::wstring::npos);
    CHECK(AutoStartCommand(false).front() == L'"');
}
