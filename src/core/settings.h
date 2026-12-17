// Everything the user can configure (SPEC.md sections 4 and 5). Plain data:
// config.cpp loads and saves it; the engine consumes a copy.
#pragma once

#include "core/json.h"

#include <cstdint>
#include <string>
#include <vector>

namespace tidy {

// FR-M2: what to do when a file with the same name and identical content
// already exists at the destination.
enum class DuplicateHandling : std::uint8_t {
    Keep,   // do not compare; move with a numbered name, "a (1).pdf" (default)
    Rename, // compare; identical content is moved as "a (duplicate).pdf"
    Skip,   // compare; identical content stays where it is
};

enum class Notifications : std::uint8_t {
    Off,
    Summary,
    EachMove
};

struct WatchedFolder {
    std::wstring path;
    bool enabled = true;
    bool recursive = false; // FR-W2
    json::Value extra;      // unknown keys, preserved on save
};

struct Rule {
    std::wstring name;
    bool enabled = true;
    std::vector<std::wstring> extensions;   // lower case, without the dot
    std::vector<std::wstring> namePatterns; // globs on the file name; any may match
    std::wstring regex;                     // optional, on the file name, case-insensitive
    std::int64_t minSizeBytes = -1;         // -1: no limit
    std::int64_t maxSizeBytes = -1;
    std::uint32_t olderThanDays = 0;         // 0: no age condition
    std::vector<std::wstring> sourceDomains; // FR-Z2; matched against Zone.Identifier
    std::wstring destination;                // template, FR-R3
    json::Value extra;
};

struct CleanupTask {
    std::wstring name;
    bool enabled = false; // FR-C: opt-in
    std::wstring folder;  // may use %VARIABLES% and {KnownFolder} tokens
    std::wstring pattern = L"*";
    std::uint32_t minAgeDays = 30;
    bool recursive = false;
    bool permanent = false;        // only honoured for the user's %TEMP% folder (FR-C2)
    bool previewConfirmed = false; // FR-C3: no unattended run before a preview was accepted
    json::Value extra;
};

struct Settings {
    static constexpr int kCurrentVersion = 1;

    int version = kCurrentVersion;
    bool setupComplete = false; // nothing is moved until the first-run wizard finished
    std::vector<WatchedFolder> folders;
    std::vector<Rule> rules;
    std::vector<std::wstring> exclusions; // folders, or name globs such as "*.iso"
    std::uint32_t quietPeriodMs = 1500;   // FR-S1
    bool skipShortcuts = true;            // FR-S4
    DuplicateHandling duplicates = DuplicateHandling::Keep;
    bool askBeforeMoving = false;
    Notifications notifications = Notifications::Off;
    bool showTrayIcon = true;
    bool trayHideExplained = false; // FR-U4 one-time explanation shown
    bool startWithWindows = true;
    std::wstring hotkey = L"Ctrl+Alt+T";
    std::uint32_t historyLimit = 1000;     // FR-H4
    std::uint32_t suggestionThreshold = 5; // FR-D5
    std::vector<std::wstring> dismissedSuggestions;
    std::vector<CleanupTask> cleanup;
    json::Value extra; // unknown top-level keys
};

} // namespace tidy
