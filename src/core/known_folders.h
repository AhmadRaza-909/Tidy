// Known folders (FR-D1) and protected locations (SPEC.md section 9).
#pragma once

#include <string>
#include <string_view>

namespace tidy {

// The user's shell folders, resolved with SHGetKnownFolderPath, which
// follows folder redirection (OneDrive "Known Folder Move", Group Policy).
// Tests construct one directly to simulate redirected folders.
struct KnownFolders {
    std::wstring downloads;
    std::wstring desktop;
    std::wstring documents;
    std::wstring pictures;
    std::wstring videos;
    std::wstring music;

    static KnownFolders FromSystem();

    // Token name without braces ("Documents"), case-insensitive. nullptr if
    // unknown or not resolved.
    const std::wstring* Find(std::wstring_view name) const;
};

// Folders Tidy refuses to watch or move into: the Windows folder, every
// Program Files folder (and everything inside them), and the ProgramData
// folder itself.
class ProtectedLocations {
  public:
    static ProtectedLocations FromSystem();
    void AddTree(std::wstring path);  // the folder and everything inside it
    void AddExact(std::wstring path); // only the folder itself
    bool IsProtected(std::wstring_view path) const;

  private:
    std::wstring trees_[8];
    std::wstring exact_[4];
    int treeCount_ = 0;
    int exactCount_ = 0;
};

} // namespace tidy
