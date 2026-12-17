#include "core/cleanup.h"

#include "core/destination.h"
#include "core/filters.h"
#include "core/path.h"
#include "core/scan.h"
#include "core/text.h"
#include "core/win.h"

#include <shellapi.h> // FOF_* flags (excluded by WIN32_LEAN_AND_MEAN)
#include <shlobj.h>
#include <shobjidl.h>

namespace tidy {
namespace {

constexpr std::uint64_t kDay = 24ull * 3600ull * 10000000ull;

// Refuses any delete the shell would not send to the Recycle Bin.
class RecycleOnlySink final : public IFileOperationProgressSink {
  public:
    bool refused = false;
    bool recycled = false;

    // IUnknown (stack object: reference counting is a formality)
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (riid == IID_IUnknown || riid == __uuidof(IFileOperationProgressSink)) {
            *out = static_cast<IFileOperationProgressSink*>(this);
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }

    HRESULT STDMETHODCALLTYPE PreDeleteItem(DWORD flags, IShellItem*) override {
        // Without this flag the item would be destroyed, not recycled.
        if ((flags & TSF_DELETE_RECYCLE_IF_POSSIBLE) == 0) {
            refused = true;
            return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PostDeleteItem(DWORD, IShellItem*, HRESULT result,
                                             IShellItem* newlyCreated) override {
        recycled = SUCCEEDED(result) && newlyCreated != nullptr;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE StartOperations() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE FinishOperations(HRESULT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PreRenameItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PostRenameItem(DWORD, IShellItem*, LPCWSTR, HRESULT,
                                             IShellItem*) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PreMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PostMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT,
                                           IShellItem*) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PreCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PostCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT,
                                           IShellItem*) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PreNewItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT,
                                          IShellItem*) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE UpdateProgress(UINT, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ResetTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PauseTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ResumeTimer() override { return S_OK; }
};

bool StillQualifies(const CleanupItem& item) {
    // FR-C3: skip files in use; also skip files changed since the preview.
    const std::wstring extended = ToExtendedPath(item.path);
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(extended.c_str(), GetFileExInfoStandard, &data) ||
        FileTimeToU64(data.nFileSizeLow, data.nFileSizeHigh) != item.size ||
        FileTimeToU64(data.ftLastWriteTime.dwLowDateTime, data.ftLastWriteTime.dwHighDateTime) !=
            item.lastWrite) {
        return false;
    }
    const HANDLE file = CreateFileW(extended.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    CloseHandle(file);
    return true;
}

bool Recycle(const std::wstring& path) {
    IShellItem* item = nullptr;
    if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item)))) {
        return false;
    }
    IFileOperation* operation = nullptr;
    bool recycled = false;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&operation)))) {
        // FOF_NO_UI: no dialogs, no confirmations. FOFX_RECYCLEONDELETE: to
        // the Recycle Bin. One operation per file, because refusing one
        // item cancels everything after it in the same operation.
        operation->SetOperationFlags(FOF_NO_UI | FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE);
        RecycleOnlySink sink;
        DWORD cookie = 0;
        if (SUCCEEDED(operation->Advise(&sink, &cookie)) &&
            SUCCEEDED(operation->DeleteItem(item, nullptr))) {
            operation->PerformOperations();
            recycled = sink.recycled && !sink.refused;
            operation->Unadvise(cookie);
        }
        operation->Release();
    }
    item->Release();
    return recycled;
}

} // namespace

bool IsTempFolder(const std::wstring& folder) {
    wchar_t temp[MAX_PATH + 2] = {};
    const DWORD length = GetTempPathW(MAX_PATH + 1, temp);
    if (length == 0) {
        return false;
    }
    const std::wstring a = NormalizeFolderPath(std::wstring(temp, length));
    const std::wstring b = NormalizeFolderPath(folder);
    if (a.empty() || b.empty()) {
        return false;
    }
    if (EqualsIgnoreCase(a, b)) {
        return true;
    }
    // %TEMP% may use the 8.3 form (C:\Users\RUNNER~1\...): compare long names.
    wchar_t longA[1024] = {};
    wchar_t longB[1024] = {};
    return GetLongPathNameW(a.c_str(), longA, 1024) != 0 &&
           GetLongPathNameW(b.c_str(), longB, 1024) != 0 && EqualsIgnoreCase(longA, longB);
}

CleanupPreview PreviewCleanup(const CleanupTask& task, const KnownFolders& folders,
                              const ProtectedLocations& protectedLocations,
                              std::uint64_t nowFileTime, std::size_t maxItems) {
    CleanupPreview preview;
    TemplateValues values;
    values.folders = &folders;
    SetDateFromFileTime(values, nowFileTime);
    std::wstring problem;
    if (!ExpandDestination(task.folder, values, preview.folder, &problem)) {
        preview.problem = problem;
        return preview;
    }
    if (protectedLocations.IsProtected(preview.folder)) {
        preview.problem = L"Tidy never cleans up Windows system folders.";
        return preview;
    }
    const std::wstring root = ToExtendedPath(preview.folder);
    const DWORD rootAttributes = GetFileAttributesW(root.c_str());
    if (rootAttributes == INVALID_FILE_ATTRIBUTES ||
        (rootAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        preview.problem = L"The folder does not exist.";
        return preview;
    }
    preview.permanent = task.permanent && IsTempFolder(preview.folder);
    const std::uint64_t age = static_cast<std::uint64_t>(task.minAgeDays) * kDay;
    const std::uint64_t cutoff = nowFileTime > age ? nowFileTime - age : 0;
    const std::wstring pattern = task.pattern.empty() ? L"*" : task.pattern;
    constexpr DWORD kSkip = FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_REPARSE_POINT;
    ForEachFile(preview.folder, task.recursive, [&](const ScannedFile& file) {
        if (preview.items.size() >= maxItems) {
            return false;
        }
        if ((file.attributes & kSkip) != 0 || file.lastWriteTime == 0 ||
            file.lastWriteTime > cutoff || !GlobMatch(pattern, file.name) ||
            EqualsIgnoreCase(file.name, L"desktop.ini")) {
            return true;
        }
        preview.items.push_back(
            CleanupItem{std::wstring(file.path), file.size, file.lastWriteTime});
        preview.bytes += file.size;
        return true;
    });
    return preview;
}

CleanupResult RunCleanup(const CleanupPreview& preview, const volatile long* cancel,
                         const std::function<void(const CleanupItem&, bool)>& onRemoved) {
    CleanupResult result;
    if (!preview.problem.empty()) {
        return result;
    }
    // IFileOperation is an apartment-threaded COM object.
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    for (const CleanupItem& item : preview.items) {
        if (cancel != nullptr && *cancel != 0) {
            break;
        }
        if (!StillQualifies(item)) {
            ++result.skipped;
            continue;
        }
        bool removed = false;
        if (preview.permanent) {
            // Explicit opt-in, temporary folder only (FR-C2).
            removed = DeleteFileW(ToExtendedPath(item.path).c_str()) != FALSE;
            result.deleted += removed ? 1u : 0u;
        } else if (SUCCEEDED(init) || init == RPC_E_CHANGED_MODE) {
            removed = Recycle(item.path);
            result.recycled += removed ? 1u : 0u;
        }
        if (removed) {
            result.bytes += item.size;
            if (onRemoved) {
                onRemoved(item, preview.permanent);
            }
        } else {
            ++result.skipped;
        }
    }
    if (SUCCEEDED(init)) {
        CoUninitialize();
    }
    return result;
}

} // namespace tidy
