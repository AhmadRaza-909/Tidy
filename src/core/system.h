// Small OS services without UI: auto-start, friendly error messages, hotkey
// text. They live in tidy_core so they can be unit-tested.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace tidy {

// --- Start with Windows (SPEC.md section 6, "Auto-start") -------------------
// HKCU\Software\Microsoft\Windows\CurrentVersion\Run, value "Tidy". Per user,
// so no administrator rights are needed.
std::wstring AutoStartCommand(bool portable); // "\"C:\...\tidy.exe\"" [--portable]
bool AutoStartEnabled(std::wstring* command = nullptr);
unsigned long SetAutoStart(bool enabled, const std::wstring& command);
// Tests use a different value name so they never touch the real entry.
unsigned long SetRunValue(const wchar_t* name, const std::wstring* command);
bool GetRunValue(const wchar_t* name, std::wstring& command);

// --- Friendly errors (SPEC.md 5.4) -------------------------------------------
// One plain-language sentence for common Win32 errors, never just a number.
std::wstring FriendlyError(unsigned long code);
// The system's own text plus the code, for the "details" line.
std::wstring ErrorDetails(unsigned long code);

// --- Hotkeys (FR-U4) ---------------------------------------------------------
struct Hotkey {
    unsigned modifiers = 0; // MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN
    unsigned key = 0;       // virtual-key code; 0 = none
};
bool ParseHotkey(std::wstring_view text, Hotkey& out); // "Ctrl+Alt+T"
std::wstring FormatHotkey(const Hotkey& hotkey);

} // namespace tidy
