#include "core/mover.h"

#include "core/path.h"
#include "core/paths.h"
#include "core/text.h"
#include "core/win.h"

#include <cstring>
#include <memory>

namespace tidy {
namespace {

constexpr std::uint32_t kMaxAlternatives = 9999;

struct CopyContext {
    const volatile long* cancel = nullptr;
    std::uint64_t expectedSize = 0;
    bool sizeMismatch = false;
};

// Called by the copy engine after each chunk. Returning PROGRESS_CANCEL
// aborts the copy, deletes the partial destination and keeps the source.
DWORD CALLBACK CopyProgress(LARGE_INTEGER, LARGE_INTEGER, LARGE_INTEGER streamSize,
                            LARGE_INTEGER streamTransferred, DWORD streamNumber, DWORD, HANDLE,
                            HANDLE, LPVOID data) {
    auto* context = static_cast<CopyContext*>(data);
    if (context->cancel != nullptr && *context->cancel != 0) {
        return PROGRESS_CANCEL;
    }
    // Stream 1 is the file's main data stream (others: alternate data
    // streams such as Zone.Identifier). FR-M4: verify before the source goes.
    if (streamNumber == 1 && streamTransferred.QuadPart == streamSize.QuadPart &&
        static_cast<std::uint64_t>(streamSize.QuadPart) != context->expectedSize) {
        context->sizeMismatch = true;
        return PROGRESS_CANCEL;
    }
    return PROGRESS_CONTINUE;
}

bool Exists(const std::wstring& path) {
    return GetFileAttributesW(ToExtendedPath(path).c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::uint64_t SizeOf(const std::wstring& path, bool& ok) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    ok = GetFileAttributesExW(ToExtendedPath(path).c_str(), GetFileExInfoStandard, &data) != FALSE;
    return ok ? FileTimeToU64(data.nFileSizeLow, data.nFileSizeHigh) : 0;
}

std::uint64_t ElapsedUs(const LARGE_INTEGER& start) {
    LARGE_INTEGER now{};
    LARGE_INTEGER frequency{};
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    return static_cast<std::uint64_t>(now.QuadPart - start.QuadPart) * 1000000u /
           static_cast<std::uint64_t>(frequency.QuadPart);
}

bool IsDestinationError(unsigned long error) {
    switch (error) {
    case ERROR_ACCESS_DENIED:
    case ERROR_DISK_FULL:
    case ERROR_HANDLE_DISK_FULL:
    case ERROR_FILENAME_EXCED_RANGE:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_NAME:
    case ERROR_DIRECTORY:
    case ERROR_WRITE_PROTECT:
    case ERROR_NOT_READY:
    case ERROR_BAD_NETPATH:
    case ERROR_NETNAME_DELETED:
        return true;
    default:
        return false;
    }
}

} // namespace

std::wstring ConflictName(std::wstring_view name, std::uint32_t n, ConflictStyle style) {
    const std::wstring_view ext = ExtensionOf(name);
    const std::wstring_view stem =
        ext.empty() ? name : name.substr(0, name.size() - ext.size() - 1);
    std::wstring out(stem);
    switch (style) {
    case ConflictStyle::Numbered:
        out += L" (";
        AppendDecimal(out, n);
        out += L')';
        break;
    case ConflictStyle::Duplicate:
    case ConflictStyle::Restored:
        out += style == ConflictStyle::Duplicate ? L" (duplicate" : L" (restored";
        if (n > 1) {
            out += L' ';
            AppendDecimal(out, n);
        }
        out += L')';
        break;
    }
    if (!ext.empty()) {
        out += L'.';
        out += ext;
    }
    return out;
}

unsigned long CreateDirectoryTree(const std::wstring& dir) {
    const std::wstring extended = ToExtendedPath(dir);
    const DWORD attributes = GetFileAttributesW(extended.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES) {
        return (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ? ERROR_SUCCESS : ERROR_DIRECTORY;
    }
    const std::wstring_view parent = ParentOf(dir);
    if (!parent.empty() && parent.size() < dir.size()) {
        const unsigned long error = CreateDirectoryTree(std::wstring(parent));
        if (error != ERROR_SUCCESS) {
            return error;
        }
    }
    if (CreateDirectoryW(extended.c_str(), nullptr)) {
        return ERROR_SUCCESS;
    }
    const DWORD error = GetLastError();
    return error == ERROR_ALREADY_EXISTS ? ERROR_SUCCESS : error;
}

bool FilesIdentical(const std::wstring& a, const std::wstring& b) {
    const DWORD share = FILE_SHARE_READ;
    const HANDLE fa = CreateFileW(ToExtendedPath(a).c_str(), GENERIC_READ, share, nullptr,
                                  OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (fa == INVALID_HANDLE_VALUE) {
        return false;
    }
    const HANDLE fb = CreateFileW(ToExtendedPath(b).c_str(), GENERIC_READ, share, nullptr,
                                  OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (fb == INVALID_HANDLE_VALUE) {
        CloseHandle(fa);
        return false;
    }
    LARGE_INTEGER sa{};
    LARGE_INTEGER sb{};
    bool same = GetFileSizeEx(fa, &sa) && GetFileSizeEx(fb, &sb) && sa.QuadPart == sb.QuadPart;
    constexpr DWORD kChunk = 64 * 1024;
    auto bufferA = std::make_unique<char[]>(kChunk);
    auto bufferB = std::make_unique<char[]>(kChunk);
    while (same) {
        DWORD ra = 0;
        DWORD rb = 0;
        if (!ReadFile(fa, bufferA.get(), kChunk, &ra, nullptr) ||
            !ReadFile(fb, bufferB.get(), kChunk, &rb, nullptr) || ra != rb) {
            same = false;
            break;
        }
        if (ra == 0) {
            break; // both at end
        }
        same = std::memcmp(bufferA.get(), bufferB.get(), ra) == 0;
    }
    CloseHandle(fa);
    CloseHandle(fb);
    return same;
}

MoveResult MoveFileSafely(const MoveRequest& request) {
    MoveResult result;
    LARGE_INTEGER start{};
    QueryPerformanceCounter(&start);

    // The destination folder is created only when a move reports that it is
    // missing (ERROR_PATH_NOT_FOUND), and target names are not checked
    // beforehand: without MOVEFILE_REPLACE_EXISTING an existing name makes
    // the move itself fail, which is the real guard anyway. Each pre-check
    // would cost one more path lookup per file.
    bool createdFolder = false;
    // Try a rename first. Across volumes MoveFileExW without
    // MOVEFILE_COPY_ALLOWED fails with ERROR_NOT_SAME_DEVICE and changes
    // nothing; only then is the file copied. This costs one failed call for
    // cross-volume moves instead of resolving both volume paths
    // (GetVolumePathNameW walks every path component) for every move, and
    // it also catches mount points and junctions inside the destination.
    bool sameVolume = true;
    const std::wstring sourceExtended = ToExtendedPath(request.source);

    ConflictStyle style = request.style;
    const std::wstring first = JoinPath(request.destinationDir, request.name);
    if (request.duplicates != DuplicateHandling::Keep && Exists(first)) {
        bool ok = false;
        const std::uint64_t existingSize = SizeOf(first, ok);
        if (ok && existingSize == request.expectedSize && FilesIdentical(request.source, first)) {
            if (request.duplicates == DuplicateHandling::Skip) {
                result.outcome = MoveOutcome::SkippedDuplicate;
                result.finalPath = first;
                result.elapsedUs = ElapsedUs(start);
                return result;
            }
            style = ConflictStyle::Duplicate;
        }
    }

    // n == 0 tries the name itself; a duplicate never keeps the plain name
    // because the identical file already has it.
    for (std::uint32_t n = style == ConflictStyle::Duplicate ? 1u : 0u; n <= kMaxAlternatives;
         ++n) {
        const std::wstring target =
            n == 0 ? first : JoinPath(request.destinationDir, ConflictName(request.name, n, style));
        const std::wstring targetExtended = ToExtendedPath(target);
        BOOL moved = FALSE;
        CopyContext context;
        context.cancel = request.cancel;
        context.expectedSize = request.expectedSize;
        if (sameVolume) {
            // No MOVEFILE_REPLACE_EXISTING: an existing target makes this fail.
            moved = MoveFileExW(sourceExtended.c_str(), targetExtended.c_str(), 0);
        } else {
            moved =
                MoveFileWithProgressW(sourceExtended.c_str(), targetExtended.c_str(), &CopyProgress,
                                      &context, MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH);
        }
        if (moved) {
            result.outcome = MoveOutcome::Moved;
            result.finalPath = target;
            if (!sameVolume) {
                bool ok = false;
                const std::uint64_t size = SizeOf(target, ok);
                result.verifyFailed = !ok || size != request.expectedSize;
            }
            result.elapsedUs = ElapsedUs(start);
            return result;
        }
        const DWORD error = GetLastError();
        if (error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS) {
            continue; // the name is taken: try the next alternative
        }
        if (error == ERROR_PATH_NOT_FOUND && !createdFolder) {
            createdFolder = true;
            if (const unsigned long folderError = CreateDirectoryTree(request.destinationDir);
                folderError != ERROR_SUCCESS) {
                result.error = folderError;
                result.destinationProblem = true;
                result.elapsedUs = ElapsedUs(start);
                return result;
            }
            --n; // same name again, now that the folder exists
            continue;
        }
        if (error == ERROR_NOT_SAME_DEVICE && sameVolume) {
            sameVolume = false; // another volume: copy + delete with the same name
            result.crossVolume = true;
            --n;
            continue;
        }
        result.error = context.sizeMismatch ? ERROR_FILE_INVALID : error;
        result.destinationProblem = IsDestinationError(error);
        result.elapsedUs = ElapsedUs(start);
        return result;
    }
    result.error = ERROR_FILE_EXISTS;
    result.elapsedUs = ElapsedUs(start);
    return result;
}

} // namespace tidy
