#include "tray_app.h"

#include "app_ids.h"
#include "resource.h"
#include "strings.h"

#include "core/log.h"
#include "core/text.h"

#include <commctrl.h>
#include <windowsx.h>

namespace tidy::ui {
namespace {

constexpr wchar_t kTag[] = L"ui";

} // namespace

TrayApp::TrayApp(Engine& engine, bool headless) : engine_(engine), headless_(headless) {}

TrayApp::~TrayApp() {
    if (hwnd_ != nullptr) {
        DestroyWindow(hwnd_);
    }
    if (icon_ != nullptr && ownsIcon_) {
        DestroyIcon(icon_);
    }
}

bool TrayApp::Create() {
    // Explorer broadcasts this registered message to every top-level window
    // when the taskbar is (re)created, for example after explorer.exe restarts.
    taskbarCreatedMsg_ = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &TrayApp::WndProc;
    wc.hInstance = ModuleInstance();
    wc.lpszClassName = kWindowClassName;
    if (RegisterClassExW(&wc) == 0) {
        std::wstring message = L"RegisterClassExW failed, error ";
        AppendDecimal(message, GetLastError());
        LogError(kTag, message);
        return false;
    }

    // A hidden top-level window, not a message-only (HWND_MESSAGE) window:
    // message-only windows receive no broadcasts (so no TaskbarCreated) and
    // FindWindowW cannot see them (so a second launch could not find us).
    // WS_EX_TOOLWINDOW keeps it out of Alt+Tab even if it were ever shown.
    const std::wstring title = LoadStrCopy(IDS_APP_NAME);
    hwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW, kWindowClassName, title.c_str(), WS_POPUP, 0, 0, 0, 0,
                            nullptr, nullptr, ModuleInstance(), this);
    if (hwnd_ == nullptr) {
        std::wstring message = L"CreateWindowExW failed, error ";
        AppendDecimal(message, GetLastError());
        LogError(kTag, message);
        return false;
    }

    // User Interface Privilege Isolation drops messages from lower-integrity
    // processes. If Tidy is ever started elevated, Explorer's broadcast and a
    // normal relaunch must still get through.
    if (taskbarCreatedMsg_ != 0) {
        ChangeWindowMessageFilterEx(hwnd_, taskbarCreatedMsg_, MSGFLT_ALLOW, nullptr);
    }
    ChangeWindowMessageFilterEx(hwnd_, kMsgShowRequest, MSGFLT_ALLOW, nullptr);

    if (headless_) {
        LogInfo(kTag, L"headless mode: no tray icon");
    } else {
        AddTrayIcon();
    }
    return true;
}

int TrayApp::Run() {
    MSG msg{};
    for (;;) {
        // Blocks with zero CPU until a message arrives.
        const BOOL result = GetMessageW(&msg, nullptr, 0, 0);
        if (result == 0) {
            return static_cast<int>(msg.wParam); // WM_QUIT
        }
        if (result == -1) {
            std::wstring message = L"GetMessageW failed, error ";
            AppendDecimal(message, GetLastError());
            LogError(kTag, message);
            return 1;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

LRESULT CALLBACK TrayApp::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    TrayApp* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        self = static_cast<TrayApp*>(create->lpCreateParams);
        self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<TrayApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self == nullptr) {
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    return self->HandleMessage(msg, wParam, lParam);
}

LRESULT TrayApp::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) noexcept {
    if (msg == taskbarCreatedMsg_ && taskbarCreatedMsg_ != 0) {
        // Explorer started or restarted: all notification icons are gone.
        LogInfo(kTag, L"taskbar created");
        if (!headless_) {
            AddTrayIcon();
        }
        return 0;
    }

    switch (msg) {
    case kMsgTrayCallback:
        // NOTIFYICON_VERSION_4: the event is in LOWORD(lParam), the anchor
        // point in screen coordinates is in wParam.
        switch (LOWORD(lParam)) {
        case WM_CONTEXTMENU:
            ShowContextMenu(POINT{GET_X_LPARAM(wParam), GET_Y_LPARAM(wParam)});
            return 0;
        case NIN_SELECT:
        case NIN_KEYSELECT:
            OnShowRequest(L"tray icon");
            return 0;
        default:
            return 0;
        }

    case kMsgShowRequest:
        OnShowRequest(L"another launch");
        return 0;

    case WM_COMMAND:
        if (LOWORD(wParam) == IDM_EXIT) {
            LogInfo(kTag, L"exit requested from the tray menu");
            DestroyWindow(hwnd_);
        }
        return 0;

    case WM_QUERYENDSESSION:
        return TRUE; // never block sign-out or shutdown

    case WM_ENDSESSION:
        if (wParam != FALSE) {
            // The session is ending; the process can be terminated as soon
            // as this message returns. Stop the worker and flush the log now.
            LogInfo(kTag, L"session ending");
            engine_.Stop(2000);
        }
        return 0;

    case WM_DESTROY:
        tray_.Remove();
        PostQuitMessage(0);
        return 0;

    case WM_NCDESTROY: {
        const LRESULT result = DefWindowProcW(hwnd_, msg, wParam, lParam);
        SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
        hwnd_ = nullptr;
        return result;
    }

    default:
        return DefWindowProcW(hwnd_, msg, wParam, lParam);
    }
}

void TrayApp::AddTrayIcon() {
    if (icon_ == nullptr) {
        // LoadIconMetric picks the small-icon size for the current DPI and
        // scales down from the closest larger image in the .ico.
        if (SUCCEEDED(
                LoadIconMetric(ModuleInstance(), MAKEINTRESOURCEW(IDI_TIDY), LIM_SMALL, &icon_))) {
            ownsIcon_ = true;
        } else {
            icon_ = LoadIconW(nullptr, IDI_APPLICATION); // shared; never destroyed
            ownsIcon_ = false;
        }
    }
    if (tray_.Add(hwnd_, kMsgTrayCallback, icon_, LoadStr(IDS_TRAY_TIP))) {
        LogInfo(kTag, tray_.UsingGuid() ? L"tray icon added (GUID identity)"
                                        : L"tray icon added (numeric identity; see DECISIONS.md)");
    } else {
        LogWarn(kTag, L"tray icon not added yet; will retry when the taskbar is created");
    }
}

void TrayApp::ShowContextMenu(POINT anchor) {
    const HMENU menu = CreatePopupMenu();
    if (menu == nullptr) {
        return;
    }
    const std::wstring exitText = LoadStrCopy(IDS_MENU_EXIT);
    AppendMenuW(menu, MF_STRING, IDM_EXIT, exitText.c_str());

    // The menu's owner must be the foreground window, otherwise the menu does
    // not close when the user clicks elsewhere. The user just clicked our
    // icon, so this does not steal focus from anything they are doing.
    SetForegroundWindow(hwnd_);
    const UINT align = GetSystemMetrics(SM_MENUDROPALIGNMENT) != 0
                           ? static_cast<UINT>(TPM_RIGHTALIGN)
                           : static_cast<UINT>(TPM_LEFTALIGN);
    TrackPopupMenuEx(menu, align | TPM_BOTTOMALIGN | TPM_RIGHTBUTTON, anchor.x, anchor.y, hwnd_,
                     nullptr);
    // Documented workaround so the next click on the icon opens the menu again.
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

void TrayApp::OnShowRequest(const wchar_t* source) {
    // The popup arrives in M4. Until then the request is only logged, which is
    // what the single-instance integration test checks for.
    std::wstring message = L"show requested by ";
    message += source;
    if (headless_) {
        message += L" (ignored: headless)";
    }
    LogInfo(kTag, message);
}

} // namespace tidy::ui
