#include "core/stability.h"

#include "core/filters.h"
#include "core/path.h"
#include "core/win.h"

namespace tidy {

std::uint32_t InUseBackoffMs(std::uint32_t attempt) {
    // attempt 0 -> 1500, 1 -> 3000, ..., 5 -> 48000, 6 -> 60000 (cap), then give up.
    constexpr std::uint32_t kAttempts = 7;
    if (attempt >= kAttempts) {
        return 0;
    }
    const std::uint32_t delay = 1500u << attempt;
    return delay > 60000u ? 60000u : delay;
}

Readiness CheckReady(const std::wstring& path, const FileSnapshot& atLastEvent, StableFile& out,
                     unsigned long& error) {
    error = ERROR_SUCCESS;
    const std::wstring extended = ToExtendedPath(path);

    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(extended.c_str(), GetFileExInfoStandard, &data)) {
        error = GetLastError();
        // ACCESS_DENIED here is typically a file in the middle of being deleted.
        return error == ERROR_SHARING_VIOLATION ? Readiness::InUse : Readiness::Gone;
    }
    constexpr DWORD kSkipAttributes = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT |
                                      FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM;
    if ((data.dwFileAttributes & kSkipAttributes) != 0) {
        return Readiness::Skip;
    }
    const std::uint64_t size = FileTimeToU64(data.nFileSizeLow, data.nFileSizeHigh);
    const std::uint64_t lastWrite =
        FileTimeToU64(data.ftLastWriteTime.dwLowDateTime, data.ftLastWriteTime.dwHighDateTime);
    if (!atLastEvent.valid || atLastEvent.size != size || atLastEvent.lastWrite != lastWrite) {
        out.size = size;
        out.lastWrite = lastWrite;
        return Readiness::Changed;
    }

    // Share mode 0: the open fails if any other handle on the file has read,
    // write or delete access, i.e. the writer (browser, copy, antivirus) is
    // not done with it.
    const HANDLE file = CreateFileW(extended.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            return Readiness::Gone;
        }
        return Readiness::InUse; // sharing/lock violation, or access denied (AV scan)
    }
    BY_HANDLE_FILE_INFORMATION info{};
    const BOOL ok = GetFileInformationByHandle(file, &info);
    CloseHandle(file);
    if (!ok) {
        error = GetLastError();
        return Readiness::InUse;
    }
    out.attributes = info.dwFileAttributes;
    out.size = FileTimeToU64(info.nFileSizeLow, info.nFileSizeHigh);
    out.lastWrite =
        FileTimeToU64(info.ftLastWriteTime.dwLowDateTime, info.ftLastWriteTime.dwHighDateTime);
    out.creation =
        FileTimeToU64(info.ftCreationTime.dwLowDateTime, info.ftCreationTime.dwHighDateTime);
    out.volumeSerial = info.dwVolumeSerialNumber;
    out.fileIndex = FileTimeToU64(info.nFileIndexLow, info.nFileIndexHigh);
    if (out.size != size || out.lastWrite != lastWrite) {
        return Readiness::Changed; // written between the two calls
    }

    // Firefox reserves the final name with an empty placeholder while the
    // data goes into "<name>.part" (D-029). Only an empty file can be such a
    // placeholder, so non-empty files skip the four extra lookups (D-063).
    if (out.size != 0) {
        return Readiness::Ready;
    }
    for (const std::wstring_view suffix : PartialDownloadSuffixes()) {
        std::wstring sibling = extended;
        sibling.append(suffix);
        if (GetFileAttributesW(sibling.c_str()) != INVALID_FILE_ATTRIBUTES) {
            error = ERROR_SHARING_VIOLATION;
            return Readiness::InUse;
        }
    }
    return Readiness::Ready;
}

} // namespace tidy
