#include "core/watcher.h"

#include "core/path.h"

#include <process.h>

#include <algorithm>
#include <cstddef>

namespace tidy {
namespace {

// Completion keys for control packets. Folder completions use the Folder
// pointer as key, which can never be one of these small values.
constexpr ULONG_PTR kKeyStop = 1;
constexpr ULONG_PTR kKeyAdd = 2;
constexpr ULONG_PTR kKeyRemove = 3;

std::uint64_t Qpc() {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return static_cast<std::uint64_t>(now.QuadPart);
}

std::uint64_t ToU64(const LARGE_INTEGER& value) {
    return static_cast<std::uint64_t>(value.QuadPart);
}

// File systems that do not implement the extended notification class (FAT,
// exFAT, some network redirectors) fail the request with one of these.
bool ExtendedNotSupported(DWORD error) {
    return error == ERROR_INVALID_PARAMETER || error == ERROR_INVALID_FUNCTION ||
           error == ERROR_NOT_SUPPORTED || error == ERROR_INVALID_LEVEL ||
           error == ERROR_CALL_NOT_IMPLEMENTED;
}

} // namespace

struct Watcher::Folder {
    std::uint32_t id = 0;
    std::wstring path;
    bool recursive = false;
    HANDLE dir = INVALID_HANDLE_VALUE;
    OVERLAPPED overlapped{};
    // Two buffers: when a read completes, the next read is issued into the
    // other buffer first and the completed one is decoded afterwards.
    // DWORD elements guarantee the alignment FILE_NOTIFY_INFORMATION needs.
    std::unique_ptr<DWORD[]> buffers[2];
    int active = 0;
    // ReadDirectoryChangesExW with extended information (Windows 10 1709+):
    // each record also carries the file's size, times and attributes. Turned
    // off per folder if its file system does not support it.
    bool extended = true;
    bool pending = false;
    bool closing = false;
    bool counted = false; // included in active_
};

Watcher::Watcher(EventQueue& queue, unsigned long bufferBytes)
    : queue_(queue), bufferBytes_((bufferBytes + 3) & ~3ul) {}

Watcher::~Watcher() {
    Stop();
}

unsigned long Watcher::Start() {
    if (thread_ != nullptr) {
        return ERROR_SUCCESS;
    }
    // One port for every folder; one thread services it.
    port_ = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 1);
    if (port_ == nullptr) {
        return GetLastError();
    }
    const std::uintptr_t handle =
        _beginthreadex(nullptr, 0, &Watcher::ThreadMain, this, 0, &threadId_);
    if (handle == 0) {
        const DWORD error = GetLastError();
        CloseHandle(port_);
        port_ = nullptr;
        return error != ERROR_SUCCESS ? error : ERROR_NOT_ENOUGH_MEMORY;
    }
    thread_ = reinterpret_cast<HANDLE>(handle);
    return ERROR_SUCCESS;
}

void Watcher::Stop() {
    if (thread_ == nullptr) {
        return;
    }
    PostQueuedCompletionStatus(port_, 0, kKeyStop, nullptr);
    if (WaitForSingleObject(thread_, 5000) == WAIT_OBJECT_0) {
        CloseHandle(thread_);
        CloseHandle(port_);
    }
    // On timeout the handles are left open: the thread may still use them.
    thread_ = nullptr;
    port_ = nullptr;
    threadId_ = 0;
}

