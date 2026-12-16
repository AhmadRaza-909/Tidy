#include "core/destination.h"

#include "core/path.h"
#include "core/text.h"
#include "core/win.h"

#include <cwchar>

namespace tidy {
namespace {

// Characters Windows forbids in file names, plus control characters.
std::wstring SafeComponent(std::wstring_view value, std::wstring_view fallback) {
    std::wstring out;
    for (const wchar_t c : value) {
        const bool bad = c < 0x20 || c == L'<' || c == L'>' || c == L':' || c == L'"' ||
                         c == L'/' || c == L'\\' || c == L'|' || c == L'?' || c == L'*';
        out.push_back(bad ? L'_' : c);
    }
    while (!out.empty() && (out.back() == L'.' || out.back() == L' ')) {
        out.pop_back();
    }
    if (out.empty() || out == L"..") {
        return std::wstring(fallback);
    }
    return out;
}

void Pad2(std::wstring& out, unsigned value) {
    AppendDecimal(out, value, 2);
}

std::wstring VolumeOf(std::wstring_view path) {
    // Walk up to the nearest existing folder; GetVolumePathNameW resolves
    // mount points, so C:\Mount\Disk2 is a different volume from C:\.
    std::wstring current(path);
    for (int guard = 0; guard < 64 && !current.empty(); ++guard) {
        const std::wstring extended = ToExtendedPath(current);
        if (GetFileAttributesW(extended.c_str()) != INVALID_FILE_ATTRIBUTES) {
            std::wstring volume(extended.size() + 2, L'\0');
            if (GetVolumePathNameW(extended.c_str(), volume.data(),
                                   static_cast<DWORD>(volume.size()))) {
                volume.resize(wcslen(volume.c_str()));
                return FromExtendedPath(volume);
            }
            return {};
        }
        const std::wstring_view parent = ParentOf(current);
        if (parent.size() >= current.size()) {
            break;
        }
        current.assign(parent);
    }
    return {};
}

} // namespace

void SetDateFromFileTime(TemplateValues& values, std::uint64_t fileTime) {
    FILETIME utc{};
    utc.dwLowDateTime = static_cast<DWORD>(fileTime & 0xFFFFFFFFu);
    utc.dwHighDateTime = static_cast<DWORD>(fileTime >> 32);
    SYSTEMTIME utcParts{};
    SYSTEMTIME local{};
    if (fileTime == 0 || !FileTimeToSystemTime(&utc, &utcParts) ||
        !SystemTimeToTzSpecificLocalTime(nullptr, &utcParts, &local)) {
        GetLocalTime(&local);
    }
    values.year = local.wYear;
    values.month = local.wMonth;
    values.day = local.wDay;
}

bool ExpandDestination(std::wstring_view pattern, const TemplateValues& values, std::wstring& out,
                       std::wstring* error) {
    auto fail = [&](std::wstring message) {
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };
    std::wstring text;
    text.reserve(pattern.size() + 64);
    for (std::size_t i = 0; i < pattern.size(); ++i) {
        if (pattern[i] != L'{') {
            text.push_back(pattern[i]);
            continue;
        }
        const std::size_t close = pattern.find(L'}', i);
        if (close == std::wstring_view::npos) {
            return fail(L"A '{' has no matching '}'.");
        }
        const std::wstring_view token = pattern.substr(i + 1, close - i - 1);
        if (token == L"yyyy") {
            AppendDecimal(text, values.year, 4);
        } else if (token == L"MM") {
            Pad2(text, values.month);
        } else if (token == L"dd") {
            Pad2(text, values.day);
        } else if (token == L"ext") {
            text += SafeComponent(values.extension, L"no extension");
        } else if (token == L"domain") {
            text += SafeComponent(values.domain, L"unknown source");
        } else if (const std::wstring* folder =
                       values.folders != nullptr ? values.folders->Find(token) : nullptr) {
            text += *folder;
        } else {
            return fail(L"Unknown token {" + std::wstring(token) + L"}.");
        }
        i = close;
    }

    if (text.find(L'%') != std::wstring::npos) {
        DWORD needed = ExpandEnvironmentStringsW(text.c_str(), nullptr, 0);
        if (needed == 0) {
            return fail(L"Environment variables could not be expanded.");
        }
        std::wstring expanded(needed, L'\0');
        needed = ExpandEnvironmentStringsW(text.c_str(), expanded.data(), needed);
        expanded.resize(needed > 0 ? needed - 1 : 0);
        // An unknown %NAME% is left as is by Windows.
        const std::size_t first = expanded.find(L'%');
        if (first != std::wstring::npos && expanded.find(L'%', first + 1) != std::wstring::npos) {
            return fail(L"Unknown environment variable in \"" + expanded + L"\".");
        }
        text = std::move(expanded);
    }

    std::wstring normalized = NormalizeFolderPath(text);
    if (normalized.empty()) {
        return fail(L"The destination must be a full folder path, such as "
                    L"C:\\Users\\you\\Documents\\Sorted.");
    }
    out = std::move(normalized);
    return true;
}

DestinationCheck CheckDestination(std::wstring_view destination,
                                  const std::vector<std::wstring>& watchedFolders,
                                  const ProtectedLocations& protectedLocations) {
    DestinationCheck check;
    if (protectedLocations.IsProtected(destination)) {
        check.blocked = true;
        check.messages.push_back(
            L"This is a Windows system folder. Tidy never moves files into system folders.");
    }
    for (const std::wstring& watched : watchedFolders) {
        if (IsSameOrInside(destination, watched)) {
            check.insideWatched = true;
            check.messages.push_back(
                L"This folder is inside a watched folder. That works (Tidy ignores files it just "
                L"moved), but it is easy to lose track of files.");
            break;
        }
    }
    for (const std::wstring& watched : watchedFolders) {
        if (!SameVolume(destination, watched)) {
            check.otherDrive = true;
            check.messages.push_back(
                L"This folder is on another drive. Moving there copies the file, which is slower "
                L"for large files.");
            break;
        }
    }
    const std::wstring extended = ToExtendedPath(destination);
    const DWORD attributes = GetFileAttributesW(extended.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        check.blocked = true;
        check.messages.push_back(
            L"A file with this name exists, so it cannot be used as a folder.");
    }
    // The read-only attribute on a folder means nothing to Windows (Explorer
    // uses it for folder customization); what matters is a read-only volume.
    const std::wstring volume = VolumeOf(destination);
    DWORD flags = 0;
    if (!volume.empty()) {
        const std::wstring root = ToExtendedPath(volume);
        if (GetVolumeInformationW(root.c_str(), nullptr, 0, nullptr, nullptr, &flags, nullptr, 0) &&
            (flags & FILE_READ_ONLY_VOLUME) != 0) {
            check.readOnly = true;
            check.messages.push_back(L"This drive is read-only, so files cannot be moved there.");
        }
    }
    return check;
}

bool SameVolume(std::wstring_view a, std::wstring_view b) {
    const std::wstring va = VolumeOf(a);
    const std::wstring vb = VolumeOf(b);
    return !va.empty() && EqualsIgnoreCase(va, vb);
}

} // namespace tidy
