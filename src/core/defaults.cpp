#include "core/defaults.h"

#include "core/path.h"
#include "core/text.h"

namespace tidy {
namespace {

Rule MakeRule(const wchar_t* name, std::vector<std::wstring> extensions, const wchar_t* destination,
              std::vector<std::wstring> patterns = {}) {
    Rule rule;
    rule.name = name;
    rule.enabled = true;
    rule.extensions = std::move(extensions);
    rule.namePatterns = std::move(patterns);
    rule.destination = destination;
    return rule;
}

} // namespace

std::vector<Rule> DefaultRules() {
    const std::vector<std::wstring> images = {L"jpg",  L"jpeg", L"png", L"gif", L"webp",
                                              L"heic", L"bmp",  L"svg", L"tiff"};
    std::vector<Rule> rules;
    rules.push_back(MakeRule(L"Screenshots", images, L"{Pictures}\\Screenshots\\{yyyy}-{MM}",
                             {L"Screenshot*", L"Screen Shot*"}));
    rules.push_back(MakeRule(L"Images", images, L"{Pictures}\\Downloaded Images"));
    rules.push_back(MakeRule(L"Documents",
                             {L"pdf", L"doc", L"docx", L"ppt", L"pptx", L"xls", L"xlsx", L"txt",
                              L"rtf", L"odt", L"csv", L"md"},
                             L"{Documents}\\Downloaded Documents"));
    rules.push_back(MakeRule(L"Installers", {L"exe", L"msi", L"msix", L"appx", L"msp"},
                             L"{Downloads}\\Installers"));
    rules.push_back(MakeRule(L"Archives", {L"zip", L"rar", L"7z", L"tar", L"gz", L"bz2", L"xz"},
                             L"{Downloads}\\Archives"));
    rules.push_back(
        MakeRule(L"Disk images", {L"iso", L"img", L"vhd", L"vhdx"}, L"{Downloads}\\Disk Images"));
    rules.push_back(MakeRule(L"Videos", {L"mp4", L"mkv", L"avi", L"mov", L"webm", L"wmv"},
                             L"{Videos}\\Downloaded Videos"));
    rules.push_back(MakeRule(L"Audio", {L"mp3", L"wav", L"flac", L"m4a", L"aac", L"ogg"},
                             L"{Music}\\Downloaded Audio"));
    rules.push_back(MakeRule(L"Ebooks", {L"epub", L"mobi", L"azw3"}, L"{Documents}\\Ebooks"));
    return rules;
}

bool DefaultRuleNamed(std::wstring_view name, Rule& out) {
    for (Rule& rule : DefaultRules()) {
        if (EqualsIgnoreCase(rule.name, name)) {
            out = std::move(rule);
            return true;
        }
    }
    return false;
}

std::vector<CleanupTask> DefaultCleanupTasks() {
    std::vector<CleanupTask> tasks;
    CleanupTask temp;
    temp.name = L"Old temporary files";
    temp.folder = L"%TEMP%";
    temp.pattern = L"*";
    temp.minAgeDays = 7;
    temp.recursive = true;
    tasks.push_back(temp);

    CleanupTask installers;
    installers.name = L"Old installers";
    installers.folder = L"{Downloads}\\Installers";
    installers.pattern = L"*";
    installers.minAgeDays = 30;
    tasks.push_back(installers);
    return tasks;
}

Settings DefaultSettings(const KnownFolders& folders) {
    Settings settings;
    WatchedFolder downloads;
    downloads.path = folders.downloads;
    downloads.enabled = true;
    WatchedFolder desktop;
    desktop.path = folders.desktop;
    desktop.enabled = false; // FR-W1: moving desktop items surprises people
    if (!downloads.path.empty()) {
        settings.folders.push_back(downloads);
    }
    if (!desktop.path.empty()) {
        settings.folders.push_back(desktop);
    }
    settings.rules = DefaultRules();
    settings.cleanup = DefaultCleanupTasks();
    return settings;
}

std::wstring SuggestedDestination(std::wstring_view extension) {
    // Stays inside Downloads: same volume (instant), easy to find, and the
    // user can change it in the rule editor.
    return L"{Downloads}\\" + SuggestedRuleName(extension);
}

std::wstring SuggestedRuleName(std::wstring_view extension) {
    std::wstring name = ToUpperInvariant(extension);
    name += L" files";
    return name;
}

} // namespace tidy
