#include "ui_util.h"

#include "resource.h"
#include "strings.h"

#include "core/path.h"
#include "core/system.h"
#include "core/text.h"

#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

namespace tidy::ui {
namespace {

bool g_comReady = false;

} // namespace

std::wstring FormatText(std::wstring_view pattern, std::initializer_list<std::wstring_view> args) {
    std::wstring out;
    out.reserve(pattern.size() + 32);
    for (std::size_t i = 0; i < pattern.size(); ++i) {
        if (pattern[i] == L'%' && i + 1 < pattern.size() && pattern[i + 1] >= L'1' &&
            pattern[i + 1] <= L'9') {
            const std::size_t index = static_cast<std::size_t>(pattern[i + 1] - L'1');
            if (index < args.size()) {
                out.append(*(args.begin() + index));
            }
            ++i;
        } else {
            out.push_back(pattern[i]);
        }
    }
    return out;
}

std::wstring Format(UINT id, std::initializer_list<std::wstring_view> args) {
    return FormatText(LoadStr(id), args);
}

std::wstring GetText(HWND control) {
    const int length = GetWindowTextLengthW(control);
    std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
    const int copied = GetWindowTextW(control, text.data(), length + 1);
    text.resize(static_cast<std::size_t>(copied > 0 ? copied : 0));
    return text;
}

std::wstring GetItemText(HWND dialog, int id) {
    return GetText(GetDlgItem(dialog, id));
}

void SetItemText(HWND dialog, int id, std::wstring_view text) {
    SetDlgItemTextW(dialog, id, std::wstring(text).c_str());
}

bool IsChecked(HWND dialog, int id) {
    return IsDlgButtonChecked(dialog, id) == BST_CHECKED;
}

void SetChecked(HWND dialog, int id, bool checked) {
    CheckDlgButton(dialog, id, checked ? BST_CHECKED : BST_UNCHECKED);
}

void ShowItem(HWND dialog, int id, bool visible) {
    ShowWindow(GetDlgItem(dialog, id), visible ? SW_SHOWNA : SW_HIDE);
}

void EnableItem(HWND dialog, int id, bool enabled) {
    EnableWindow(GetDlgItem(dialog, id), enabled ? TRUE : FALSE);
}

std::vector<std::wstring> SplitList(std::wstring_view text, wchar_t separator) {
    std::vector<std::wstring> items;
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t end = text.find(separator, start);
        if (end == std::wstring_view::npos) {
            end = text.size();
        }
        std::wstring_view item = text.substr(start, end - start);
        while (!item.empty() &&
               (item.front() == L' ' || item.front() == L'\t' || item.front() == L'\r')) {
            item.remove_prefix(1);
        }
        while (!item.empty() &&
               (item.back() == L' ' || item.back() == L'\t' || item.back() == L'\r')) {
            item.remove_suffix(1);
        }
        if (!item.empty()) {
            items.emplace_back(item);
        }
        start = end + 1;
    }
    return items;
}

std::wstring JoinList(const std::vector<std::wstring>& items, std::wstring_view separator) {
    std::wstring out;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i > 0) {
            out.append(separator);
        }
        out.append(items[i]);
    }
    return out;
}

std::wstring FormatSize(std::uint64_t bytes) {
    static const wchar_t* const kUnits[] = {L"bytes", L"KB", L"MB", L"GB", L"TB"};
    std::uint64_t whole = bytes;
    std::uint64_t tenths = 0;
    int unit = 0;
    while (whole >= 1024 && unit < 4) {
        tenths = (whole % 1024) * 10 / 1024;
        whole /= 1024;
        ++unit;
    }
    std::wstring out;
    AppendDecimal(out, whole);
    if (unit > 0 && whole < 100) {
        out += L'.';
        AppendDecimal(out, tenths);
    }
    out += L' ';
    out += kUnits[unit];
    return out;
}

std::wstring FormatTime(std::uint64_t fileTimeUtc) {
    FILETIME utc{};
    utc.dwLowDateTime = static_cast<DWORD>(fileTimeUtc & 0xFFFFFFFFu);
    utc.dwHighDateTime = static_cast<DWORD>(fileTimeUtc >> 32);
    SYSTEMTIME u{};
    SYSTEMTIME local{};
    if (!FileTimeToSystemTime(&utc, &u) || !SystemTimeToTzSpecificLocalTime(nullptr, &u, &local)) {
        return {};
    }
    wchar_t date[64] = {};
    wchar_t time[64] = {};
    // The user's own date and time formats (Control Panel > Region).
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &local, nullptr, date, 64, nullptr);
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &local, nullptr, time, 64);
    return std::wstring(date) + L' ' + time;
}

