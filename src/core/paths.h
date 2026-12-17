// Locations of tidy.exe and Tidy's data folder (SPEC.md section 7).
#pragma once

#include "core/win.h"

#include <string>
#include <string_view>

namespace tidy {

// Folder that contains the running executable, without a trailing backslash.
// Empty if it cannot be determined.
std::wstring ExecutableDirectory();

// Folder for config.json, history.jsonl, stats.json and the log:
//   portable == true  -> the folder that contains tidy.exe
//   portable == false -> %APPDATA%\Tidy, resolved with SHGetKnownFolderPath
//                        (never a hard-coded C:\Users\... path)
// Only computes the path; nothing is created. Empty on failure.
std::wstring DataDirectory(bool portable);

// Creates `dir` if it does not exist yet (one level: the parent must exist).
// Returns ERROR_SUCCESS (0) or a Win32 error code. A file with the same name
// yields ERROR_FILE_EXISTS.
unsigned long EnsureDirectory(const std::wstring& dir);

// Joins a folder and a name with exactly one backslash between them.
std::wstring JoinPath(std::wstring_view dir, std::wstring_view name);

// Gives I/O on `file` normal priority even when the calling thread is in
// background mode (very low I/O priority). Used for Tidy's own small files
// (log, history, config, stats): in background mode every appending
// WriteFile otherwise waits about 1.5 ms (DECISIONS.md D-066). User files
// keep the worker's very low priority.
void UseNormalIoPriority(HANDLE file);

} // namespace tidy
