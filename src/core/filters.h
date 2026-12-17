// Name-only filters, applied before any file I/O (FR-S2, FR-S4, FR-R5).
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace tidy {

// Case-insensitive glob: '*' matches any run (also empty), '?' one character.
bool GlobMatch(std::wstring_view pattern, std::wstring_view text);

// Partial downloads and editor/system scratch files (FR-S2):
// *.crdownload *.part *.partial *.download *.tmp ~$* .~lock* desktop.ini thumbs.db
bool IsTemporaryName(std::wstring_view name);

// *.lnk and *.url (FR-S4).
bool IsShortcutName(std::wstring_view name);

// Suffixes of in-progress downloads. "a.pdf" is still being downloaded while
// "a.pdf.part" (Firefox) or "a.pdf.crdownload" exists next to it.
const std::vector<std::wstring_view>& PartialDownloadSuffixes();

// FR-R5: an exclusion is either a folder path (everything inside it is
// skipped) or a name glob containing '*' or '?'.
class Exclusions {
  public:
    void Set(const std::vector<std::wstring>& entries);
    bool Excludes(std::wstring_view path, std::wstring_view name) const;

  private:
    std::vector<std::wstring> folders_;
    std::vector<std::wstring> patterns_;
};

} // namespace tidy