unsigned long Watcher::Add(const WatchSpec& spec, unsigned long* volumeSerial) {
    if (port_ == nullptr) {
        return ERROR_INVALID_HANDLE;
    }
    const std::wstring extended = ToExtendedPath(spec.path);
    // FILE_LIST_DIRECTORY is the access right ReadDirectoryChangesW needs.
    // BACKUP_SEMANTICS is required to open a directory at all; OVERLAPPED
    // makes the handle asynchronous. Full sharing lets the user rename or
    // delete the folder while Tidy watches it.
    const HANDLE dir =
        CreateFileW(extended.c_str(), FILE_LIST_DIRECTORY,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
    if (dir == INVALID_HANDLE_VALUE) {
        return GetLastError();
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(dir, &info) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        CloseHandle(dir);
        return ERROR_DIRECTORY;
    }
    if (volumeSerial != nullptr) {
        *volumeSerial = info.dwVolumeSerialNumber;
    }

    auto folder = std::make_unique<Folder>();
    folder->id = spec.id;
    folder->path = spec.path;
    folder->recursive = spec.recursive;
    folder->dir = dir;
    const std::size_t units = bufferBytes_ / sizeof(DWORD);
    folder->buffers[0] = std::make_unique<DWORD[]>(units);
    folder->buffers[1] = std::make_unique<DWORD[]>(units);

    // Completions for this handle arrive on our port with the Folder as key.
    if (CreateIoCompletionPort(dir, port_, reinterpret_cast<ULONG_PTR>(folder.get()), 0) ==
        nullptr) {
        const DWORD error = GetLastError();
        CloseHandle(dir);
        return error;
    }
    // The read must be issued by the watcher thread; hand the folder over.
    if (!PostQueuedCompletionStatus(port_, 0, kKeyAdd,
                                    reinterpret_cast<OVERLAPPED*>(folder.get()))) {
        const DWORD error = GetLastError();
        CloseHandle(dir);
        return error;
    }
    folder.release(); // now owned by the watcher thread
    return ERROR_SUCCESS;
}

void Watcher::Remove(std::uint32_t id) {
    if (port_ != nullptr) {
        PostQueuedCompletionStatus(port_, 0, kKeyRemove,
                                   reinterpret_cast<OVERLAPPED*>(static_cast<std::uintptr_t>(id)));
    }
}

unsigned __stdcall Watcher::ThreadMain(void* self) {
    static_cast<Watcher*>(self)->Run();
    return 0;
}

void Watcher::Run() noexcept {
    SetThreadDescription(GetCurrentThread(), L"tidy-watcher");
    bool stopping = false;
    for (;;) {
        DWORD bytes = 0;
        ULONG_PTR key = 0;
        OVERLAPPED* overlapped = nullptr;
        // The only place this thread blocks: zero CPU until a directory read
        // completes or a control packet is posted.
        const BOOL ok = GetQueuedCompletionStatus(port_, &bytes, &key, &overlapped, INFINITE);
        const DWORD error = ok ? ERROR_SUCCESS : GetLastError();
        if (!ok && overlapped == nullptr) {
            break; // the port itself failed
        }

        if (key == kKeyStop) {
            stopping = true;
            for (std::size_t i = folders_.size(); i-- > 0;) {
                Folder* folder = folders_[i];
                folder->closing = true;
                if (folder->pending) {
                    CancelIoEx(folder->dir, &folder->overlapped);
                } else {
                    Destroy(folder);
                }
            }
        } else if (key == kKeyAdd) {
            Folder* folder = reinterpret_cast<Folder*>(overlapped);
            folders_.push_back(folder);
            if (stopping) {
                Destroy(folder);
            } else if (Arm(*folder)) {
                folder->counted = true;
                active_.fetch_add(1);
            } else {
                Fail(*folder, GetLastError());
            }
        } else if (key == kKeyRemove) {
            const auto id =
                static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(overlapped));
            for (Folder* folder : folders_) {
                if (folder->id == id && !folder->closing) {
                    folder->closing = true;
                    if (folder->pending) {
                        CancelIoEx(folder->dir, &folder->overlapped);
                    } else {
                        Destroy(folder);
                    }
                    break;
                }
            }
        } else {
            Folder* folder = reinterpret_cast<Folder*>(key);
            folder->pending = false;
            if (folder->closing) {
                Destroy(folder); // the cancelled read has completed; now it is safe
            } else {
                OnCompletion(*folder, bytes, error);
            }
        }

        if (stopping && folders_.empty()) {
            break;
        }
    }
}

bool Watcher::Arm(Folder& folder) {
    ZeroMemory(&folder.overlapped, sizeof(folder.overlapped));
    DWORD filter =
        FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE;
    if (folder.recursive) {
        filter |= FILE_NOTIFY_CHANGE_DIR_NAME; // FR-W3: only with subfolders
    }
    // Asynchronous: returns at once; the result arrives on the port.
    if (folder.extended) {
        if (ReadDirectoryChangesExW(folder.dir, folder.buffers[folder.active].get(), bufferBytes_,
                                    folder.recursive ? TRUE : FALSE, filter, nullptr,
                                    &folder.overlapped, nullptr,
                                    ReadDirectoryNotifyExtendedInformation)) {
            folder.pending = true;
            return true;
        }
        if (!ExtendedNotSupported(GetLastError())) {
            folder.pending = false;
            return false;
        }
        folder.extended = false; // fall through to the classic call
        ZeroMemory(&folder.overlapped, sizeof(folder.overlapped));
    }
    if (!ReadDirectoryChangesW(folder.dir, folder.buffers[folder.active].get(), bufferBytes_,
                               folder.recursive ? TRUE : FALSE, filter, nullptr, &folder.overlapped,
                               nullptr)) {
        folder.pending = false;
        return false;
    }
    folder.pending = true;
    return true;
}

