// Small Win32 UI helpers shared by Tidy's windows.
#pragma once

#include "core/win.h"

#include <commctrl.h>

#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace tidy::ui {

// Window messages used between Tidy's own windows (WM_APP range).
inline constexpr UINT kMsgRefresh = WM_APP + 10;       // engine state changed: re-read it
inline constexpr UINT kMsgEngineChanged = WM_APP + 11; // posted by the engine observer
inline constexpr UINT kMsgSaveSettings = WM_APP + 12;  // a settings page applied its changes
inline constexpr UINT kMsgOpenWizard = WM_APP + 13;

// "%1 files in %2" with %1..%9 replaced by args, from a string resource.
std::wstring Format(UINT id, std::initializer_list<std::wstring_view> args);
std::wstring FormatText(std::wstring_view pattern, std::initializer_list<std::wstring_view> args);

std::wstring GetText(HWND control);
std::wstring GetItemText(HWND dialog, int id);
void SetItemText(HWND dialog, int id, std::wstring_view text);
bool IsChecked(HWND dialog, int id);
void SetChecked(HWND dialog, int id, bool checked);
void ShowItem(HWND dialog, int id, bool visible);
void EnableItem(HWND dialog, int id, bool enabled);

// Comma-separated lists for edit boxes.
std::vector<std::wstring> SplitList(std::wstring_view text, wchar_t separator = L',');
std::wstring JoinList(const std::vector<std::wstring>& items, std::wstring_view separator = L", ");

// Human-readable sizes and times for lists ("1.4 MB", "Today 14:02").
std::wstring FormatSize(std::uint64_t bytes);
std::wstring FormatTime(std::uint64_t fileTimeUtc);

// COM is initialized lazily on the UI thread, only for the shell dialogs.
bool EnsureCom();
// IFileOpenDialog in folder mode. Returns false if cancelled.
bool PickFolder(HWND owner, const std::wstring& start, std::wstring& folder);
// Explorer window with the file selected.
void ShowInFolder(const std::wstring& path);
void OpenFolder(const std::wstring& folder);

// Plain-language error with the code in a details line (SPEC.md 5.4).
void ShowError(HWND owner, std::wstring_view message, unsigned long code);
bool Confirm(HWND owner, UINT messageId);

// Report-view list helpers.
void AddColumn(HWND list, int index, UINT titleId, int widthDialogUnits);
int AddRow(HWND list, int index, std::wstring_view text, LPARAM data = 0);
void SetCell(HWND list, int row, int column, std::wstring_view text);
int SelectedRow(HWND list);
void SelectRow(HWND list, int row);

// Best effort: dark title bar when Windows apps use the dark theme.
void ApplyTitleBarTheme(HWND window);

} // namespace tidy::ui
