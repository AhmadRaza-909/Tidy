// Popup (SPEC.md 5.2): status line, Pause/Resume, the last five moves with
// Undo and Show in folder, a rule suggestion or approval banner, and buttons
// for settings and "Organize existing files".
#include "dialogs.h"

#include "resource.h"
#include "strings.h"
#include "tray_app.h"
#include "ui_util.h"

#include "core/defaults.h"
#include "core/path.h"
#include "core/text.h"

#include <vector>

namespace tidy::ui {
namespace {

struct PopupState {
    TrayApp* app = nullptr;
    std::vector<HistoryEntry> recent;
};

PopupState* State(HWND dialog) {
    return reinterpret_cast<PopupState*>(GetWindowLongPtrW(dialog, DWLP_USER));
}

void Fill(HWND dialog, PopupState& state) {
    TrayApp& app = *state.app;
    const Settings& settings = app.settings();
    const EngineStatus status = app.engine().Status();

    std::wstring watching;
    AppendDecimal(watching, status.watching);
    std::wstring today;
    AppendDecimal(today, status.movedToday);
    std::wstring line;
    if (!settings.setupComplete) {
        line = LoadStrCopy(IDS_STATUS_SETUP);
    } else if (status.paused) {
        line = status.pausedUntil != 0
                   ? Format(IDS_STATUS_PAUSED_UNTIL, {FormatTime(status.pausedUntil), today})
                   : Format(IDS_STATUS_PAUSED, {L"", today});
    } else if (status.watching == 0 && status.unavailable == 0) {
        line = LoadStrCopy(IDS_STATUS_NOFOLDERS);
    } else {
        line = Format(IDS_STATUS_WATCHING, {watching, today});
    }
    SetItemText(dialog, IDC_POPUP_STATUS, line);
    SetItemText(dialog, IDC_POPUP_PROBLEM,
                status.problems.empty() ? std::wstring() : status.problems[0]);

    ShowItem(dialog, IDC_POPUP_SETUP, !settings.setupComplete);
    ShowItem(dialog, IDC_POPUP_PAUSE, settings.setupComplete);
    SetItemText(dialog, IDC_POPUP_PAUSE, LoadStr(status.paused ? IDS_RESUME : IDS_PAUSE));

    state.recent.clear();
    for (const HistoryEntry& e : app.engine().RecentHistory(20)) {
        if (e.kind == HistoryKind::Move && state.recent.size() < 5) {
            state.recent.push_back(e);
        }
    }
    ShowItem(dialog, IDC_POPUP_NONE, state.recent.empty());
    for (int i = 0; i < 5; ++i) {
        const bool used = static_cast<std::size_t>(i) < state.recent.size();
        ShowItem(dialog, IDC_RECENT1 + i, used);
        ShowItem(dialog, IDC_UNDO1 + i, used);
        ShowItem(dialog, IDC_SHOW1 + i, used);
        if (!used) {
            continue;
        }
        const HistoryEntry& e = state.recent[static_cast<std::size_t>(i)];
        const bool undone = e.state == UndoState::Undone;
        const std::wstring where = undone ? e.restoredTo : e.to;
        SetItemText(dialog, IDC_RECENT1 + i,
                    Format(IDS_RECENT_ROW, {FileNameOf(e.from), FileNameOf(ParentOf(where))}));
        EnableItem(dialog, IDC_UNDO1 + i, e.state == UndoState::Undoable);
    }

    // One banner at a time: approvals first, then a rule suggestion (FR-D5).
    const bool approvals = status.pendingApprovals > 0;
    std::wstring count;
    AppendDecimal(count, status.pendingApprovals);
    SetItemText(dialog, IDC_APPROVE_TEXT,
                approvals ? Format(IDS_APPROVALS, {count}) : std::wstring());
    ShowItem(dialog, IDC_APPROVE_TEXT, approvals);
    ShowItem(dialog, IDC_APPROVE_REVIEW, approvals);
    const auto suggestion = approvals ? std::nullopt : app.engine().CurrentSuggestion();
    if (suggestion) {
        std::wstring files;
        AppendDecimal(files, suggestion->count);
        SetItemText(dialog, IDC_SUGGEST_TEXT,
                    Format(IDS_SUGGESTION, {files, suggestion->extension}));
    }
    ShowItem(dialog, IDC_SUGGEST_TEXT, suggestion.has_value());
    ShowItem(dialog, IDC_SUGGEST_ACCEPT, suggestion.has_value());
    ShowItem(dialog, IDC_SUGGEST_DISMISS, suggestion.has_value());

    ShowItem(dialog, IDC_POPUP_SHOWTRAY, !settings.showTrayIcon);
}

void AcceptSuggestion(TrayApp& app, HWND dialog) {
    const auto suggestion = app.engine().CurrentSuggestion();
    if (!suggestion) {
        return;
    }
    Rule rule;
    rule.name = SuggestedRuleName(suggestion->extension);
    rule.extensions = {suggestion->extension};
    rule.destination = SuggestedDestination(suggestion->extension);
    Settings next = app.settings();
    next.rules.push_back(rule);
    // "One-click accept": the rule goes in pre-filled; it can be edited later.
    app.SaveSettings(next, dialog);
    app.engine().DismissSuggestion(suggestion->extension);
}

void DismissSuggestion(TrayApp& app, HWND dialog) {
    const auto suggestion = app.engine().CurrentSuggestion();
    if (!suggestion) {
        return;
    }
    Settings next = app.settings();
    next.dismissedSuggestions.push_back(suggestion->extension);
    app.SaveSettings(next, dialog);
    app.engine().DismissSuggestion(suggestion->extension);
}

INT_PTR CALLBACK PopupProc(HWND dialog, UINT msg, WPARAM wParam, LPARAM lParam) {
    PopupState* state = State(dialog);
    switch (msg) {
    case WM_INITDIALOG:
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        ApplyTitleBarTheme(dialog);
        return TRUE;

    case kMsgRefresh:
        if (state != nullptr) {
            Fill(dialog, *state);
        }
        return TRUE;

    case WM_ACTIVATE:
        // Closes when focus is lost (FR-U2). Destroying frees its memory.
        if (LOWORD(wParam) == WA_INACTIVE) {
            DestroyWindow(dialog);
        }
        return FALSE;

    case WM_COMMAND: {
        if (state == nullptr) {
            return FALSE;
        }
        TrayApp& app = *state->app;
        const int id = LOWORD(wParam);
        if (id == IDCANCEL) { // Esc
            DestroyWindow(dialog);
            return TRUE;
        }
        if (id >= IDC_UNDO1 && id < IDC_UNDO1 + 5) {
            const auto index = static_cast<std::size_t>(id - IDC_UNDO1);
            if (index < state->recent.size()) {
                app.engine().Undo(state->recent[index].id);
            }
            return TRUE;
        }
        if (id >= IDC_SHOW1 && id < IDC_SHOW1 + 5) {
            const auto index = static_cast<std::size_t>(id - IDC_SHOW1);
            if (index < state->recent.size()) {
                const HistoryEntry& e = state->recent[index];
                ShowInFolder(e.state == UndoState::Undone ? e.restoredTo : e.to);
            }
            return TRUE;
        }
        switch (id) {
        case IDC_POPUP_PAUSE:
            if (app.engine().Status().paused) {
                app.engine().Resume();
            } else {
                app.engine().Pause(0);
            }
            return TRUE;
        case IDC_POPUP_SETTINGS:
            app.OpenSettings(0); // closes the popup
            return TRUE;
        case IDC_POPUP_ORGANIZE:
            app.OpenOrganize(nullptr);
            return TRUE;
        case IDC_POPUP_SETUP:
            DestroyWindow(dialog);
            app.RunWizard();
            return TRUE;
        case IDC_POPUP_SHOWTRAY:
            app.RestoreTrayIcon();
            return TRUE;
        case IDC_APPROVE_REVIEW:
            app.OpenApprovals(nullptr);
            return TRUE;
        case IDC_SUGGEST_ACCEPT:
            AcceptSuggestion(app, dialog);
            return TRUE;
        case IDC_SUGGEST_DISMISS:
            DismissSuggestion(app, dialog);
            return TRUE;
        default:
            return FALSE;
        }
    }

    case WM_DESTROY:
        if (state != nullptr) {
            TrayApp* app = state->app;
            SetWindowLongPtrW(dialog, DWLP_USER, 0);
            delete state;
            app->WindowClosed(dialog);
        }
        return FALSE;

    default:
        return FALSE;
    }
}

} // namespace

HWND CreatePopup(TrayApp& app) {
    auto* state = new PopupState{&app, {}};
    const HWND popup =
        CreateDialogParamW(ModuleInstance(), MAKEINTRESOURCEW(IDD_POPUP), app.Window(), &PopupProc,
                           reinterpret_cast<LPARAM>(state));
    if (popup == nullptr) {
        delete state;
    }
    return popup;
}

void PositionPopup(HWND popup, const RECT* trayIcon) {
    RECT window{};
    GetWindowRect(popup, &window);
    SIZE size{window.right - window.left, window.bottom - window.top};
    POINT anchor{};
    RECT exclude{};
    if (trayIcon != nullptr) {
        anchor =
            POINT{(trayIcon->left + trayIcon->right) / 2, (trayIcon->top + trayIcon->bottom) / 2};
        exclude = *trayIcon;
    } else {
        // Hidden icon: bottom-right of the work area under the mouse.
        POINT cursor{};
        GetCursorPos(&cursor);
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST), &info);
        anchor = POINT{info.rcWork.right, info.rcWork.bottom};
        exclude = RECT{anchor.x, anchor.y, anchor.x, anchor.y};
    }
    RECT placed{};
    // Places the window next to the anchor, flipping as needed to stay on
    // screen and off the taskbar (the same logic Windows uses for menus).
    if (CalculatePopupWindowPosition(&anchor, &size,
                                     TPM_RIGHTALIGN | TPM_BOTTOMALIGN | TPM_VERTICAL | TPM_WORKAREA,
                                     &exclude, &placed)) {
        SetWindowPos(popup, HWND_TOPMOST, placed.left, placed.top, 0, 0,
                     SWP_NOSIZE | SWP_NOACTIVATE);
    }
}

} // namespace tidy::ui
