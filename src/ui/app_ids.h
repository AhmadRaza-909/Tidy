// Names and identifiers shared between Tidy instances (and the integration tests).
#pragma once

#include "core/win.h"

namespace tidy::ui {

// Named kernel objects. The "Local\" prefix puts them in the caller's session
// namespace, so every signed-in user (fast user switching, Remote Desktop)
// gets an independent Tidy.
inline constexpr wchar_t kInstanceMutexName[] =
    L"Local\\Tidy.Instance.{DA586DDB-FF34-4D96-AAA9-D43B2D34CBA0}";
inline constexpr wchar_t kReadyEventName[] =
    L"Local\\Tidy.Ready.{DA586DDB-FF34-4D96-AAA9-D43B2D34CBA0}";

// Window class of the hidden top-level window that owns the tray icon. A
// second launch finds the running instance with FindWindowW on this name.
// tests/integration and tools/ scripts use the same string.
inline constexpr wchar_t kWindowClassName[] =
    L"Tidy.TrayWindow.{DA586DDB-FF34-4D96-AAA9-D43B2D34CBA0}";

// Private window messages (WM_APP range; only Tidy's own class receives them).
inline constexpr UINT kMsgTrayCallback = WM_APP + 1; // Shell_NotifyIconW callbacks
inline constexpr UINT kMsgShowRequest = WM_APP + 2;  // posted by a second tidy.exe launch

// Identity of the tray icon, so Windows remembers its position and
// visibility setting across restarts (FR-U1).
// {D0536FBC-44FC-4DCC-B04D-0C78F2EBBAC9}
inline constexpr GUID kTrayIconGuid = {
    0xd0536fbc, 0x44fc, 0x4dcc, {0xb0, 0x4d, 0x0c, 0x78, 0xf2, 0xeb, 0xba, 0xc9}};
inline constexpr UINT kTrayIconId = 1; // fallback identity when the GUID cannot be used

} // namespace tidy::ui
