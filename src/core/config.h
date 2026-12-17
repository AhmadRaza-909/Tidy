// config.json: load, validate, migrate, atomic save (SPEC.md section 7).
#pragma once

#include "core/json.h"
#include "core/known_folders.h"
#include "core/settings.h"

#include <string>
#include <vector>

namespace tidy {

struct ConfigLoad {
    Settings settings;
    bool existed = false;               // false: first run (defaults)
    bool recovered = false;             // the file was unreadable and was set aside
    std::wstring setAsidePath;          // where the unreadable file was moved
    std::vector<std::wstring> warnings; // invalid values replaced by defaults, etc.
};

// Missing file: defaults for `folders` with setupComplete = false.
// Unreadable file (not JSON, not an object): renamed to
// "config.json.corrupt-YYYYMMDD-HHMMSS" (never deleted), defaults returned.
// Invalid values fall back to their defaults with a warning; unknown keys
// are kept in Settings::extra / ::extra of each item.
ConfigLoad LoadConfig(const std::wstring& path, const KnownFolders& folders);

// Writes "<path>.tmp", flushes it, then replaces `path` with
// MoveFileExW(MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH), so the
// file on disk is always either the old or the new version.
unsigned long SaveConfig(const std::wstring& path, const Settings& settings);

// Conversions, exposed for tests.
json::Value SettingsToJson(const Settings& settings);
void SettingsFromJson(const json::Value& root, const KnownFolders& folders, Settings& out,
                      std::vector<std::wstring>& warnings);

// Atomic replace of a small file with `bytes` (used by config and stats).
unsigned long WriteFileAtomically(const std::wstring& path, const std::string& bytes);

// Reads a whole file (up to maxBytes). Returns ERROR_SUCCESS or the error.
unsigned long ReadWholeFile(const std::wstring& path, std::string& out,
                            std::size_t maxBytes = 16 * 1024 * 1024);

} // namespace tidy
