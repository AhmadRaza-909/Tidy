// First-run wizard (FR-D3): (1) folders, (2) suggested rules with a live
// preview count from a one-time scan, (3) startup behavior. "Skip, use
// defaults" finishes at once. Nothing is moved until it is finished.
#include "dialogs.h"

#include "resource.h"
#include "strings.h"
#include "tray_app.h"
#include "ui_util.h"

#include "core/defaults.h"
#include "core/path.h"
#include "core/text.h"

#include <commctrl.h>
#include <prsht.h>

namespace tidy::ui {
namespace {

struct WizardState {
    TrayApp* app = nullptr;
    Settings draft;
    std::vector<std::wstring> extraFolders;
    bool skipped = false;
    bool finished = false;
    bool filling = false;
};

HWND g_wizard = nullptr; // the open wizard, for CancelSetupWizard (UI thread only)

int CALLBACK WizardCallback(HWND sheet, UINT msg, LPARAM) {
    if (msg == PSCB_INITIALIZED) {
        g_wizard = sheet;
        ApplyTitleBarTheme(sheet);
    }
    return 0;
}

WizardState* State(HWND page) {
    return reinterpret_cast<WizardState*>(GetWindowLongPtrW(page, DWLP_USER));
}

void Init(HWND page, LPARAM lParam) {
    const auto* psp = reinterpret_cast<const PROPSHEETPAGEW*>(lParam);
    SetWindowLongPtrW(page, DWLP_USER, psp->lParam);
}

const KnownFolders& Known(WizardState& state) {
    return state.app->engine().KnownFolderPaths();
}

// Applies page 1 to the draft: Downloads/Desktop toggles plus added folders.
void ApplyFolders(HWND page, WizardState& state) {
    const KnownFolders& known = Known(state);
    std::vector<WatchedFolder> folders;
    auto add = [&](const std::wstring& path, bool enabled) {
        if (path.empty()) {
            return;
        }
        for (const WatchedFolder& f : folders) {
            if (EqualsIgnoreCase(f.path, path)) {
                return;
            }
        }
        WatchedFolder f;
        f.path = path;
        f.enabled = enabled;
        folders.push_back(f);
    };
    add(known.downloads, IsChecked(page, IDC_W_DOWNLOADS));
    add(known.desktop, IsChecked(page, IDC_W_DESKTOP));
    for (const std::wstring& extra : state.extraFolders) {
        add(extra, true);
    }
    state.draft.folders = std::move(folders);
}

INT_PTR CALLBACK FoldersPage(HWND page, UINT msg, WPARAM wParam, LPARAM lParam) {
    WizardState* state = State(page);
    switch (msg) {
    case WM_INITDIALOG: {
        Init(page, lParam);
        state = State(page);
        const KnownFolders& known = Known(*state);
        SetItemText(page, IDC_W_DOWNLOADS, L"&Downloads  (" + known.downloads + L")");
        SetItemText(page, IDC_W_DESKTOP,
                    L"D&esktop  (" + known.desktop + L") - moving desktop items can be surprising");
        SetChecked(page, IDC_W_DOWNLOADS, true); // FR-D3: Downloads pre-checked
        SetChecked(page, IDC_W_DESKTOP, false);  // Desktop unchecked
        return TRUE;
    }
    case WM_COMMAND:
        if (state == nullptr) {
            return FALSE;
        }
        if (LOWORD(wParam) == IDC_W_ADD) {
            std::wstring folder;
            if (PickFolder(page, Known(*state).downloads, folder)) {
                if (ProtectedLocations::FromSystem().IsProtected(folder)) {
                    ShowError(
                        page,
                        L"This is a Windows system folder. Tidy does not watch system folders.", 0);
                } else {
                    state->extraFolders.push_back(folder);
                    SetItemText(page, IDC_W_EXTRA, JoinList(state->extraFolders, L"\n"));
                }
            }
            return TRUE;
        }
        if (LOWORD(wParam) == IDC_W_SKIP) {
            state->skipped = true;
            PropSheet_PressButton(GetParent(page), PSBTN_FINISH);
            return TRUE;
        }
        return FALSE;
    case WM_NOTIFY: {
        const auto* header = reinterpret_cast<const NMHDR*>(lParam);
        if (state == nullptr) {
            return FALSE;
        }
        switch (header->code) {
        case PSN_SETACTIVE:
            PropSheet_SetWizButtons(GetParent(page), PSWIZB_NEXT);
            return TRUE;
        case PSN_WIZNEXT:
            ApplyFolders(page, *state);
            return TRUE;
        case PSN_WIZFINISH: // via "Skip, use defaults"
            state->finished = true;
            return TRUE;
        default:
            return FALSE;
        }
    }
    default:
        return FALSE;
    }
}

void FillRules(HWND page, WizardState& state) {
    const OrganizePlan plan = state.app->engine().PlanExisting(state.draft);
    SetItemText(page, IDC_W_SUMMARY, DescribePlan(plan) + L" Nothing has been moved yet.");
    const HWND list = GetDlgItem(page, IDC_W_RULES);
    state.filling = true;
    ListView_DeleteAllItems(list);
    for (std::size_t i = 0; i < state.draft.rules.size(); ++i) {
        const Rule& r = state.draft.rules[i];
        std::uint32_t found = 0;
        for (const auto& [name, count] : plan.perRule) {
            if (name == r.name) {
                found = count;
            }
        }
        std::wstring count;
        AppendDecimal(count, found);
        const int row = AddRow(list, static_cast<int>(i), r.name);
        SetCell(list, row, 1, count);
        SetCell(list, row, 2, r.destination);
        ListView_SetCheckState(list, row, r.enabled ? TRUE : FALSE);
    }
    state.filling = false;
}

INT_PTR CALLBACK RulesPage(HWND page, UINT msg, WPARAM wParam, LPARAM lParam) {
    WizardState* state = State(page);
    switch (msg) {
    case WM_INITDIALOG: {
        Init(page, lParam);
        const HWND list = GetDlgItem(page, IDC_W_RULES);
        ListView_SetExtendedListViewStyle(list, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT |
                                                    LVS_EX_DOUBLEBUFFER);
        AddColumn(list, 0, IDS_COL_RULE, 64);
        AddColumn(list, 1, IDS_COL_FOUND, 34);
        AddColumn(list, 2, IDS_COL_DESTINATION, 160);
        return TRUE;
    }
    case WM_COMMAND:
        if (state != nullptr && LOWORD(wParam) == IDC_W_CHANGE) {
            const int sel = SelectedRow(GetDlgItem(page, IDC_W_RULES));
            if (sel >= 0 && static_cast<std::size_t>(sel) < state->draft.rules.size()) {
                std::wstring folder;
                if (PickFolder(page, Known(*state).documents, folder)) {
                    state->draft.rules[static_cast<std::size_t>(sel)].destination = folder;
                    FillRules(page, *state);
                    SelectRow(GetDlgItem(page, IDC_W_RULES), sel);
                }
            }
            return TRUE;
        }
        return FALSE;
    case WM_NOTIFY: {
        const auto* header = reinterpret_cast<const NMHDR*>(lParam);
        if (state == nullptr) {
            return FALSE;
        }
        if (static_cast<int>(header->idFrom) == IDC_W_RULES && header->code == LVN_ITEMCHANGED &&
            !state->filling) {
            const auto* change = reinterpret_cast<const NMLISTVIEW*>(lParam);
            if (change->iItem >= 0 &&
                static_cast<std::size_t>(change->iItem) < state->draft.rules.size()) {
                state->draft.rules[static_cast<std::size_t>(change->iItem)].enabled =
                    ListView_GetCheckState(header->hwndFrom, change->iItem) != FALSE;
            }
            return TRUE;
        }
        switch (header->code) {
        case PSN_SETACTIVE:
            PropSheet_SetWizButtons(GetParent(page), PSWIZB_BACK | PSWIZB_NEXT);
            FillRules(page, *state); // the live preview count (FR-D3)
            return TRUE;
        default:
            return FALSE;
        }
    }
    default:
        return FALSE;
    }
}

INT_PTR CALLBACK StartupPage(HWND page, UINT msg, WPARAM, LPARAM lParam) {
    WizardState* state = State(page);
    switch (msg) {
    case WM_INITDIALOG: {
        Init(page, lParam);
        state = State(page);
        SetChecked(page, IDC_W_AUTOSTART, true); // FR-D3: on by default
        SetChecked(page, IDC_W_SHOWTRAY, true);
        SetItemText(page, IDC_W_HOTKEYNOTE, Format(IDS_WIZ_HOTKEY, {state->draft.hotkey}));
        return TRUE;
    }
    case WM_NOTIFY: {
        const auto* header = reinterpret_cast<const NMHDR*>(lParam);
        if (state == nullptr) {
            return FALSE;
        }
        switch (header->code) {
        case PSN_SETACTIVE:
            PropSheet_SetWizButtons(GetParent(page), PSWIZB_BACK | PSWIZB_FINISH);
            return TRUE;
        case PSN_WIZFINISH:
            state->draft.startWithWindows = IsChecked(page, IDC_W_AUTOSTART);
            state->draft.showTrayIcon = IsChecked(page, IDC_W_SHOWTRAY);
            state->finished = true;
            return TRUE;
        default:
            return FALSE;
        }
    }
    default:
        return FALSE;
    }
}

} // namespace

void CancelSetupWizard() {
    if (g_wizard != nullptr) {
        PropSheet_PressButton(g_wizard, PSBTN_CANCEL);
    }
}

bool RunSetupWizard(TrayApp& app, Settings& settings) {
    WizardState state;
    state.app = &app;
    state.draft = settings;
    for (Rule& rule : state.draft.rules) {
        rule.enabled = true; // suggested; the user confirms on page 2
    }

    PROPSHEETPAGEW pages[3] = {};
    const int templates[3] = {IDD_WIZ_FOLDERS, IDD_WIZ_RULES, IDD_WIZ_STARTUP};
    const DLGPROC procs[3] = {&FoldersPage, &RulesPage, &StartupPage};
    for (int i = 0; i < 3; ++i) {
        pages[i].dwSize = sizeof(PROPSHEETPAGEW);
        pages[i].hInstance = ModuleInstance();
        pages[i].pszTemplate = MAKEINTRESOURCEW(templates[i]);
        pages[i].pfnDlgProc = procs[i];
        pages[i].lParam = reinterpret_cast<LPARAM>(&state);
    }
    const std::wstring title = LoadStrCopy(IDS_WIZ_TITLE);
    PROPSHEETHEADERW header{};
    header.dwSize = sizeof(header);
    header.dwFlags =
        PSH_PROPSHEETPAGE | PSH_WIZARD | PSH_AEROWIZARD | PSH_USEICONID | PSH_USECALLBACK;
    header.pfnCallback = &WizardCallback;
    header.hInstance = ModuleInstance();
    header.pszIcon = MAKEINTRESOURCEW(IDI_TIDY);
    header.pszCaption = title.c_str();
    header.nPages = 3;
    header.ppsp = pages;
    PropertySheetW(&header);
    g_wizard = nullptr;
    if (!state.finished) {
        return false; // cancelled: Tidy keeps waiting for setup
    }
    if (state.skipped) {
        // "Skip, use defaults": Downloads on, Desktop off, all default rules,
        // start with Windows and the tray icon on.
        Settings defaults = DefaultSettings(app.engine().KnownFolderPaths());
        defaults.extra = settings.extra;
        settings = defaults;
        return true;
    }
    settings = state.draft;
    return true;
}

} // namespace tidy::ui
