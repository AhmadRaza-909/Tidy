#include "core/paths.h"

#include "core/win.h"

#include <knownfolders.h>
#include <shlobj.h>

namespace tidy {
namespace {

// The largest path the Win32 API accepts with the \\?\ prefix.
constexpr std::size_t kMaxLongPath = 32768;

} // namespace

std::wstring ExecutableDirectory() {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length =
            GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (length == 0) {
            return {};
        }
        if (length < path.size()) {
            path.resize(length);
            break;
        }
        // The name was truncated: the buffer was too small for a long path.
        if (path.size() >= kMaxLongPath) {
            return {};
        }
        path.resize(path.size() * 2);
    }
    const std::size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return {};
    }
    path.resize(slash);
    return path;
}

std::wstring DataDirectory(bool portable) {
    if (portable) {
        return ExecutableDirectory();
    }
    PWSTR roaming = nullptr;
    const HRESULT hr =
        SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_DEFAULT, nullptr, &roaming);
    std::wstring dir;
    if (SUCCEEDED(hr) && roaming != nullptr) {
        dir = JoinPath(roaming, L"Tidy");
    }
    // The shell allocates the string with the COM task allocator; it must be
    // freed even when the call fails.
    CoTaskMemFree(roaming);
    return dir;
}

unsigned long EnsureDirectory(const std::wstring& dir) {
    if (CreateDirectoryW(dir.c_str(), nullptr)) {
        return ERROR_SUCCESS;
    }
    const DWORD error = GetLastError();
    if (error != ERROR_ALREADY_EXISTS) {
        return error;
    }
    const DWORD attributes = GetFileAttributesW(dir.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return ERROR_SUCCESS;
    }
    return ERROR_FILE_EXISTS;
}

void UseNormalIoPriority(HANDLE file) {
    FILE_IO_PRIORITY_HINT_INFO hint{};
    hint.PriorityHint = IoPriorityHintNormal;
    // Best effort: on failure the handle keeps the thread's priority.
    SetFileInformationByHandle(file, FileIoPriorityHintInfo, &hint, sizeof(hint));
}

std::wstring JoinPath(std::wstring_view dir, std::wstring_view name) {
    std::wstring result;
    result.reserve(dir.size() + 1 + name.size());
    result.append(dir);
    if (!result.empty() && result.back() != L'\\' && result.back() != L'/') {
        result.push_back(L'\\');
    }
    result.append(name);
    return result;
}

} // namespace tidy
