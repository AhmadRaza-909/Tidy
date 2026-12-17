// Dry runs over existing files: the first-run preview counts (FR-D3) and
// "Organize existing files" (FR-D4). Nothing here moves anything.
#pragma once

#include "core/filters.h"
#include "core/known_folders.h"
#include "core/rules.h"
#include "core/settings.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace tidy {

struct PlannedMove {
    std::wstring source;
    std::wstring destinationDir;
    std::wstring rule;
    std::uint64_t size = 0;
};

struct OrganizePlan {
    std::vector<PlannedMove> moves;
    std::vector<std::pair<std::wstring, std::uint32_t>> perRule; // rule name -> files, rule order
    std::map<std::wstring, std::uint32_t> unmatchedByExtension;  // for suggestions
    std::uint64_t filesScanned = 0;
    std::uint64_t bytes = 0;            // total size of the planned moves
    bool truncated = false;             // stopped at maxFiles
    std::vector<std::wstring> problems; // destinations that could not be resolved
};

// Lists what the rules would do with the files currently in `folders`
// (enabled ones). Skips what the live pipeline skips: temporary names,
// shortcuts (if configured), exclusions, hidden/system files, reparse
// points, protected destinations and files already in place.
OrganizePlan PlanOrganize(const Settings& settings, const RuleSet& rules,
                          const KnownFolders& knownFolders,
                          const ProtectedLocations& protectedLocations,
                          std::size_t maxFiles = 20000);

// "Found 142 Documents, 37 Images and 9 Installers" for the wizard.
std::wstring DescribePlan(const OrganizePlan& plan);

} // namespace tidy
