#include "core/rules.h"

#include "core/filters.h"
#include "core/text.h"

#include <algorithm>

namespace tidy {
namespace {

constexpr std::uint64_t kFileTimeDay = 24ull * 3600ull * 10000000ull;

bool DomainMatches(std::wstring_view actual, std::wstring_view wanted) {
    // "github.com" matches github.com and any subdomain such as gist.github.com.
    if (EqualsIgnoreCase(actual, wanted)) {
        return true;
    }
    return actual.size() > wanted.size() && actual[actual.size() - wanted.size() - 1] == L'.' &&
           EqualsIgnoreCase(actual.substr(actual.size() - wanted.size()), wanted);
}

bool NameConditions(const CompiledRule& rule, std::wstring_view name, std::wstring_view ext) {
    if (!rule.extensions.empty() &&
        rule.extensions.find(std::wstring(ext)) == rule.extensions.end()) {
        return false;
    }
    if (!rule.namePatterns.empty() &&
        std::none_of(rule.namePatterns.begin(), rule.namePatterns.end(),
                     [&](const std::wstring& p) { return GlobMatch(p, name); })) {
        return false;
    }
    if (rule.regex) {
        try {
            if (!std::regex_search(name.begin(), name.end(), *rule.regex)) {
                return false;
            }
        } catch (const std::regex_error&) {
            return false; // e.g. error_complexity: treat as no match
        }
    }
    return true;
}

} // namespace

std::wstring NormalizeExtension(std::wstring_view extension) {
    while (!extension.empty() &&
           (extension.front() == L'.' || extension.front() == L' ' || extension.front() == L'*')) {
        extension.remove_prefix(1);
    }
    while (!extension.empty() && extension.back() == L' ') {
        extension.remove_suffix(1);
    }
    return ToLowerInvariant(extension);
}

std::shared_ptr<const RuleSet> RuleSet::Compile(const std::vector<Rule>& rules) {
    auto set = std::make_shared<RuleSet>();
    for (std::size_t i = 0; i < rules.size(); ++i) {
        const Rule& rule = rules[i];
        if (!rule.enabled) {
            continue;
        }
        CompiledRule compiled;
        compiled.index = i;
        compiled.name = rule.name;
        compiled.destination = rule.destination;
        for (const std::wstring& ext : rule.extensions) {
            std::wstring normalized = NormalizeExtension(ext);
            if (!normalized.empty()) {
                compiled.extensions.insert(std::move(normalized));
            }
        }
        for (const std::wstring& pattern : rule.namePatterns) {
            if (!pattern.empty()) {
                compiled.namePatterns.push_back(pattern);
            }
        }
        if (!rule.regex.empty()) {
            try {
                compiled.regex = std::make_unique<std::wregex>(
                    rule.regex, std::regex::ECMAScript | std::regex::icase | std::regex::optimize);
            } catch (const std::regex_error&) {
                compiled.valid = false;
                compiled.problem = L"The regular expression is not valid.";
            }
        }
        compiled.minSize = rule.minSizeBytes;
        compiled.maxSize = rule.maxSizeBytes;
        compiled.olderThanDays = rule.olderThanDays;
        for (const std::wstring& domain : rule.sourceDomains) {
            std::wstring d = ToLowerInvariant(domain);
            while (!d.empty() && (d.front() == L'.' || d.front() == L' ')) {
                d.erase(d.begin());
            }
            if (!d.empty()) {
                compiled.domains.push_back(std::move(d));
            }
        }
        const bool hasCondition = !compiled.extensions.empty() || !compiled.namePatterns.empty() ||
                                  compiled.regex || compiled.minSize >= 0 ||
                                  compiled.maxSize >= 0 || compiled.olderThanDays > 0 ||
                                  !compiled.domains.empty();
        if (compiled.valid && !hasCondition) {
            // Safety: a rule without conditions would move every file.
            compiled.valid = false;
            compiled.problem = L"The rule has no conditions, so it would match every file.";
        }
        if (compiled.valid && compiled.destination.empty()) {
            compiled.valid = false;
            compiled.problem = L"The rule has no destination folder.";
        }
        if (compiled.valid && compiled.minSize >= 0 && compiled.maxSize >= 0 &&
            compiled.minSize > compiled.maxSize) {
            compiled.valid = false;
            compiled.problem = L"The minimum size is larger than the maximum size.";
        }
        if (compiled.valid && !compiled.domains.empty()) {
            set->needsSource_ = true;
        }
        set->rules_.push_back(std::move(compiled));
    }
    return set;
}

const CompiledRule* RuleSet::Match(const FileFacts& file, std::uint64_t nowFileTime,
                                   SourceLookup* source) const {
    for (const CompiledRule& rule : rules_) {
        if (!rule.valid || !NameConditions(rule, file.name, file.extension)) {
            continue;
        }
        if (rule.minSize >= 0 && file.size < static_cast<std::uint64_t>(rule.minSize)) {
            continue;
        }
        if (rule.maxSize >= 0 && file.size > static_cast<std::uint64_t>(rule.maxSize)) {
            continue;
        }
        if (rule.olderThanDays > 0) {
            const std::uint64_t age = rule.olderThanDays * kFileTimeDay;
            if (file.lastWrite == 0 || nowFileTime < age || file.lastWrite > nowFileTime - age) {
                continue;
            }
        }
        if (!rule.domains.empty()) {
            // FR-Z2: no Zone.Identifier stream means the condition is false.
            if (source == nullptr) {
                continue;
            }
            const std::vector<std::wstring>& actual = source->Domains();
            const bool any = std::any_of(
                rule.domains.begin(), rule.domains.end(), [&](const std::wstring& wanted) {
                    return std::any_of(actual.begin(), actual.end(), [&](const std::wstring& a) {
                        return DomainMatches(a, wanted);
                    });
                });
            if (!any) {
                continue;
            }
        }
        return &rule;
    }
    return nullptr;
}

NameTest RuleSet::TestName(const CompiledRule& rule, std::wstring_view name) {
    const std::wstring ext = ToLowerInvariant(ExtensionOf(name));
    if (!NameConditions(rule, name, ext)) {
        return NameTest::NoMatch;
    }
    const bool other =
        rule.minSize >= 0 || rule.maxSize >= 0 || rule.olderThanDays > 0 || !rule.domains.empty();
    return other ? NameTest::NeedsFileFacts : NameTest::Matches;
}

std::vector<std::wstring> RuleSet::Problems() const {
    std::vector<std::wstring> problems;
    for (const CompiledRule& rule : rules_) {
        if (!rule.valid) {
            problems.push_back(L"Rule \"" + rule.name + L"\": " + rule.problem);
        }
    }
    return problems;
}

bool RuleSet::CoversExtension(std::wstring_view extension) const {
    const std::wstring ext(extension);
    for (const CompiledRule& rule : rules_) {
        if (rule.valid && rule.extensions.count(ext) != 0) {
            return true;
        }
    }
    return false;
}

} // namespace tidy
