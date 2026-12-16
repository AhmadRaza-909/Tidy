#include "tray_app.h"

#include "app_ids.h"
#include "dialogs.h"
#include "resource.h"
#include "strings.h"
#include "ui_util.h"

#include "core/config.h"
#include "core/log.h"
#include "core/path.h"
#include "core/system.h"
#include "core/text.h"

#include <commctrl.h>
#include <dbt.h>

#include <algorithm>
#include <prsht.h>
#include <windowsx.h>

namespace tidy::ui {
namespace {

constexpr wchar_t kTag[] = L"ui";
constexpr int kHotkeyId = 1;
constexpr UINT_PTR kSummaryTimer = 1;
constexpr UINT kSummaryDelayMs = 10000;

enum IconIndex {
    kIconActive = 0,
    kIconPaused = 1,
    kIconAttention = 2
};

} // namespace

void EngineBridge::OnEngineChanged() {
    // Called on the worker thread: post at most one message until handled.
    if (window_ != nullptr && InterlockedExchange(&posted_, 1) == 0) {
        PostMessageW(window_, kMsgEngineChanged, 0, 0);
    }
}

TrayApp::TrayApp(Engine& engine, EngineBridge& bridge, AppConfig config)
    : engine_(engine), bridge_(bridge), config_(std::move(config)) {}

TrayApp::~TrayApp() {
    bridge_.Attach(nullptr);
    if (settings_ != nullptr) {
        DestroyWindow(settings_);
    }
    if (popup_ != nullptr) {
        DestroyWindow(popup_);
    }
    if (hwnd_ != nullptr) {
        DestroyWindow(hwnd_);
    }
    for (HICON& icon : icons_) {
        if (icon != nullptr) {
            DestroyIcon(icon);
        }
    }
}

bool TrayApp::Create() {
    taskbarCreatedMsg_ = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &TrayApp::WndProc;
    wc.hInstance = ModuleInstance();
    wc.lpszClassName = kWindowClassName;
    wc.hIcon = LoadIconW(ModuleInstance(), MAKEINTRESOURCEW(IDI_TIDY));
    if (RegisterClassExW(&wc) == 0) {
        LogError(kTag, L"RegisterClassExW failed");
        return false;
    }
    // A hidden top-level window, not a message-only (HWND_MESSAGE) window:
    // message-only windows receive no broadcasts (TaskbarCreated,
    // WM_DEVICECHANGE) and FindWindowW cannot see them.
    const std::wstring title = LoadStrCopy(IDS_APP_NAME);
    hwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW, kWindowClassName, title.c_str(), WS_POPUP, 0, 0, 0, 0,
                            nullptr, nullptr, ModuleInstance(), this);
    if (hwnd_ == nullptr) {
        LogError(kTag, L"CreateWindowExW failed");
        return false;
    }
    bridge_.Attach(hwnd_);
    // UIPI: let Explorer's broadcast and a normal relaunch reach an elevated Tidy.
    if (taskbarCreatedMsg_ != 0) {
        ChangeWindowMessageFilterEx(hwnd_, taskbarCreatedMsg_, MSGFLT_ALLOW, nullptr);
    }
    ChangeWindowMessageFilterEx(hwnd_, kMsgShowRequest, MSGFLT_ALLOW, nullptr);

    if (config_.headless) {
        LogInfo(kTag, L"headless mode: no tray icon");
        return true;
    }
    if (config_.settings.showTrayIcon) {
        AddTrayIcon();
    }
    RegisterPopupHotkey();
    if (const auto recent = engine_.RecentHistory(1); !recent.empty()) {
        lastNotifiedId_ = recent[0].id;
    }
    if (!config_.settings.setupComplete) {
        PostMessageW(hwnd_, kMsgOpenWizard, 0, 0); // first run (FR-D3)
    }
    return true;
}

