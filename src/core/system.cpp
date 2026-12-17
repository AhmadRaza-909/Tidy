#include "core/system.h"

#include "core/text.h"
#include "core/win.h"

#include <cwchar>

namespace tidy {
namespace {

constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValue[] = L"Tidy";

std::wstring Trim(std::wstring_view s) {
    while (!s.empty() && s.front() == L' ') {
        s.remove_prefix(1);
    }
    while (!s.empty() && s.back() == L' ') {
        s.remove_suffix(1);
    }
    return std::wstring(s);
}

struct KeyName {
    unsigned vk;
    const wchar_t* name;
};

constexpr KeyName kNamedKeys[] = {
    {VK_SPACE, L"Space"},   {VK_RETURN, L"Enter"},  {VK_TAB, L"Tab"},       {VK_HOME, L"Home"},
    {VK_END, L"End"},       {VK_INSERT, L"Insert"}, {VK_DELETE, L"Delete"}, {VK_PRIOR, L"PageUp"},
    {VK_NEXT, L"PageDown"}, {VK_UP, L"Up"},         {VK_DOWN, L"Down"},     {VK_LEFT, L"Left"},
    {VK_RIGHT, L"Right"},   {VK_PAUSE, L"Pause"},
};

} // namespace

std::wstring AutoStartCommand(bool portable) {
    std::wstring exe(32768, L'\0');
    exe.resize(GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size())));
    std::wstring command = L"\"" + exe + L"\"";
    if (portable) {
        command += L" --portable";
    }
    return command;
}

unsigned long SetRunValue(const wchar_t* name, const std::wstring* command) {
    HKEY key = nullptr;
    LSTATUS status = RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0,
                                     KEY_SET_VALUE | KEY_QUERY_VALUE, nullptr, &key, nullptr);
    if (status != ERROR_SUCCESS) {
        return static_cast<unsigned long>(status);
    }
    if (command != nullptr) {
        status =
            RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(command->c_str()),
                           static_cast<DWORD>((command->size() + 1) * sizeof(wchar_t)));
    } else {
        status = RegDeleteValueW(key, name);
        if (status == ERROR_FILE_NOT_FOUND) {
            status = ERROR_SUCCESS;
        }
    }
    RegCloseKey(key);
    return static_cast<unsigned long>(status);
}

bool GetRunValue(const wchar_t* name, std::wstring& command) {
    DWORD bytes = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, kRunKey, name, RRF_RT_REG_SZ, nullptr, nullptr, &bytes) !=
            ERROR_SUCCESS ||
        bytes < sizeof(wchar_t)) {
        return false;
    }
    std::wstring value(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, kRunKey, name, RRF_RT_REG_SZ, nullptr, value.data(),
                     &bytes) != ERROR_SUCCESS) {
        return false;
    }
    value.resize(wcsnlen(value.c_str(), value.size()));
    command = std::move(value);
    return true;
}

bool AutoStartEnabled(std::wstring* command) {
    std::wstring value;
    const bool enabled = GetRunValue(kRunValue, value);
    if (enabled && command != nullptr) {
        *command = value;
    }
    return enabled;
}

unsigned long SetAutoStart(bool enabled, const std::wstring& command) {
    return SetRunValue(kRunValue, enabled ? &command : nullptr);
}

std::wstring FriendlyError(unsigned long code) {
    switch (code) {
    case ERROR_SUCCESS:
        return L"No error.";
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
        return L"The file or folder no longer exists.";
    case ERROR_ACCESS_DENIED:
        return L"Windows denied access. The file may be read-only, protected, or open in another "
               L"program.";
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION:
        return L"The file is open in another program.";
    case ERROR_DISK_FULL:
    case ERROR_HANDLE_DISK_FULL:
        return L"The destination drive is full.";
    case ERROR_FILENAME_EXCED_RANGE:
        return L"The path is too long for this location.";
    case ERROR_ALREADY_EXISTS:
    case ERROR_FILE_EXISTS:
        return L"A file with that name already exists.";
    case ERROR_WRITE_PROTECT:
        return L"The destination drive is write-protected.";
    case ERROR_NOT_READY:
    case ERROR_DEV_NOT_EXIST:
        return L"The drive is not available. It may have been removed.";
    case ERROR_BAD_NETPATH:
    case ERROR_NETNAME_DELETED:
    case ERROR_BAD_NET_NAME:
    case ERROR_UNEXP_NET_ERR:
        return L"The network location is not reachable.";
    case ERROR_INVALID_NAME:
        return L"The name contains characters that are not allowed here.";
    case ERROR_DIRECTORY:
        return L"A file is in the way where a folder is needed.";
    case ERROR_REQUEST_ABORTED:
    case ERROR_OPERATION_ABORTED:
        return L"The operation was cancelled.";
    case ERROR_FILE_INVALID:
        return L"The copy did not match the original, so the original was kept.";
    default:
        return L"Windows reported an error.";
    }
}

