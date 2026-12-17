#include "core/organize.h"

#include "core/destination.h"
#include "core/path.h"
#include "core/scan.h"
#include "core/source_info.h"
#include "core/text.h"
#include "core/win.h"

#include <algorithm>

namespace tidy {
namespace {

std::uint64_t NowFileTime() {
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    return FileTimeToU64(ft.dwLowDateTime, ft.dwHighDateTime);
}

} // namespace

OrganizePlan PlanOrganize(const Settings& settings, const RuleSet& rules,
                          const KnownFolders& knownFolders,
                          const ProtectedLocations& protectedLocations, std::size_t maxFiles) {
    OrganizePlan plan;
    Exclusions exclusions;
    exclusions.Set(settings.exclusions);
    std::vector<std::uint32_t> counts(rules.Rules().size(), 0);
    const std::uint64_t now = NowFileTime();
    constexpr DWORD kSkip =
        FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_REPARSE_POINT;

    for (const WatchedFolder& folder : settings.folders) {
        if (!folder.enabled || plan.truncated) {
            continue;
        }
        const std::wstring root = NormalizeFolderPath(folder.path);
        if (root.empty() || protectedLocations.IsProtected(root)) {
            continue;
        }
        ForEachFile(root, folder.recursive, [&](const ScannedFile& file) {
            if (plan.filesScanned >= maxFiles) {
                plan.truncated = true;
                return false;
            }
            ++plan.filesScanned;
            if ((file.attributes & kSkip) != 0 || IsTemporaryName(file.name) ||
                (settings.skipShortcuts && IsShortcutName(file.name)) ||
                exclusions.Excludes(file.path, file.name)) {
                return true;
            }
            const std::wstring extension = ToLowerInvariant(ExtensionOf(file.name));
            FileFacts facts;
            facts.name = file.name;
            facts.extension = extension;
            facts.size = file.size;
            facts.lastWrite = file.lastWriteTime;
            ZoneLookup source{std::wstring(file.path)};
            const CompiledRule* rule = rules.Match(facts, now, &source);
            if (rule == nullptr) {
                if (!extension.empty()) {
                    ++plan.unmatchedByExtension[extension];
                }
                return true;
            }
            TemplateValues values;
            values.folders = &knownFolders;
            SetDateFromFileTime(values, file.lastWriteTime);
            values.extension = extension;
            std::wstring domain;
            if (rule->destination.find(L"{domain}") != std::wstring::npos) {
                domain = source.PrimaryDomain();
            }
            values.domain = domain;
            std::wstring destination;
            std::wstring problem;
            if (!ExpandDestination(rule->destination, values, destination, &problem)) {
                const std::wstring text = L"Rule \"" + rule->name + L"\": " + problem;
                if (std::find(plan.problems.begin(), plan.problems.end(), text) ==
                    plan.problems.end()) {
                    plan.problems.push_back(text);
                }
                return true;
            }
            if (protectedLocations.IsProtected(destination) ||
                EqualsIgnoreCase(destination, ParentOf(file.path))) {
                return true;
            }
            const std::size_t ruleIndex = static_cast<std::size_t>(rule - rules.Rules().data());
            ++counts[ruleIndex];
            plan.bytes += file.size;
            plan.moves.push_back(
                PlannedMove{std::wstring(file.path), destination, rule->name, file.size});
            return true;
        });
    }
    for (std::size_t i = 0; i < counts.size(); ++i) {
        if (counts[i] > 0) {
            plan.perRule.emplace_back(rules.Rules()[i].name, counts[i]);
        }
    }
    return plan;
}

std::wstring DescribePlan(const OrganizePlan& plan) {
    if (plan.perRule.empty()) {
        return L"No files to organize were found.";
    }
    std::wstring text = L"Found ";
    for (std::size_t i = 0; i < plan.perRule.size(); ++i) {
        if (i > 0) {
            text += i + 1 == plan.perRule.size() ? L" and " : L", ";
        }
        AppendDecimal(text, plan.perRule[i].second);
        text += L' ';
        text += plan.perRule[i].first;
    }
    text += plan.truncated ? L" (first files only)." : L".";
    return text;
}

} // namespace tidy