int TrayApp::Run() {
    MSG msg{};
    for (;;) {
        const BOOL result = GetMessageW(&msg, nullptr, 0, 0);
        if (result == 0) {
            return static_cast<int>(msg.wParam);
        }
        if (result == -1) {
            return 1;
        }
        // Keyboard navigation for the modeless popup and settings windows.
        if (settings_ != nullptr && PropSheet_IsDialogMessage(settings_, &msg)) {
            if (PropSheet_GetCurrentPageHwnd(settings_) == nullptr) {
                // OK, Cancel or the close box: a modeless sheet is destroyed by its owner.
                const HWND closing = settings_;
                settings_ = nullptr;
                DestroyWindow(closing);
                ReleaseSettingsSheet();
                WindowClosed(closing);
            }
            continue;
        }
        if (popup_ != nullptr && IsDialogMessageW(popup_, &msg)) {
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

LRESULT CALLBACK TrayApp::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    TrayApp* self = nullptr;
    if (msg == WM_NCCREATE) {
        self =
            static_cast<TrayApp*>(reinterpret_cast<const CREATESTRUCTW*>(lParam)->lpCreateParams);
        self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<TrayApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self != nullptr ? self->HandleMessage(msg, wParam, lParam)
                           : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT TrayApp::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) noexcept {
    if (msg == taskbarCreatedMsg_ && taskbarCreatedMsg_ != 0) {
        LogInfo(kTag, L"taskbar created");
        if (!config_.headless && config_.settings.showTrayIcon) {
            AddTrayIcon();
        }
        return 0;
    }
    switch (msg) {
    case kMsgTrayCallback:
        switch (LOWORD(lParam)) {
        case WM_CONTEXTMENU:
            ShowContextMenu(POINT{GET_X_LPARAM(wParam), GET_Y_LPARAM(wParam)});
            return 0;
        case NIN_SELECT:
        case NIN_KEYSELECT:
            TogglePopup();
            return 0;
        default:
            return 0;
        }

    case kMsgShowRequest: // FR-U4: tidy.exe launched again
        LogInfo(kTag, L"show requested by another launch");
        if (!config_.headless) {
            ShowPopup();
        }
        return 0;

    case WM_HOTKEY:
        if (wParam == static_cast<WPARAM>(kHotkeyId)) {
            TogglePopup();
        }
        return 0;

    case kMsgEngineChanged:
        bridge_.Handled();
        Refresh();
        NotifyMoves();
        return 0;

    case kMsgOpenWizard:
        RunWizard();
        return 0;

    case kMsgSaveSettings:
        CommitSettingsSheet(*this);
        return 0;

    case WM_TIMER:
        if (wParam == static_cast<WPARAM>(kSummaryTimer)) {
            KillTimer(hwnd_, kSummaryTimer);
            if (summaryCount_ > 0) {
                std::wstring count;
                AppendDecimal(count, summaryCount_);
                tray_.Notify(LoadStr(IDS_APP_NAME), Format(IDS_MOVED_SUMMARY, {count}));
                summaryCount_ = 0;
            }
        }
        return 0;

    case WM_DEVICECHANGE:
        // FR-W6: a volume arrived; folders on it may be back. Broadcast to all
        // top-level windows, so no registration is needed.
        if (wParam == static_cast<WPARAM>(DBT_DEVICEARRIVAL)) {
            engine_.RetryUnavailableFolders();
        }
        return TRUE;

    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case IDM_EXIT:
            LogInfo(kTag, L"exit requested from the tray menu");
            DestroyWindow(hwnd_);
            break;
        case IDM_OPEN:
            ShowPopup();
            break;
        case IDM_PAUSE30:
            engine_.Pause(30);
            break;
        case IDM_PAUSE60:
            engine_.Pause(60);
            break;
        case IDM_PAUSEOFF:
            engine_.Pause(0);
            break;
        case IDM_RESUME:
            engine_.Resume();
            break;
        case IDM_ORGANIZE:
            OpenOrganize(nullptr);
            break;
        case IDM_SETTINGS:
            OpenSettings(0);
            break;
        case IDM_HIDETRAY:
            HideTrayIcon(nullptr);
            break;
        case IDM_SETUP:
            RunWizard();
            break;
        default:
            break;
        }
        return 0;

    case WM_QUERYENDSESSION:
        return TRUE; // never block sign-out or shutdown

    case WM_ENDSESSION:
        if (wParam != FALSE) {
            LogInfo(kTag, L"session ending");
            engine_.Stop(2000); // flushes history and the log
        }
        return 0;

    case WM_DESTROY:
        quitting_ = true;
        CancelSetupWizard(); // a modal wizard must not keep the process alive
        if (hotkeyRegistered_) {
            UnregisterHotKey(hwnd_, kHotkeyId);
        }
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

HICON TrayApp::StateIcon(int resource) {
    const int index = resource == IDI_TIDY_PAUSED      ? kIconPaused
                      : resource == IDI_TIDY_ATTENTION ? kIconAttention
                                                       : kIconActive;
    if (icons_[index] == nullptr) {
        // LoadIconMetric picks the small-icon size for the current DPI.
        if (FAILED(LoadIconMetric(ModuleInstance(), MAKEINTRESOURCEW(resource), LIM_SMALL,
                                  &icons_[index]))) {
            icons_[index] = nullptr;
        }
    }
    return icons_[index] != nullptr ? icons_[index] : LoadIconW(nullptr, IDI_APPLICATION);
}

void TrayApp::AddTrayIcon() {
    if (tray_.Add(hwnd_, kMsgTrayCallback, StateIcon(IDI_TIDY), LoadStr(IDS_TRAY_TIP))) {
        LogInfo(kTag, tray_.UsingGuid() ? L"tray icon added (GUID identity)"
                                        : L"tray icon added (numeric identity; see DECISIONS.md)");
        UpdateTrayIcon();
    } else {
        LogWarn(kTag, L"tray icon not added yet; will retry when the taskbar is created");
    }
}

void TrayApp::UpdateTrayIcon() {
    if (!tray_.Visible()) {
        return;
    }
    const EngineStatus status = engine_.Status();
    const bool attention = !config_.settings.setupComplete || !status.problems.empty();
    int resource = IDI_TIDY;
    std::wstring tip;
    if (status.paused) {
        resource = IDI_TIDY_PAUSED;
        tip = LoadStrCopy(IDS_TIP_PAUSED);
    } else if (attention) {
        resource = IDI_TIDY_ATTENTION;
        tip = LoadStrCopy(IDS_TIP_ATTENTION);
    } else {
        std::wstring count;
        AppendDecimal(count, status.watching);
        tip = Format(IDS_TIP_ACTIVE, {count});
    }
    tray_.Update(StateIcon(resource), tip);
}

void TrayApp::Refresh() {
    UpdateTrayIcon();
    if (popup_ != nullptr) {
        SendMessageW(popup_, kMsgRefresh, 0, 0);
    }
    if (settings_ != nullptr) {
        const HWND page = PropSheet_GetCurrentPageHwnd(settings_);
        if (page != nullptr) {
            SendMessageW(page, kMsgRefresh, 0, 0);
        }
    }
}

void TrayApp::NotifyMoves() {
    // Runs on every engine change (once per moved file during a burst), so
    // look at the newest entry first and copy more only when it is needed.
    const auto newestOnly = engine_.RecentHistory(1);
    if (newestOnly.empty() || newestOnly[0].id <= lastNotifiedId_) {
        return;
    }
    if (config_.settings.notifications == Notifications::Off || !tray_.Visible()) {
        lastNotifiedId_ = newestOnly[0].id;
        return;
    }
    const auto recent = engine_.RecentHistory(50);
    std::uint64_t fresh = 0;
    const HistoryEntry* newest = nullptr;
    for (const HistoryEntry& e : recent) {
        if (e.id <= lastNotifiedId_) {
            break;
        }
        if (e.kind == HistoryKind::Move && e.state == UndoState::Undoable) {
            ++fresh;
            if (newest == nullptr) {
                newest = &e;
            }
        }
    }
    if (!recent.empty()) {
        lastNotifiedId_ = std::max(lastNotifiedId_, recent[0].id);
    }
    if (fresh == 0 || !tray_.Visible()) {
        return;
    }
    // Notifications are off by default (SPEC.md 5.4).
    if (config_.settings.notifications == Notifications::EachMove && newest != nullptr) {
        tray_.Notify(LoadStr(IDS_APP_NAME),
                     Format(IDS_MOVED_ONE, {FileNameOf(newest->from), ParentOf(newest->to)}));
    } else if (config_.settings.notifications == Notifications::Summary) {
        summaryCount_ += fresh;
        SetTimer(hwnd_, kSummaryTimer, kSummaryDelayMs, nullptr); // one-shot, restarted per batch
    }
}

void TrayApp::ShowContextMenu(POINT anchor) {
    const EngineStatus status = engine_.Status();
    const HMENU menu = CreatePopupMenu();
    const HMENU pause = CreatePopupMenu();
    if (menu == nullptr || pause == nullptr) {
        return;
    }
    auto item = [](HMENU m, UINT id, UINT text, UINT flags = MF_STRING) {
        const std::wstring label = LoadStrCopy(text);
        AppendMenuW(m, flags, id, label.c_str());
    };
    item(menu, IDM_OPEN, IDS_MENU_OPEN);
    SetMenuDefaultItem(menu, IDM_OPEN, FALSE);
    if (!config_.settings.setupComplete) {
        item(menu, IDM_SETUP, IDS_MENU_SETUP);
    }
    if (status.paused) {
        item(menu, IDM_RESUME, IDS_MENU_RESUME);
    } else {
        item(pause, IDM_PAUSE30, IDS_MENU_PAUSE30);
        item(pause, IDM_PAUSE60, IDS_MENU_PAUSE60);
        item(pause, IDM_PAUSEOFF, IDS_MENU_PAUSEOFF);
        const std::wstring label = LoadStrCopy(IDS_MENU_PAUSE);
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(pause), label.c_str());
    }
    item(menu, IDM_ORGANIZE, IDS_MENU_ORGANIZE);
    item(menu, IDM_SETTINGS, IDS_MENU_SETTINGS);
    item(menu, IDM_HIDETRAY, IDS_MENU_HIDETRAY);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    item(menu, IDM_EXIT, IDS_MENU_EXIT);

    // The owner must be the foreground window or the menu does not close
    // when the user clicks elsewhere; the user just clicked our icon.
    SetForegroundWindow(hwnd_);
    const UINT align = GetSystemMetrics(SM_MENUDROPALIGNMENT) != 0
                           ? static_cast<UINT>(TPM_RIGHTALIGN)
                           : static_cast<UINT>(TPM_LEFTALIGN);
    TrackPopupMenuEx(menu, align | TPM_BOTTOMALIGN | TPM_RIGHTBUTTON, anchor.x, anchor.y, hwnd_,
                     nullptr);
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    if (status.paused) {
        DestroyMenu(pause); // not attached to the menu
    }
    DestroyMenu(menu);
}

void TrayApp::RegisterPopupHotkey() {
    if (hotkeyRegistered_) {
        UnregisterHotKey(hwnd_, kHotkeyId);
        hotkeyRegistered_ = false;
    }
    Hotkey hotkey;
    if (config_.settings.hotkey.empty() || !ParseHotkey(config_.settings.hotkey, hotkey)) {
        return;
    }
    // MOD_NOREPEAT: holding the keys down does not toggle the popup repeatedly.
    hotkeyRegistered_ =
        RegisterHotKey(hwnd_, kHotkeyId, hotkey.modifiers | MOD_NOREPEAT, hotkey.key) != FALSE;
    if (!hotkeyRegistered_) {
        LogWarn(kTag, L"the hotkey " + config_.settings.hotkey + L" is used by another program");
    }
}

void TrayApp::ShowPopup() {
    if (popup_ == nullptr) {
        popup_ = CreatePopup(*this);
        if (popup_ == nullptr) {
            return;
        }
        WindowOpened(popup_);
    }
    RECT icon{};
    PositionPopup(popup_, tray_.GetRect(icon) ? &icon : nullptr);
    ShowWindow(popup_, SW_SHOW);
    // User-initiated (click, hotkey or relaunch), so taking the foreground is expected.
    SetForegroundWindow(popup_);
    SendMessageW(popup_, kMsgRefresh, 0, 0);
}

void TrayApp::TogglePopup() {
    if (popup_ != nullptr && IsWindowVisible(popup_)) {
        DestroyWindow(popup_);
        return;
    }
    ShowPopup();
}

void TrayApp::OpenSettings(int page) {
    if (popup_ != nullptr) {
        DestroyWindow(popup_);
    }
    if (settings_ != nullptr) {
        PropSheet_SetCurSel(settings_, nullptr, page);
        SetForegroundWindow(settings_);
        return;
    }
    settings_ = CreateSettingsSheet(*this, page);
    if (settings_ != nullptr) {
        WindowOpened(settings_);
        SetForegroundWindow(settings_);
    }
}

void TrayApp::OpenOrganize(HWND owner) {
    if (popup_ != nullptr) {
        DestroyWindow(popup_);
    }
    const OrganizePlan plan = engine_.PlanExisting(config_.settings);
    WindowOpened(nullptr);
    if (ShowPlanDialog(owner, PlanKind::Organize, plan)) {
        engine_.OrganizeNow(plan.moves);
    }
    WindowClosed(nullptr);
    AfterModal();
}

void TrayApp::OpenApprovals(HWND owner) {
    if (popup_ != nullptr) {
        DestroyWindow(popup_);
    }
    OrganizePlan plan;
    plan.moves = engine_.PendingApprovals();
    WindowOpened(nullptr);
    if (ShowPlanDialog(owner, PlanKind::Approve, plan)) {
        engine_.ApprovePending();
    }
    WindowClosed(nullptr);
    AfterModal();
}

void TrayApp::RunWizard() {
    if (wizardOpen_ || config_.headless) {
        return;
    }
    if (popup_ != nullptr) {
        DestroyWindow(popup_);
    }
    wizardOpen_ = true;
    WindowOpened(nullptr);
    Settings result = config_.settings;
    if (RunSetupWizard(*this, result) && !quitting_) {
        result.setupComplete = true;
        SaveSettings(result, nullptr);
    }
    WindowClosed(nullptr);
    wizardOpen_ = false;
    if (!quitting_) {
        Refresh();
    }
    AfterModal();
}

void TrayApp::AfterModal() {
    // A nested modal loop (wizard, dialog, message box) may have consumed the
    // WM_QUIT posted by WM_DESTROY; post it again so Run() returns.
    if (quitting_) {
        PostQuitMessage(0);
    }
}

void TrayApp::HideTrayIcon(HWND owner) {
    if (!config_.settings.trayHideExplained) {
        // FR-U4: a one-time explanation of how to get Tidy back.
        const std::wstring text = Format(IDS_HIDE_EXPLAIN, {config_.settings.hotkey});
        const std::wstring title = LoadStrCopy(IDS_APP_NAME);
        const int answer =
            MessageBoxW(owner, text.c_str(), title.c_str(), MB_OKCANCEL | MB_ICONINFORMATION);
        AfterModal();
        if (answer != IDOK || quitting_) {
            return;
        }
    }
    Settings next = config_.settings;
    next.showTrayIcon = false;
    next.trayHideExplained = true;
    SaveSettings(next, owner);
}

void TrayApp::RestoreTrayIcon() {
    Settings next = config_.settings;
    next.showTrayIcon = true;
    SaveSettings(next, nullptr);
}

bool TrayApp::SaveSettings(const Settings& settings, HWND owner) {
    const Settings previous = config_.settings;
    config_.settings = settings;
    if (!config_.configPath.empty()) {
        if (const unsigned long error = SaveConfig(config_.configPath, settings);
            error != ERROR_SUCCESS) {
            ShowError(owner, FriendlyError(error), error);
        }
    }
    engine_.ApplySettings(settings); // hot reload, applied between files
    ApplyUiSettings(previous);
    Refresh();
    return true;
}

void TrayApp::ApplyUiSettings(const Settings& previous) {
    const Settings& now = config_.settings;
    if (now.showTrayIcon && !tray_.Visible() && !config_.headless) {
        AddTrayIcon();
    } else if (!now.showTrayIcon && tray_.Visible()) {
        tray_.Remove();
    }
    if (now.hotkey != previous.hotkey) {
        RegisterPopupHotkey();
    }
    // Only an explicit change touches the registry (never on startup), so
    // tests and portable copies do not register themselves.
    if (now.startWithWindows != previous.startWithWindows ||
        (now.setupComplete && !previous.setupComplete)) {
        const unsigned long error =
            SetAutoStart(now.startWithWindows, AutoStartCommand(config_.portable));
        if (error != ERROR_SUCCESS) {
            LogWarn(kTag, L"could not change 'start with Windows': " + FriendlyError(error));
        }
    }
}

void TrayApp::WindowOpened(HWND) {
    if (openWindows_++ == 0) {
        engine_.SetEfficiencyMode(false); // keep the UI responsive
    }
}

void TrayApp::WindowClosed(HWND window) {
    if (window != nullptr && window == popup_) {
        popup_ = nullptr;
    }
    if (openWindows_ > 0 && --openWindows_ == 0) {
        engine_.SetEfficiencyMode(true);
        // FR-U3: give the pages of destroyed windows back to the system.
        SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1),
                                 static_cast<SIZE_T>(-1));
    }
}

} // namespace tidy::ui