std::wstring ErrorDetails(unsigned long code) {
    wchar_t* text = nullptr;
    const DWORD length = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, 0, reinterpret_cast<wchar_t*>(&text), 0, nullptr);
    std::wstring details = L"Error ";
    AppendDecimal(details, code);
    if (length != 0 && text != nullptr) {
        std::wstring message(text, length);
        while (!message.empty() && (message.back() == L'\r' || message.back() == L'\n' ||
                                    message.back() == L' ' || message.back() == L'.')) {
            message.pop_back();
        }
        details += L": " + message;
    }
    if (text != nullptr) {
        LocalFree(text);
    }
    return details;
}

bool ParseHotkey(std::wstring_view text, Hotkey& out) {
    Hotkey result;
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t plus = text.find(L'+', start);
        if (plus == std::wstring_view::npos) {
            plus = text.size();
        }
        const std::wstring part = Trim(text.substr(start, plus - start));
        start = plus + 1;
        if (part.empty()) {
            return false;
        }
        if (EqualsIgnoreCase(part, L"Ctrl") || EqualsIgnoreCase(part, L"Control")) {
            result.modifiers |= MOD_CONTROL;
        } else if (EqualsIgnoreCase(part, L"Alt")) {
            result.modifiers |= MOD_ALT;
        } else if (EqualsIgnoreCase(part, L"Shift")) {
            result.modifiers |= MOD_SHIFT;
        } else if (EqualsIgnoreCase(part, L"Win")) {
            result.modifiers |= MOD_WIN;
        } else if (result.key != 0) {
            return false; // two keys
        } else if (part.size() == 1 &&
                   ((part[0] >= L'A' && part[0] <= L'Z') || (part[0] >= L'a' && part[0] <= L'z') ||
                    (part[0] >= L'0' && part[0] <= L'9'))) {
            result.key = static_cast<unsigned>(part[0] >= L'a' ? part[0] - (L'a' - L'A') : part[0]);
        } else if ((part[0] == L'F' || part[0] == L'f') && part.size() <= 3) {
            unsigned n = 0;
            for (std::size_t i = 1; i < part.size(); ++i) {
                if (part[i] < L'0' || part[i] > L'9') {
                    return false;
                }
                n = n * 10 + static_cast<unsigned>(part[i] - L'0');
            }
            if (n < 1 || n > 24) {
                return false;
            }
            result.key = static_cast<unsigned>(VK_F1) + n - 1;
        } else {
            bool found = false;
            for (const KeyName& named : kNamedKeys) {
                if (EqualsIgnoreCase(part, named.name)) {
                    result.key = named.vk;
                    found = true;
                    break;
                }
            }
            if (!found) {
                return false;
            }
        }
    }
    // A global hotkey needs a modifier, or it would steal a plain key.
    if (result.key == 0 || result.modifiers == 0) {
        return false;
    }
    out = result;
    return true;
}

std::wstring FormatHotkey(const Hotkey& hotkey) {
    std::wstring text;
    if (hotkey.modifiers & MOD_CONTROL) {
        text += L"Ctrl+";
    }
    if (hotkey.modifiers & MOD_ALT) {
        text += L"Alt+";
    }
    if (hotkey.modifiers & MOD_SHIFT) {
        text += L"Shift+";
    }
    if (hotkey.modifiers & MOD_WIN) {
        text += L"Win+";
    }
    const bool letter = hotkey.key >= 0x41u && hotkey.key <= 0x5Au; // 'A'..'Z'
    const bool digit = hotkey.key >= 0x30u && hotkey.key <= 0x39u;  // '0'..'9'
    if (letter || digit) {
        text.push_back(static_cast<wchar_t>(hotkey.key));
    } else if (hotkey.key >= static_cast<unsigned>(VK_F1) &&
               hotkey.key <= static_cast<unsigned>(VK_F24)) {
        text += L'F';
        AppendDecimal(text, hotkey.key - static_cast<unsigned>(VK_F1) + 1);
    } else {
        for (const KeyName& named : kNamedKeys) {
            if (named.vk == hotkey.key) {
                text += named.name;
                return text;
            }
        }
        text += L'?';
    }
    return text;
}

} // namespace tidy
