// Rules engine (FR-R1, FR-R2, FR-R6): compiled once when settings change,
// then matched against each file in well under a millisecond.
#pragma once

#include "core/path.h"
#include "core/settings.h"

#include <cstdint>
#include <memory>
#include <regex>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace tidy {

struct FileFacts {
    std::wstring_view name;
    std::wstring_view extension; // lower case, without dot
    std::uint64_t size = 0;
    std::uint64_t lastWrite = 0; // FILETIME
};

// Supplies the download-source domains (Zone.Identifier, FR-Z1) only when a
// rule asks for them, because reading the stream costs a file open.
class SourceLookup {
  public:
    virtual ~SourceLookup() = default;
    // Domains the file was downloaded from (host and referrer), lower case.
    virtual const std::vector<std::wstring>& Domains() = 0;
};

struct CompiledRule {
    std::size_t index = 0; // position in Settings::rules
    std::wstring name;
    std::wstring destination;
    bool valid = true;
    std::wstring problem; // why it is invalid (shown in the UI)

    std::unordered_set<std::wstring> extensions; // lower case
    std::vector<std::wstring> namePatterns;
    std::unique_ptr<std::wregex> regex;
    std::int64_t minSize = -1;
    std::int64_t maxSize = -1;
    std::uint32_t olderThanDays = 0;
    std::vector<std::wstring> domains; // lower case
};

enum class NameTest {
    Matches,
    NoMatch,
    NeedsFileFacts
};

class RuleSet {
  public:
    // Compiles the enabled rules in order. Problems (no conditions, bad
    // regex, empty destination) disable the rule and are reported.
    static std::shared_ptr<const RuleSet> Compile(const std::vector<Rule>& rules);

    // First enabled, valid rule whose conditions all hold (first match wins).
    const CompiledRule* Match(const FileFacts& file, std::uint64_t nowFileTime,
                              SourceLookup* source) const;

    // For the rule editor's "Test with a file name": evaluates only the name
    // conditions (extension, pattern, regex) of rule `rule`.
    static NameTest TestName(const CompiledRule& rule, std::wstring_view name);

    const std::vector<CompiledRule>& Rules() const { return rules_; }
    std::vector<std::wstring> Problems() const;
    bool NeedsSource() const { return needsSource_; }
    // True if any enabled rule lists this extension (suggestions, FR-D5).
    bool CoversExtension(std::wstring_view extension) const;

  private:
    std::vector<CompiledRule> rules_;
    bool needsSource_ = false;
};

// Lower-cases and strips dots/spaces: " .PDF" -> "pdf".
std::wstring NormalizeExtension(std::wstring_view extension);

} // namespace tidy
