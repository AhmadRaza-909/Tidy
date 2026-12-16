#include "core/scan.h"

#include "core/path.h"
#include "core/win.h"

#include <string>

namespace tidy {
namespace {

constexpr int kMaxDepth = 64;

// Returns false if the callback asked to stop.
bool Walk(const std::wstring& folder, bool recursive, int depth, ScanCallback callback,
          void* context, unsigned long* topError) {
    std::wstring pattern = ToExtendedPath(folder);
    if (pattern.empty() || pattern.back() != L'\\') {
        pattern.push_back(L'\\');
    }
    pattern.push_back(L'*');
    WIN32_FIND_DATAW data{};
    // FindExInfoBasic skips the 8.3 short name; LARGE_FETCH asks the file
    // system for bigger batches per call.
    const HANDLE find = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data,
                                         FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (find == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        if (topError != nullptr && error != ERROR_FILE_NOT_FOUND) {
            *topError = error;
        }
        return true;
    }
    std::wstring path;
    bool keepGoing = true;
    do {
        const std::wstring_view name = data.cFileName;
        if (name == L"." || name == L"..") {
            continue;
        }
        path.assign(folder);
        if (!path.empty() && path.back() != L'\\') {
            path.push_back(L'\\');
        }
        path.append(name);
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            if (recursive && depth < kMaxDepth &&
                (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0) {
                keepGoing = Walk(path, true, depth + 1, callback, context, nullptr);
            }
            continue;
        }
        ScannedFile file;
        file.path = path;
        file.name = name;
        file.attributes = data.dwFileAttributes;
        file.size = FileTimeToU64(data.nFileSizeLow, data.nFileSizeHigh);
        file.creationTime =
            FileTimeToU64(data.ftCreationTime.dwLowDateTime, data.ftCreationTime.dwHighDateTime);
        file.lastWriteTime =
            FileTimeToU64(data.ftLastWriteTime.dwLowDateTime, data.ftLastWriteTime.dwHighDateTime);
        keepGoing = callback(context, file);
    } while (keepGoing && FindNextFileW(find, &data));
    FindClose(find);
    return keepGoing;
}

} // namespace

unsigned long ForEachFileRaw(std::wstring_view folder, bool recursive, ScanCallback callback,
                             void* context) {
    unsigned long error = ERROR_SUCCESS;
    Walk(std::wstring(folder), recursive, 0, callback, context, &error);
    return error;
}

} // namespace tidy