bool EnsureCom() {
    if (!g_comReady) {
        const HRESULT hr =
            CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        g_comReady = SUCCEEDED(hr);
    }
    return g_comReady;
}

bool PickFolder(HWND owner, const std::wstring& start, std::wstring& folder) {
    if (!EnsureCom()) {
        return false;
    }
    IFileOpenDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&dialog)))) {
        return false;
    }
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    if (!start.empty()) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(start.c_str(), nullptr, IID_PPV_ARGS(&item)))) {
            dialog->SetFolder(item);
            item->Release();
        }
    }
    bool picked = false;
    if (SUCCEEDED(dialog->Show(owner))) {
        IShellItem* result = nullptr;
        if (SUCCEEDED(dialog->GetResult(&result))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(result->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path != nullptr) {
                folder = NormalizeFolderPath(path);
                picked = !folder.empty();
                CoTaskMemFree(path);
            }
            result->Release();
        }
    }
    dialog->Release();
    return picked;
}

void ShowInFolder(const std::wstring& path) {
    if (!EnsureCom()) {
        return;
    }
    PIDLIST_ABSOLUTE item = ILCreateFromPathW(path.c_str());
    if (item != nullptr) {
        SHOpenFolderAndSelectItems(item, 0, nullptr, 0);
        ILFree(item);
    } else {
        OpenFolder(std::wstring(ParentOf(path)));
    }
}

void OpenFolder(const std::wstring& folder) {
    ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void ShowError(HWND owner, std::wstring_view message, unsigned long code) {
    const std::wstring text = code != 0 ? Format(IDS_ERROR_DETAILS, {message, ErrorDetails(code)})
                                        : std::wstring(message);
    const std::wstring title = LoadStrCopy(IDS_APP_NAME);
    MessageBoxW(owner, text.c_str(), title.c_str(), MB_OK | MB_ICONWARNING);
}

bool Confirm(HWND owner, UINT messageId) {
    const std::wstring text = LoadStrCopy(messageId);
    const std::wstring title = LoadStrCopy(IDS_APP_NAME);
    return MessageBoxW(owner, text.c_str(), title.c_str(),
                       MB_OKCANCEL | MB_ICONQUESTION | MB_DEFBUTTON2) == IDOK;
}

void AddColumn(HWND list, int index, UINT titleId, int widthDialogUnits) {
    std::wstring title = LoadStrCopy(titleId);
    RECT units{0, 0, widthDialogUnits, 0};
    MapDialogRect(GetParent(list), &units);
    LVCOLUMNW column{};
    column.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
    column.pszText = title.data();
    column.cx = units.right;
    column.iSubItem = index;
    ListView_InsertColumn(list, index, &column);
}

int AddRow(HWND list, int index, std::wstring_view text, LPARAM data) {
    std::wstring copy(text);
    LVITEMW item{};
    item.mask = LVIF_TEXT | LVIF_PARAM;
    item.iItem = index;
    item.pszText = copy.data();
    item.lParam = data;
    return ListView_InsertItem(list, &item);
}

void SetCell(HWND list, int row, int column, std::wstring_view text) {
    std::wstring copy(text);
    ListView_SetItemText(list, row, column, copy.data());
}

int SelectedRow(HWND list) {
    return ListView_GetNextItem(list, -1, LVNI_SELECTED);
}

void SelectRow(HWND list, int row) {
    ListView_SetItemState(list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    if (row >= 0) {
        ListView_SetItemState(list, row, LVIS_SELECTED | LVIS_FOCUSED,
                              LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(list, row, FALSE);
    }
}

void ApplyTitleBarTheme(HWND window) {
    DWORD light = 1;
    DWORD size = sizeof(light);
    if (RegGetValueW(
            HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size) != ERROR_SUCCESS) {
        return;
    }
    const BOOL dark = light == 0 ? TRUE : FALSE;
    // DWMWA_USE_IMMERSIVE_DARK_MODE = 20 (Windows 10 20H1 and later).
    DwmSetWindowAttribute(window, 20, &dark, sizeof(dark));
}

} // namespace tidy::ui
