#include "core/known_folders.h"

#include "core/path.h"
#include "core/text.h"
#include "core/win.h"

#include <knownfolders.h>
#include <shlobj.h>

namespace tidy {
namespace {

std::wstring Resolve(REFKNOWNFOLDERID id) {
    PWSTR raw = nullptr;
    std::wstring path;
    // KF_FLAG_DONT_VERIFY: return the path even if the folder does not exist
    // yet (a fresh profile may not have Music); Tidy creates folders on demand.
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, nullptr, &raw)) && raw != nullptr) {
        path = NormalizeFolderPath(raw);
    }
    CoTaskMemFree(raw);
    return path;
}

} // namespace

KnownFolders KnownFolders::FromSystem() {
    KnownFolders folders;
    folders.downloads = Resolve(FOLDERID_Downloads);
    folders.desktop = Resolve(FOLDERID_Desktop);
    folders.documents = Resolve(FOLDERID_Documents);
    folders.pictures = Resolve(FOLDERID_Pictures);
    folders.videos = Resolve(FOLDERID_Videos);
    folders.music = Resolve(FOLDERID_Music);
    return folders;
}

const std::wstring* KnownFolders::Find(std::wstring_view name) const {
    const std::wstring* result = nullptr;
    if (EqualsIgnoreCase(name, L"Downloads")) {
        result = &downloads;
    } else if (EqualsIgnoreCase(name, L"Desktop")) {
        result = &desktop;
    } else if (EqualsIgnoreCase(name, L"Documents")) {
        result = &documents;
    } else if (EqualsIgnoreCase(name, L"Pictures")) {
        result = &pictures;
    } else if (EqualsIgnoreCase(name, L"Videos")) {
        result = &videos;
    } else if (EqualsIgnoreCase(name, L"Music")) {
        result = &music;
    }
    return result != nullptr && !result->empty() ? result : nullptr;
}

ProtectedLocations ProtectedLocations::FromSystem() {
    ProtectedLocations locations;
    locations.AddTree(Resolve(FOLDERID_Windows));
    locations.AddTree(Resolve(FOLDERID_ProgramFiles));
    locations.AddTree(Resolve(FOLDERID_ProgramFilesX86));
    locations.AddTree(Resolve(FOLDERID_ProgramFilesX64));
    locations.AddExact(Resolve(FOLDERID_ProgramData));
    return locations;
}

void ProtectedLocations::AddTree(std::wstring path) {
    path = NormalizeFolderPath(path);
    if (!path.empty() && treeCount_ < 8) {
        trees_[treeCount_++] = std::move(path);
    }
}

void ProtectedLocations::AddExact(std::wstring path) {
    path = NormalizeFolderPath(path);
    if (!path.empty() && exactCount_ < 4) {
        exact_[exactCount_++] = std::move(path);
    }
}

bool ProtectedLocations::IsProtected(std::wstring_view path) const {
    for (int i = 0; i < treeCount_; ++i) {
        if (IsSameOrInside(path, trees_[i])) {
            return true;
        }
    }
    for (int i = 0; i < exactCount_; ++i) {
        if (EqualsIgnoreCase(path, exact_[i])) {
            return true;
        }
    }
    return false;
}

} // namespace tidy
