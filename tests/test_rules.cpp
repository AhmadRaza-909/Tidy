#include "check.h"

#include "core/defaults.h"
#include "core/rules.h"
#include "core/win.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace tidy;

namespace {

constexpr std::uint64_t kDay = 24ull * 3600ull * 10000000ull;
constexpr std::uint64_t kNow = 133000000000000000ull; // a fixed "now" (FILETIME)

class FakeSource final : public SourceLookup {
  public:
    explicit FakeSource(std::vector<std::wstring> domains) : domains_(std::move(domains)) {}
    const std::vector<std::wstring>& Domains() override {
        ++calls;
        return domains_;
    }
    int calls = 0;

  private:
    std::vector<std::wstring> domains_;
};

const CompiledRule* MatchName(const RuleSet& set, std::wstring_view name, std::uint64_t size = 1000,
                              std::uint64_t lastWrite = kNow, SourceLookup* source = nullptr) {
    const std::wstring ext =
        NormalizeExtension(std::wstring(name.substr(name.find_last_of(L'.') + 1)));
    FileFacts facts;
    facts.name = name;
    facts.extension = name.find(L'.') == std::wstring_view::npos ? std::wstring_view() : ext;
    facts.size = size;
    facts.lastWrite = lastWrite;
    return set.Match(facts, kNow, source);
}

std::wstring MatchedName(const RuleSet& set, std::wstring_view name) {
    const CompiledRule* rule = MatchName(set, name);
    return rule != nullptr ? rule->name : L"(none)";
}

Rule ExtRule(const wchar_t* name, std::vector<std::wstring> exts) {
    Rule r;
    r.name = name;
    r.extensions = std::move(exts);
    r.destination = L"C:\\Sorted";
    return r;
}

} // namespace

TIDY_TEST(Rules_DefaultSetRoutesCommonFiles) {
    const auto set = RuleSet::Compile(DefaultRules());
    CHECK(set->Problems().empty());
    CHECK(MatchedName(*set, L"Screenshot 2026-12-16 at 10.15.00.png") == L"Screenshots");
    CHECK(MatchedName(*set, L"Screen Shot 2026-01-01.JPG") == L"Screenshots");
    CHECK(MatchedName(*set, L"holiday.jpeg") == L"Images");
    CHECK(MatchedName(*set, L"Screenshot notes.pdf") ==
          L"Documents"); // pattern alone is not enough
    CHECK(MatchedName(*set, L"report.PDF") == L"Documents");
    CHECK(MatchedName(*set, L"setup.exe") == L"Installers");
    CHECK(MatchedName(*set, L"backup.tar.gz") == L"Archives");
    CHECK(MatchedName(*set, L"ubuntu.iso") == L"Disk images");
    CHECK(MatchedName(*set, L"clip.webm") == L"Videos");
    CHECK(MatchedName(*set, L"song.flac") == L"Audio");
    CHECK(MatchedName(*set, L"novel.epub") == L"Ebooks");
    CHECK(MatchedName(*set, L"data.parquet") == L"(none)");
    CHECK(MatchedName(*set, L"README") == L"(none)");
    CHECK(set->CoversExtension(L"pdf"));
    CHECK(!set->CoversExtension(L"parquet"));
}

TIDY_TEST(Rules_FirstMatchWinsAndDisabledRulesAreSkipped) {
    std::vector<Rule> rules = {ExtRule(L"A", {L"pdf"}), ExtRule(L"B", {L"pdf", L"txt"})};
    CHECK(MatchedName(*RuleSet::Compile(rules), L"x.pdf") == L"A");
    rules[0].enabled = false;
    CHECK(MatchedName(*RuleSet::Compile(rules), L"x.pdf") == L"B");
    std::swap(rules[0], rules[1]);
    rules[1].enabled = true;
    CHECK(MatchedName(*RuleSet::Compile(rules), L"x.pdf") == L"B");
}

TIDY_TEST(Rules_ExtensionsAreNormalized) {
    const auto set = RuleSet::Compile({ExtRule(L"A", {L".PDF", L" *.Txt "})});
    CHECK(MatchedName(*set, L"a.pdf") == L"A");
    CHECK(MatchedName(*set, L"a.TXT") == L"A");
    CHECK(NormalizeExtension(L" .JPEG") == L"jpeg");
}

