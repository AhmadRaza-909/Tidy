// Access to the STRINGTABLE in resources.rc. Every user-visible string lives
// there so the UI can be localized without code changes (SPEC.md 5.4).
#pragma once

#include "core/win.h"

#include <string>
#include <string_view>

namespace tidy::ui {

// The module handle of tidy.exe, without a GetModuleHandle call.
HINSTANCE ModuleInstance();

// Returns a view of string resource `id` (empty if it does not exist). The
// view points into the mapped image, so it is valid for the process lifetime
// but is not null-terminated.
std::wstring_view LoadStr(UINT id);

// Null-terminated copy, for APIs that need a C string.
inline std::wstring LoadStrCopy(UINT id) {
    return std::wstring(LoadStr(id));
}

} // namespace tidy::ui