void Watcher::OnCompletion(Folder& folder, unsigned long bytes, unsigned long error) {
    const std::uint64_t qpc = Qpc();
    if (error == ERROR_NOTIFY_ENUM_DIR || (error == ERROR_SUCCESS && bytes == 0)) {
        // FR-W5: more changes than fit in the buffer; the details are lost.
        queue_.Push(folder.id, EventKind::Overflow, 0, qpc, folder.path, {});
        if (!Arm(folder)) {
            Fail(folder, GetLastError());
        }
        return;
    }
    if (error != ERROR_SUCCESS && folder.extended && ExtendedNotSupported(error)) {
        // The file system rejected the extended class asynchronously: watch
        // this folder with the classic records from now on.
        folder.extended = false;
        if (!Arm(folder)) {
            Fail(folder, GetLastError());
        }
        return;
    }
    if (error != ERROR_SUCCESS) {
        // FR-W6: folder deleted, drive removed, share offline, ...
        Fail(folder, error);
        return;
    }
    const int completed = folder.active;
    folder.active ^= 1;
    const bool rearmed = Arm(folder); // FR-W3: re-arm before decoding
    const DWORD rearmError = rearmed ? ERROR_SUCCESS : GetLastError();
    Decode(folder, folder.buffers[completed].get(), bytes, qpc);
    if (!rearmed) {
        Fail(folder, rearmError);
    }
}

void Watcher::Decode(const Folder& folder, const void* buffer, unsigned long bytes,
                     std::uint64_t qpc) {
    if (folder.extended) {
        DecodeExtended(folder, buffer, bytes, qpc);
        return;
    }
    const auto* base = static_cast<const BYTE*>(buffer);
    std::size_t offset = 0;
    for (;;) {
        if (offset + sizeof(FILE_NOTIFY_INFORMATION) > bytes) {
            return;
        }
        const auto* info = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(base + offset);
        const std::size_t nameUnits = info->FileNameLength / sizeof(wchar_t);
        if (offset + offsetof(FILE_NOTIFY_INFORMATION, FileName) + nameUnits * sizeof(wchar_t) >
            bytes) {
            return;
        }
        switch (info->Action) {
        case FILE_ACTION_ADDED:
        case FILE_ACTION_MODIFIED:
        case FILE_ACTION_RENAMED_NEW_NAME: // FR-W4: browsers rename when done
            queue_.Push(folder.id, EventKind::Candidate, 0, qpc, folder.path,
                        std::wstring_view(info->FileName, nameUnits));
            break;
        default:
            break; // REMOVED and RENAMED_OLD_NAME need no action
        }
        if (info->NextEntryOffset == 0) {
            return;
        }
        offset += info->NextEntryOffset;
    }
}

void Watcher::DecodeExtended(const Folder& folder, const void* buffer, unsigned long bytes,
                             std::uint64_t qpc) {
    const auto* base = static_cast<const BYTE*>(buffer);
    std::size_t offset = 0;
    for (;;) {
        if (offset + sizeof(FILE_NOTIFY_EXTENDED_INFORMATION) > bytes) {
            return;
        }
        const auto* info = reinterpret_cast<const FILE_NOTIFY_EXTENDED_INFORMATION*>(base + offset);
        const std::size_t nameUnits = info->FileNameLength / sizeof(wchar_t);
        if (offset + offsetof(FILE_NOTIFY_EXTENDED_INFORMATION, FileName) +
                nameUnits * sizeof(wchar_t) >
            bytes) {
            return;
        }
        switch (info->Action) {
        case FILE_ACTION_ADDED:
        case FILE_ACTION_MODIFIED:
        case FILE_ACTION_RENAMED_NEW_NAME: {
            EventInfo facts;
            facts.valid = true;
            facts.size = ToU64(info->FileSize);
            facts.lastWrite = ToU64(info->LastModificationTime);
            facts.attributes = info->FileAttributes;
            queue_.Push(folder.id, EventKind::Candidate, 0, qpc, folder.path,
                        std::wstring_view(info->FileName, nameUnits), facts);
            break;
        }
        default:
            break;
        }
        if (info->NextEntryOffset == 0) {
            return;
        }
        offset += info->NextEntryOffset;
    }
}

void Watcher::Fail(Folder& folder, unsigned long error) {
    // Close the handle before reporting: a deleted folder disappears only
    // when its last handle closes, and the worker may react to the event by
    // re-creating or re-opening it.
    const std::uint32_t id = folder.id;
    const std::wstring path = std::move(folder.path);
    Destroy(&folder);
    queue_.Push(id, EventKind::FolderFailed, error, Qpc(), path, {});
}

void Watcher::Destroy(Folder* folder) {
    const auto it = std::find(folders_.begin(), folders_.end(), folder);
    if (it != folders_.end()) {
        folders_.erase(it);
    }
    if (folder->dir != INVALID_HANDLE_VALUE) {
        CloseHandle(folder->dir);
    }
    if (folder->counted) {
        active_.fetch_sub(1);
    }
    delete folder;
}

} // namespace tidy
