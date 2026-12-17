// Smart defaults (FR-D2, FR-D5, FR-D7): the default rule set, default
// settings, and suggestions for file types no rule covers.
#pragma once

#include "core/known_folders.h"
#include "core/settings.h"

#include <string>
#include <string_view>
#include <vector>

namespace tidy {

// The nine rules of FR-D2, in order (Screenshots before Images).
std::vector<Rule> DefaultRules();

// A default rule by name (case-insensitive), for per-rule "Reset to defaults".
bool DefaultRuleNamed(std::wstring_view name, Rule& out);

// Settings for a first run: Downloads watched, Desktop listed but off,
// default rules, cleanup tasks present but disabled. setupComplete is false
// until the user finishes (or skips) the wizard.
Settings DefaultSettings(const KnownFolders& folders);

// Default cleanup tasks (FR-C1 examples), all disabled.
std::vector<CleanupTask> DefaultCleanupTasks();

// FR-D5: destination suggested for a rule covering `extension`, and a
// friendly rule name ("EPUB files").
std::wstring SuggestedDestination(std::wstring_view extension);
std::wstring SuggestedRuleName(std::wstring_view extension);

} // namespace tidy
