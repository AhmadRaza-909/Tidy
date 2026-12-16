// Helpers for tests that touch the real file system.
#pragma once

#include "core/path.h"
#include "core/paths.h"
#include "core/text.h"
#include "core/win.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace tidytest {

// A fresh, uniquely named folder under %TEMP%, removed (with the files and
// empty subfolders directly inside it) when the object goes out of scope.
class TempDir {
  public:
    TempDir() {
        wchar_t base[MAX_PATH + 1] = {};
        const DWORD length = GetTempPathW(MAX_PATH + 1, base);
        static LONG counter = 0;
        path_.assign(base, length);
        path_ += L"tidy-test-";
        tidy::AppendDecimal(path_, GetCurrentProcessId());
        path_ += L'-';
        tidy::AppendDecimal(path_, GetTickCount64());
        path_ += L'-';
        tidy::AppendDecimal(path_, static_cast<std::uint64_t>(InterlockedIncrement(&counter)));
        CreateDirectoryW(path_.c_str(), nullptr);
    }

    ~TempDir() {
        WIN32_FIND_DATAW data{};
        const std::wstring pattern = tidy::JoinPath(path_, L"*");
        const HANDLE find = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data,
                                             FindExSearchNameMatch, nullptr, 0);
        if (find != INVALID_HANDLE_VALUE) {
            do {
                const std::wstring_view name = data.cFileName;
                if (name == L"." || name == L"..") {
                    continue;
                }
                const std::wstring full = tidy::JoinPath(path_, name);
                if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                    RemoveDirectoryW(full.c_str());
                } else {
                    DeleteFileW(full.c_str());
                }
            } while (FindNextFileW(find, &data));
            FindClose(find);
        }
        RemoveDirectoryW(path_.c_str());
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    const std::wstring& Path() const { return path_; }

    // Deletes a folder and everything below it (test cleanup; long-path safe).
    static void RemoveTree(const std::wstring& dir) {
        const std::wstring extended = tidy::ToExtendedPath(dir);
        WIN32_FIND_DATAW data{};
        const HANDLE find = FindFirstFileExW((extended + L"\\*").c_str(), FindExInfoBasic, &data,
                                             FindExSearchNameMatch, nullptr, 0);
        if (find != INVALID_HANDLE_VALUE) {
            do {
                const std::wstring_view name = data.cFileName;
                if (name == L"." || name == L"..") {
                    continue;
                }
                const std::wstring child = dir + L"\\" + std::wstring(name);
                if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                    RemoveTree(child);
                } else {
                    const std::wstring childExtended = tidy::ToExtendedPath(child);
                    SetFileAttributesW(childExtended.c_str(), FILE_ATTRIBUTE_NORMAL);
                    DeleteFileW(childExtended.c_str());
                }
            } while (FindNextFileW(find, &data));
            FindClose(find);
        }
        RemoveDirectoryW(extended.c_str());
    }
    std::wstring File(std::wstring_view name) const { return tidy::JoinPath(path_, name); }

  private:
    std::wstring path_;
};

inline bool Exists(const std::wstring& path) {
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

inline std::uint64_t FileSize(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) {
        return 0;
    }
    return (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
}

// Reads a whole file, sharing it with any writer (the logger keeps its file open).
inline std::string ReadAll(const std::wstring& path) {
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return {};
    }
    std::string content;
    char buffer[16384];
    DWORD read = 0;
    while (ReadFile(file, buffer, static_cast<DWORD>(sizeof(buffer)), &read, nullptr) && read > 0) {
        content.append(buffer, read);
    }
    CloseHandle(file);
    return content;
}

inline std::size_t CountOccurrences(std::string_view haystack, std::string_view needle) {
    std::size_t count = 0;
    for (std::size_t pos = haystack.find(needle); pos != std::string_view::npos;
         pos = haystack.find(needle, pos + needle.size())) {
        ++count;
    }
    return count;
}

inline bool Contains(std::string_view haystack, std::string_view needle) {
    return haystack.find(needle) != std::string_view::npos;
}

} // namespace tidytest
