// Destination templates (FR-R3) and destination sanity checks (FR-D6).
#pragma once

#include "core/known_folders.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace tidy {

struct TemplateValues {
    const KnownFolders* folders = nullptr;
    std::uint16_t year = 0, month = 0, day = 0; // from the file's last-write time (local)
    std::wstring_view extension;                // lower case, without dot
    std::wstring_view domain;                   // download source (FR-Z1), may be empty
};

// Expands {yyyy} {MM} {dd} {ext} {domain}, the known-folder tokens
// {Downloads} {Desktop} {Documents} {Pictures} {Videos} {Music}, and
// %ENVIRONMENT% variables, then normalizes. Fails (returns false and sets
// *error) on unknown tokens or variables, or a result that is not an
// absolute path. Token values are made safe for file names first.
bool ExpandDestination(std::wstring_view pattern, const TemplateValues& values, std::wstring& out,
                       std::wstring* error = nullptr);

// Fills year/month/day from a FILETIME (converted to local time).
void SetDateFromFileTime(TemplateValues& values, std::uint64_t fileTime);

// FR-D6 checks for one destination folder (already expanded).
struct DestinationCheck {
    bool blocked = false;               // system location: Tidy refuses to use it
    bool insideWatched = false;         // loop risk; allowed, guarded by FR-W7
    bool otherDrive = false;            // moves are copy + delete, slower
    bool readOnly = false;              // exists and has the read-only attribute
    std::vector<std::wstring> messages; // plain-language explanations
};

DestinationCheck CheckDestination(std::wstring_view destination,
                                  const std::vector<std::wstring>& watchedFolders,
                                  const ProtectedLocations& protectedLocations);

// True if both paths are on the same volume (GetVolumePathNameW). Folders
// that do not exist yet are judged by their nearest existing parent.
bool SameVolume(std::wstring_view a, std::wstring_view b);

} // namespace tidy