TIDY_TEST(Rules_AllConditionsMustHold) {
    Rule r = ExtRule(L"Big old logs", {L"log"});
    r.namePatterns = {L"server-*"};
    r.minSizeBytes = 1000;
    r.maxSizeBytes = 5000;
    r.olderThanDays = 7;
    const auto set = RuleSet::Compile({r});
    const std::uint64_t old = kNow - 8 * kDay;
    CHECK(MatchName(*set, L"server-1.log", 2000, old) != nullptr);
    CHECK(MatchName(*set, L"client-1.log", 2000, old) == nullptr); // pattern
    CHECK(MatchName(*set, L"server-1.txt", 2000, old) == nullptr); // extension
    CHECK(MatchName(*set, L"server-1.log", 999, old) == nullptr);  // too small
    CHECK(MatchName(*set, L"server-1.log", 5001, old) == nullptr); // too big
    CHECK(MatchName(*set, L"server-1.log", 1000, old) != nullptr); // limits are inclusive
    CHECK(MatchName(*set, L"server-1.log", 2000, kNow - 6 * kDay) == nullptr); // too new
}

TIDY_TEST(Rules_RegexIsCompiledOnceAndCaseInsensitive) {
    Rule r;
    r.name = L"Invoices";
    r.regex = L"^invoice[-_ ]\\d{4}";
    r.destination = L"C:\\Invoices";
    const auto set = RuleSet::Compile({r});
    REQUIRE(set->Problems().empty());
    CHECK(MatchedName(*set, L"INVOICE-2026 March.pdf") == L"Invoices");
    CHECK(MatchedName(*set, L"my invoice-2026.pdf") == L"(none)");
}

TIDY_TEST(Rules_ProblemsDisableTheRule) {
    Rule noConditions;
    noConditions.name = L"Everything";
    noConditions.destination = L"C:\\All";
    Rule badRegex = ExtRule(L"Bad regex", {L"pdf"});
    badRegex.regex = L"([unclosed";
    Rule noDestination = ExtRule(L"Nowhere", {L"pdf"});
    noDestination.destination.clear();
    Rule backwards = ExtRule(L"Backwards", {L"pdf"});
    backwards.minSizeBytes = 10;
    backwards.maxSizeBytes = 5;
    const auto set = RuleSet::Compile({noConditions, badRegex, noDestination, backwards});
    CHECK(set->Problems().size() == 4);
    CHECK(MatchedName(*set, L"anything.pdf") == L"(none)");
}

TIDY_TEST(Rules_SourceDomainIsLookedUpOnlyWhenNeeded) {
    Rule fromGithub;
    fromGithub.name = L"GitHub";
    fromGithub.sourceDomains = {L"github.com"};
    fromGithub.destination = L"C:\\Dev";
    const auto set = RuleSet::Compile({ExtRule(L"Docs", {L"pdf"}), fromGithub});
    CHECK(set->NeedsSource());

    FakeSource github({L"objects.githubusercontent.com", L"gist.github.com"});
    CHECK(MatchName(*set, L"a.pdf", 1, kNow, &github)->name == L"Docs");
    CHECK(github.calls == 0); // first rule matched without needing the source
    CHECK(MatchName(*set, L"tool.zip", 1, kNow, &github)->name == L"GitHub");
    CHECK(github.calls == 1);

    FakeSource other({L"notgithub.com"});
    CHECK(MatchName(*set, L"tool.zip", 1, kNow, &other) == nullptr);
    FakeSource none({});
    CHECK(MatchName(*set, L"tool.zip", 1, kNow, &none) == nullptr); // no stream: no match
    CHECK(MatchName(*set, L"tool.zip", 1, kNow, nullptr) == nullptr);
}

TIDY_TEST(Rules_TestNameForTheRuleEditor) {
    Rule r = ExtRule(L"Pdf", {L"pdf"});
    auto set = RuleSet::Compile({r});
    CHECK(RuleSet::TestName(set->Rules()[0], L"x.pdf") == NameTest::Matches);
    CHECK(RuleSet::TestName(set->Rules()[0], L"x.doc") == NameTest::NoMatch);
    r.minSizeBytes = 100;
    set = RuleSet::Compile({r});
    CHECK(RuleSet::TestName(set->Rules()[0], L"x.pdf") == NameTest::NeedsFileFacts);
}

TIDY_TEST(Rules_MatchingIsFast) {
    // FR-R6: well under 1 ms per file with the default rules.
    const auto set = RuleSet::Compile(DefaultRules());
    LARGE_INTEGER f{}, a{}, b{};
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&a);
    int matched = 0;
    for (int i = 0; i < 10000; ++i) {
        matched += MatchName(*set, (i % 2) ? L"Screenshot 1.png" : L"unknown.parquet") ? 1 : 0;
    }
    QueryPerformanceCounter(&b);
    const double perFileUs = static_cast<double>(b.QuadPart - a.QuadPart) * 1e6 /
                             static_cast<double>(f.QuadPart) / 10000.0;
    std::fwprintf(stdout, L"    rule match: %.2f us per file\n", perFileUs);
    CHECK(matched == 5000);
    CHECK(perFileUs < 100.0);
}
