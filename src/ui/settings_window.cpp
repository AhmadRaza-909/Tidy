// Settings window (SPEC.md 5.3): a modeless property sheet with four pages,
// editing a draft copy of the settings. OK/Apply save config.json atomically
// and hot-reload the engine; Cancel discards the draft.
#include "dialogs.h"

#include "resource.h"
#include "strings.h"
#include "tray_app.h"
#include "ui_util.h"

#include "core/cleanup.h"
#include "core/defaults.h"
#include "core/destination.h"
#include "core/path.h"
#include "core/rules.h"
#include "core/system.h"
#include "core/text.h"

#include <commctrl.h>
#include <prsht.h>

#include <algorithm>
#include <memory>

namespace tidy::ui {
namespace {

struct SheetState {
    TrayApp* app = nullptr;
    Settings draft;
    bool savePosted = false;
};

std::unique_ptr<SheetState> g_sheet;

SheetState* PageState(HWND page) {
    return reinterpret_cast<SheetState*>(GetWindowLongPtrW(page, DWLP_USER));
}

void InitPage(HWND page, LPARAM lParam) {
    const auto* psp = reinterpret_cast<const PROPSHEETPAGEW*>(lParam);
    SetWindowLongPtrW(page, DWLP_USER, psp->lParam);
}

void Changed(HWND page) {
    PropSheet_Changed(GetParent(page), page);
}

// Every page writes its controls into the draft on PSN_APPLY; one save
// for the whole sheet is posted to the controller.
void RequestSave(HWND page, SheetState& state) {
    if (!state.savePosted) {
        state.savePosted = true;
        PostMessageW(state.app->Window(), kMsgSaveSettings, 0, 0);
    }
    SetWindowLongPtrW(page, DWLP_MSGRESULT, PSNRET_NOERROR);
}

bool CheckboxToggled(const NMLISTVIEW* change) {
    return (change->uChanged & LVIF_STATE) != 0 &&
           ((change->uNewState ^ change->uOldState) & LVIS_STATEIMAGEMASK) != 0;
}

// ---------------------------------------------------------------------------
// Folders page
// ---------------------------------------------------------------------------

bool g_filling = false; // suppresses LVN_ITEMCHANGED while lists are rebuilt (UI thread only)

void FillFolders(HWND page, SheetState& state, int select) {
    const HWND list = GetDlgItem(page, IDC_FOLDER_LIST);
    g_filling = true;
    ListView_DeleteAllItems(list);
    const auto live = state.app->engine().Folders();
    for (std::size_t i = 0; i < state.draft.folders.size(); ++i) {
        const WatchedFolder& f = state.draft.folders[i];
        const int row = AddRow(list, static_cast<int>(i), f.path, static_cast<LPARAM>(i));
        SetCell(list, row, 1, LoadStr(f.recursive ? IDS_YES : IDS_NO));
        UINT status = IDS_FOLDER_OFF;
        if (f.enabled) {
            status = IDS_FOLDER_MISSING;
            for (const FolderStatus& s : live) {
                if (EqualsIgnoreCase(s.path, NormalizeFolderPath(f.path)) && s.available) {
                    status = IDS_FOLDER_OK;
                }
            }
        }
        SetCell(list, row, 2, LoadStr(status));
        ListView_SetCheckState(list, row, f.enabled ? TRUE : FALSE);
    }
    SelectRow(list, select);
    g_filling = false;
    const int sel = SelectedRow(list);
    EnableItem(page, IDC_FOLDER_REMOVE, sel >= 0);
    EnableItem(page, IDC_FOLDER_RECURSIVE, sel >= 0);
    SetChecked(page, IDC_FOLDER_RECURSIVE,
               sel >= 0 && state.draft.folders[static_cast<std::size_t>(sel)].recursive);
}

INT_PTR CALLBACK FoldersProc(HWND page, UINT msg, WPARAM wParam, LPARAM lParam) {
    SheetState* state = PageState(page);
    switch (msg) {
    case WM_INITDIALOG: {
        InitPage(page, lParam);
        state = PageState(page);
        const HWND list = GetDlgItem(page, IDC_FOLDER_LIST);
        ListView_SetExtendedListViewStyle(list, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT |
                                                    LVS_EX_DOUBLEBUFFER);
        AddColumn(list, 0, IDS_COL_FOLDER, 130);
        AddColumn(list, 1, IDS_COL_SUBFOLDERS, 36);
        AddColumn(list, 2, IDS_COL_STATUS, 36);
        FillFolders(page, *state, 0);
        SetItemText(page, IDC_EXCLUSIONS, JoinList(state->draft.exclusions, L"\r\n"));
        return TRUE;
    }
    case kMsgRefresh:
        if (state != nullptr) {
            FillFolders(page, *state, SelectedRow(GetDlgItem(page, IDC_FOLDER_LIST)));
        }
        return TRUE;
    case WM_COMMAND: {
        if (state == nullptr) {
            return FALSE;
        }
        const HWND list = GetDlgItem(page, IDC_FOLDER_LIST);
        const int sel = SelectedRow(list);
        switch (LOWORD(wParam)) {
        case IDC_FOLDER_ADD: {
            std::wstring folder;
            if (!PickFolder(page, state->app->engine().KnownFolderPaths().downloads, folder)) {
                return TRUE;
            }
            if (ProtectedLocations::FromSystem().IsProtected(folder)) {
                ShowError(page,
                          L"This is a Windows system folder. Tidy does not watch system folders.",
                          0);
                return TRUE;
            }
            for (const WatchedFolder& f : state->draft.folders) {
                if (EqualsIgnoreCase(NormalizeFolderPath(f.path), folder)) {
                    return TRUE; // already listed
                }
            }
            WatchedFolder added;
            added.path = folder;
            state->draft.folders.push_back(added);
            FillFolders(page, *state, static_cast<int>(state->draft.folders.size()) - 1);
            Changed(page);
            return TRUE;
        }
        case IDC_FOLDER_REMOVE:
            if (sel >= 0 && Confirm(page, IDS_CONFIRM_REMOVE_FOLDER)) {
                state->draft.folders.erase(state->draft.folders.begin() + sel);
                FillFolders(page, *state, sel > 0 ? sel - 1 : 0);
                Changed(page);
            }
            return TRUE;
        case IDC_FOLDER_RECURSIVE:
            if (sel >= 0) {
                state->draft.folders[static_cast<std::size_t>(sel)].recursive =
                    IsChecked(page, IDC_FOLDER_RECURSIVE);
                FillFolders(page, *state, sel);
                Changed(page);
            }
            return TRUE;
        case IDC_EXCLUSIONS:
            if (HIWORD(wParam) == EN_CHANGE) {
                Changed(page);
            }
            return TRUE;
        default:
            return FALSE;
        }
    }
    case WM_NOTIFY: {
        const auto* header = reinterpret_cast<const NMHDR*>(lParam);
        if (state == nullptr) {
            return FALSE;
        }
        if (static_cast<int>(header->idFrom) == IDC_FOLDER_LIST &&
            header->code == LVN_ITEMCHANGED && !g_filling) {
            const auto* change = reinterpret_cast<const NMLISTVIEW*>(lParam);
            if (change->iItem >= 0 &&
                static_cast<std::size_t>(change->iItem) < state->draft.folders.size()) {
                if (CheckboxToggled(change)) {
                    state->draft.folders[static_cast<std::size_t>(change->iItem)].enabled =
                        ListView_GetCheckState(header->hwndFrom, change->iItem) != FALSE;
                    Changed(page);
                }
                const int sel = SelectedRow(header->hwndFrom);
                EnableItem(page, IDC_FOLDER_REMOVE, sel >= 0);
                EnableItem(page, IDC_FOLDER_RECURSIVE, sel >= 0);
                SetChecked(page, IDC_FOLDER_RECURSIVE,
                           sel >= 0 &&
                               state->draft.folders[static_cast<std::size_t>(sel)].recursive);
            }
            return TRUE;
        }
        if (header->code == PSN_APPLY) {
            state->draft.exclusions = SplitList(GetItemText(page, IDC_EXCLUSIONS), L'\n');
            RequestSave(page, *state);
            return TRUE;
        }
        return FALSE;
    }
    default:
        return FALSE;
    }
}

// ---------------------------------------------------------------------------
// Rules page
// ---------------------------------------------------------------------------

std::wstring DescribeConditions(const Rule& r) {
    std::vector<std::wstring> parts;
    if (!r.extensions.empty()) {
        std::vector<std::wstring> shown(
            r.extensions.begin(),
            r.extensions.begin() +
                static_cast<std::ptrdiff_t>(std::min<std::size_t>(r.extensions.size(), 5)));
        std::wstring text = JoinList(shown, L", ");
        if (r.extensions.size() > 5) {
            text += L", ...";
        }
        parts.push_back(text);
    }
    if (!r.namePatterns.empty()) {
        parts.push_back(L"named " + JoinList(r.namePatterns, L" or "));
    }
    if (!r.regex.empty()) {
        parts.push_back(L"regex");
    }
    if (r.minSizeBytes >= 0 || r.maxSizeBytes >= 0) {
        parts.push_back(L"size limit");
    }
    if (r.olderThanDays > 0) {
        std::wstring days;
        AppendDecimal(days, r.olderThanDays);
        parts.push_back(L"older than " + days + L" days");
    }
    if (!r.sourceDomains.empty()) {
        parts.push_back(L"from " + JoinList(r.sourceDomains, L", "));
    }
    return JoinList(parts, L"; ");
}

void FillRules(HWND page, SheetState& state, int select) {
    const HWND list = GetDlgItem(page, IDC_RULE_LIST);
    g_filling = true;
    ListView_DeleteAllItems(list);
    for (std::size_t i = 0; i < state.draft.rules.size(); ++i) {
        const Rule& r = state.draft.rules[i];
        const int row = AddRow(list, static_cast<int>(i), r.name);
        SetCell(list, row, 1, DescribeConditions(r));
        SetCell(list, row, 2, r.destination);
        ListView_SetCheckState(list, row, r.enabled ? TRUE : FALSE);
    }
    SelectRow(list, select);
    g_filling = false;
    const auto problems = state.app->engine().RuleProblems();
    std::vector<std::wstring> shown(
        problems.begin(),
        problems.begin() + static_cast<std::ptrdiff_t>(std::min<std::size_t>(problems.size(), 2)));
    SetItemText(page, IDC_RULE_PROBLEMS, JoinList(shown, L"\n"));
}

INT_PTR CALLBACK RulesProc(HWND page, UINT msg, WPARAM wParam, LPARAM lParam) {
    SheetState* state = PageState(page);
    switch (msg) {
    case WM_INITDIALOG: {
        InitPage(page, lParam);
        state = PageState(page);
        const HWND list = GetDlgItem(page, IDC_RULE_LIST);
        ListView_SetExtendedListViewStyle(list, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT |
                                                    LVS_EX_DOUBLEBUFFER);
        AddColumn(list, 0, IDS_COL_RULE, 60);
        AddColumn(list, 1, IDS_COL_MATCHES, 70);
        AddColumn(list, 2, IDS_COL_DESTINATION, 72);
        FillRules(page, *state, 0);
        return TRUE;
    }
    case kMsgRefresh:
        if (state != nullptr) {
            FillRules(page, *state, SelectedRow(GetDlgItem(page, IDC_RULE_LIST)));
        }
        return TRUE;
    case WM_COMMAND: {
        if (state == nullptr) {
            return FALSE;
        }
        auto& rules = state->draft.rules;
        const int sel = SelectedRow(GetDlgItem(page, IDC_RULE_LIST));
        const bool valid = sel >= 0 && static_cast<std::size_t>(sel) < rules.size();
        switch (LOWORD(wParam)) {
        case IDC_RULE_ADD: {
            Rule rule;
            rule.name = LoadStrCopy(IDS_RULE_NEW);
            rule.destination = L"{Documents}\\Sorted";
            if (EditRule(page, *state->app, rule)) {
                rules.push_back(rule);
                FillRules(page, *state, static_cast<int>(rules.size()) - 1);
                Changed(page);
            }
            return TRUE;
        }
        case IDC_RULE_EDIT:
            if (valid) {
                Rule rule = rules[static_cast<std::size_t>(sel)];
                if (EditRule(page, *state->app, rule)) {
                    rules[static_cast<std::size_t>(sel)] = rule;
                    FillRules(page, *state, sel);
                    Changed(page);
                }
            }
            return TRUE;
        case IDC_RULE_REMOVE:
            if (valid) {
                rules.erase(rules.begin() + sel);
                FillRules(page, *state, sel > 0 ? sel - 1 : 0);
                Changed(page);
            }
            return TRUE;
        case IDC_RULE_UP:
        case IDC_RULE_DOWN: {
            const int other = LOWORD(wParam) == IDC_RULE_UP ? sel - 1 : sel + 1;
            if (valid && other >= 0 && static_cast<std::size_t>(other) < rules.size()) {
                std::swap(rules[static_cast<std::size_t>(sel)],
                          rules[static_cast<std::size_t>(other)]);
                FillRules(page, *state, other);
                Changed(page);
            }
            return TRUE;
        }
        case IDC_RULE_RESET: // FR-D7, per rule
            if (valid) {
                Rule fresh;
                if (DefaultRuleNamed(rules[static_cast<std::size_t>(sel)].name, fresh)) {
                    rules[static_cast<std::size_t>(sel)] = fresh;
                    FillRules(page, *state, sel);
                    Changed(page);
                }
            }
            return TRUE;
        case IDC_RULE_RESETALL: // FR-D7, all rules
            if (Confirm(page, IDS_CONFIRM_RESET)) {
                rules = DefaultRules();
                FillRules(page, *state, 0);
                Changed(page);
            }
            return TRUE;
        case IDC_RULE_ORGANIZE:
            state->app->OpenOrganize(page);
            return TRUE;
        default:
            return FALSE;
        }
    }
    case WM_NOTIFY: {
        const auto* header = reinterpret_cast<const NMHDR*>(lParam);
        if (state == nullptr) {
            return FALSE;
        }
        if (static_cast<int>(header->idFrom) == IDC_RULE_LIST) {
            if (header->code == NM_DBLCLK) {
                SendMessageW(page, WM_COMMAND, IDC_RULE_EDIT, 0);
                return TRUE;
            }
            if (header->code == LVN_ITEMCHANGED && !g_filling) {
                const auto* change = reinterpret_cast<const NMLISTVIEW*>(lParam);
                if (CheckboxToggled(change) && change->iItem >= 0 &&
                    static_cast<std::size_t>(change->iItem) < state->draft.rules.size()) {
                    state->draft.rules[static_cast<std::size_t>(change->iItem)].enabled =
                        ListView_GetCheckState(header->hwndFrom, change->iItem) != FALSE;
                    Changed(page);
                }
                const int sel = SelectedRow(header->hwndFrom);
                Rule unused;
                EnableItem(page, IDC_RULE_RESET,
                           sel >= 0 && static_cast<std::size_t>(sel) < state->draft.rules.size() &&
                               DefaultRuleNamed(
                                   state->draft.rules[static_cast<std::size_t>(sel)].name, unused));
                return TRUE;
            }
        }
        if (header->code == PSN_APPLY) {
            RequestSave(page, *state);
            return TRUE;
        }
        return FALSE;
    }
    default:
        return FALSE;
    }
}

// ---------------------------------------------------------------------------
// Activity page (FR-H2)
// ---------------------------------------------------------------------------

void FillActivity(HWND page, SheetState& state) {
    const HWND list = GetDlgItem(page, IDC_ACT_LIST);
    const int previous = SelectedRow(list);
    LPARAM selectedId = 0;
    if (previous >= 0) {
        LVITEMW item{};
        item.mask = LVIF_PARAM;
        item.iItem = previous;
        ListView_GetItem(list, &item);
        selectedId = item.lParam;
    }
    const std::wstring filter = ToLowerInvariant(GetItemText(page, IDC_ACT_SEARCH));
    SendMessageW(list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(list);
    int row = 0;
    int select = -1;
    for (const HistoryEntry& e : state.app->engine().RecentHistory(state.draft.historyLimit)) {
        const std::wstring where = e.state == UndoState::Undone ? e.restoredTo : e.to;
        if (!filter.empty()) {
            const std::wstring haystack = ToLowerInvariant(e.from + L"|" + where + L"|" + e.rule);
            if (haystack.find(filter) == std::wstring::npos) {
                continue;
            }
        }
        UINT status = IDS_STATE_UNDOABLE;
        if (e.kind == HistoryKind::Recycle) {
            status = IDS_STATE_RECYCLED;
        } else if (e.kind == HistoryKind::Delete) {
            status = IDS_STATE_DELETED;
        } else if (e.state == UndoState::Undone) {
            status = IDS_STATE_UNDONE;
        } else if (e.state == UndoState::NotUndoable) {
            status = IDS_STATE_GONE;
        }
        const int index = AddRow(list, row, FormatTime(e.time), static_cast<LPARAM>(e.id));
        SetCell(list, index, 1, FileNameOf(e.from));
        SetCell(list, index, 2,
                e.kind == HistoryKind::Move ? std::wstring(ParentOf(where))
                                            : std::wstring(ParentOf(e.from)));
        SetCell(list, index, 3, e.rule);
        SetCell(list, index, 4, LoadStr(status));
        if (static_cast<LPARAM>(e.id) == selectedId) {
            select = index;
        }
        ++row;
    }
    SendMessageW(list, WM_SETREDRAW, TRUE, 0);
    SelectRow(list, select);
}

std::uint64_t SelectedHistoryId(HWND page) {
    const HWND list = GetDlgItem(page, IDC_ACT_LIST);
    const int sel = SelectedRow(list);
    if (sel < 0) {
        return 0;
    }
    LVITEMW item{};
    item.mask = LVIF_PARAM;
    item.iItem = sel;
    ListView_GetItem(list, &item);
    return static_cast<std::uint64_t>(item.lParam);
}

INT_PTR CALLBACK ActivityProc(HWND page, UINT msg, WPARAM wParam, LPARAM lParam) {
    SheetState* state = PageState(page);
    switch (msg) {
    case WM_INITDIALOG: {
        InitPage(page, lParam);
        state = PageState(page);
        const HWND list = GetDlgItem(page, IDC_ACT_LIST);
        ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        AddColumn(list, 0, IDS_COL_TIME, 54);
        AddColumn(list, 1, IDS_COL_FILE, 64);
        AddColumn(list, 2, IDS_COL_MOVEDTO, 70);
        AddColumn(list, 3, IDS_COL_RULE, 40);
        AddColumn(list, 4, IDS_COL_STATUS, 44);
        SetItemText(page, IDC_ACT_MINUTES, L"10");
        FillActivity(page, *state);
        return TRUE;
    }
    case kMsgRefresh:
        if (state != nullptr) {
            FillActivity(page, *state);
        }
        return TRUE;
    case WM_COMMAND: {
        if (state == nullptr) {
            return FALSE;
        }
        Engine& engine = state->app->engine();
        switch (LOWORD(wParam)) {
        case IDC_ACT_SEARCH:
            if (HIWORD(wParam) == EN_CHANGE) {
                FillActivity(page, *state);
            }
            return TRUE;
        case IDC_ACT_UNDO:
            if (const std::uint64_t id = SelectedHistoryId(page); id != 0) {
                engine.Undo(id);
            }
            return TRUE;
        case IDC_ACT_SHOW:
            if (const std::uint64_t id = SelectedHistoryId(page); id != 0) {
                for (const HistoryEntry& e : engine.RecentHistory(state->draft.historyLimit)) {
                    if (e.id == id) {
                        ShowInFolder(e.state == UndoState::Undone
                                         ? e.restoredTo
                                         : (e.kind == HistoryKind::Move ? e.to : e.from));
                        break;
                    }
                }
            }
            return TRUE;
        case IDC_ACT_UNDOLAST:
            engine.UndoLast();
            return TRUE;
        case IDC_ACT_UNDOSINCE: {
            const UINT minutes = GetDlgItemInt(page, IDC_ACT_MINUTES, nullptr, FALSE);
            if (minutes > 0) {
                engine.UndoSince(minutes);
            }
            return TRUE;
        }
        case IDC_ACT_CLEAR:
            if (Confirm(page, IDS_CONFIRM_CLEAR)) {
                engine.ClearHistory();
            }
            return TRUE;
        default:
            return FALSE;
        }
    }
    case WM_NOTIFY: {
        const auto* header = reinterpret_cast<const NMHDR*>(lParam);
        if (state != nullptr && header->code == PSN_APPLY) {
            RequestSave(page, *state);
            return TRUE;
        }
        return FALSE;
    }
    default:
        return FALSE;
    }
}

// ---------------------------------------------------------------------------
// General page
// ---------------------------------------------------------------------------

WORD ToHotkeyControl(const Hotkey& h) {
    BYTE flags = 0;
    if (h.modifiers & MOD_CONTROL) {
        flags |= HOTKEYF_CONTROL;
    }
    if (h.modifiers & MOD_ALT) {
        flags |= HOTKEYF_ALT;
    }
    if (h.modifiers & MOD_SHIFT) {
        flags |= HOTKEYF_SHIFT;
    }
    return MAKEWORD(static_cast<BYTE>(h.key), flags);
}

Hotkey FromHotkeyControl(WORD value) {
    Hotkey h;
    h.key = LOBYTE(value);
    const BYTE flags = HIBYTE(value);
    if (flags & HOTKEYF_CONTROL) {
        h.modifiers |= MOD_CONTROL;
    }
    if (flags & HOTKEYF_ALT) {
        h.modifiers |= MOD_ALT;
    }
    if (flags & HOTKEYF_SHIFT) {
        h.modifiers |= MOD_SHIFT;
    }
    return h;
}

void AddChoices(HWND page, int id, std::initializer_list<UINT> strings, int selected) {
    const HWND combo = GetDlgItem(page, id);
    for (const UINT s : strings) {
        SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(LoadStrCopy(s).c_str()));
    }
    SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(selected), 0);
}

int ComboIndex(HWND page, int id) {
    return static_cast<int>(SendDlgItemMessageW(page, id, CB_GETCURSEL, 0, 0));
}

void FillGeneral(HWND page, SheetState& state) {
    const Settings& s = state.draft;
    SetChecked(page, IDC_GEN_AUTOSTART, s.startWithWindows);
    SetChecked(page, IDC_GEN_SHOWTRAY, s.showTrayIcon);
    SetChecked(page, IDC_GEN_ASK, s.askBeforeMoving);
    SetChecked(page, IDC_GEN_SHORTCUTS, s.skipShortcuts);
    SetDlgItemInt(page, IDC_GEN_QUIET, s.quietPeriodMs, FALSE);
    Hotkey hotkey;
    if (ParseHotkey(s.hotkey, hotkey)) {
        SendDlgItemMessageW(page, IDC_GEN_HOTKEY, HKM_SETHOTKEY, ToHotkeyControl(hotkey), 0);
    }
    std::vector<std::wstring> warnings = state.app->config().warnings;
    if (!warnings.empty()) {
        warnings.resize(std::min<std::size_t>(warnings.size(), 3));
        SetItemText(page, IDC_GEN_WARNINGS,
                    LoadStrCopy(IDS_CONFIG_WARNINGS) + L"\n" + JoinList(warnings, L"\n"));
    }
}

// --- Cleanup tasks (FR-C1 to FR-C3) -------------------------------------------

void FillCleanup(HWND page, SheetState& state, int select) {
    const HWND list = GetDlgItem(page, IDC_CLEAN_LIST);
    g_filling = true;
    ListView_DeleteAllItems(list);
    for (std::size_t i = 0; i < state.draft.cleanup.size(); ++i) {
        const CleanupTask& t = state.draft.cleanup[i];
        const int row = AddRow(list, static_cast<int>(i), t.name);
        SetCell(list, row, 1, t.folder);
        std::wstring days;
        AppendDecimal(days, t.minAgeDays);
        SetCell(list, row, 2, Format(IDS_DAYS, {days}));
        ListView_SetCheckState(list, row, t.enabled ? TRUE : FALSE);
    }
    SelectRow(list, select);
    g_filling = false;
}

// Shows what the task would remove now; true if the user confirmed.
bool PreviewTask(HWND owner, TrayApp& app, const CleanupTask& task) {
    const CleanupPreview preview = app.engine().PreviewCleanupTask(task);
    if (!preview.problem.empty()) {
        ShowError(owner, preview.problem, 0);
        return false;
    }
    OrganizePlan plan;
    for (const CleanupItem& item : preview.items) {
        plan.moves.push_back(PlannedMove{item.path, std::wstring(), task.name, item.size});
    }
    plan.bytes = preview.bytes;
    return ShowPlanDialog(owner, PlanKind::Cleanup, plan);
}

struct CleanupArgs {
    TrayApp* app;
    CleanupTask* task;
};

INT_PTR CALLBACK CleanupProc(HWND dialog, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* args = reinterpret_cast<CleanupArgs*>(GetWindowLongPtrW(dialog, DWLP_USER));
    switch (msg) {
    case WM_INITDIALOG: {
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        args = reinterpret_cast<CleanupArgs*>(lParam);
        ApplyTitleBarTheme(dialog);
        const CleanupTask& t = *args->task;
        SetItemText(dialog, IDC_C_NAME, t.name);
        SetChecked(dialog, IDC_C_ENABLED, t.enabled);
        SetItemText(dialog, IDC_C_FOLDER, t.folder);
        SetItemText(dialog, IDC_C_PATTERN, t.pattern);
        SetDlgItemInt(dialog, IDC_C_AGE, t.minAgeDays, FALSE);
        SetChecked(dialog, IDC_C_RECURSIVE, t.recursive);
        SetChecked(dialog, IDC_C_PERMANENT, t.permanent);
        return TRUE;
    }
    case WM_COMMAND:
        if (args == nullptr) {
            return FALSE;
        }
        switch (LOWORD(wParam)) {
        case IDC_C_BROWSE: {
            std::wstring folder;
            if (PickFolder(dialog, args->app->engine().KnownFolderPaths().downloads, folder)) {
                SetItemText(dialog, IDC_C_FOLDER, folder);
            }
            return TRUE;
        }
        case IDOK: {
            CleanupTask t = *args->task;
            t.name = GetItemText(dialog, IDC_C_NAME);
            t.enabled = IsChecked(dialog, IDC_C_ENABLED);
            t.folder = GetItemText(dialog, IDC_C_FOLDER);
            t.pattern = GetItemText(dialog, IDC_C_PATTERN);
            const UINT age = GetDlgItemInt(dialog, IDC_C_AGE, nullptr, FALSE);
            t.minAgeDays = age == 0 ? 1 : age;
            t.recursive = IsChecked(dialog, IDC_C_RECURSIVE);
            t.permanent = IsChecked(dialog, IDC_C_PERMANENT);
            if (t.name.empty()) {
                t.name = LoadStrCopy(IDS_CLEAN_NEW);
            }
            const CleanupPreview preview = args->app->engine().PreviewCleanupTask(t);
            if (!preview.problem.empty()) {
                ShowError(dialog, preview.problem, 0);
                return TRUE;
            }
            if (t.permanent) {
                // FR-C2: permanent deletion only for %TEMP%, with a warning.
                if (!IsTempFolder(preview.folder)) {
                    ShowError(dialog, LoadStr(IDS_CLEAN_TEMP_ONLY), 0);
                    SetChecked(dialog, IDC_C_PERMANENT, false);
                    return TRUE;
                }
                if (!Confirm(dialog, IDS_CONFIRM_PERMANENT)) {
                    return TRUE;
                }
            }
            if (t.folder != args->task->folder || t.pattern != args->task->pattern ||
                t.minAgeDays != args->task->minAgeDays || t.recursive != args->task->recursive ||
                t.permanent != args->task->permanent) {
                t.previewConfirmed = false; // what it removes changed: preview again
            }
            *args->task = t;
            EndDialog(dialog, IDOK);
            return TRUE;
        }
        case IDCANCEL:
            EndDialog(dialog, IDCANCEL);
            return TRUE;
        default:
            return FALSE;
        }
    default:
        return FALSE;
    }
}

bool EditCleanupTask(HWND owner, TrayApp& app, CleanupTask& task) {
    CleanupArgs args{&app, &task};
    if (DialogBoxParamW(ModuleInstance(), MAKEINTRESOURCEW(IDD_CLEANUP), owner, &CleanupProc,
                        reinterpret_cast<LPARAM>(&args)) != IDOK) {
        return false;
    }
    // FR-C3: a preview before the first run.
    if (task.enabled && !task.previewConfirmed) {
        task.previewConfirmed = PreviewTask(owner, app, task);
    }
    return true;
}

INT_PTR CALLBACK GeneralProc(HWND page, UINT msg, WPARAM wParam, LPARAM lParam) {
    SheetState* state = PageState(page);
    switch (msg) {
    case WM_INITDIALOG: {
        InitPage(page, lParam);
        state = PageState(page);
        const Settings& s = state->draft;
        AddChoices(page, IDC_GEN_NOTIFY, {IDS_NOTIFY_OFF, IDS_NOTIFY_SUMMARY, IDS_NOTIFY_EACH},
                   static_cast<int>(s.notifications));
        AddChoices(page, IDC_GEN_DUPLICATES, {IDS_DUP_KEEP, IDS_DUP_RENAME, IDS_DUP_SKIP},
                   static_cast<int>(s.duplicates));
        AddChoices(page, IDC_GEN_LANGUAGE, {IDS_LANG_ENGLISH}, 0);
        const HWND cleanList = GetDlgItem(page, IDC_CLEAN_LIST);
        ListView_SetExtendedListViewStyle(cleanList, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT |
                                                         LVS_EX_DOUBLEBUFFER);
        AddColumn(cleanList, 0, IDS_COL_NAME, 70);
        AddColumn(cleanList, 1, IDS_COL_FOLDER, 70);
        AddColumn(cleanList, 2, IDS_COL_OLDER, 40);
        FillCleanup(page, *state, 0);
        // A global hotkey must use Ctrl or Alt, so plain keys are rejected.
        SendDlgItemMessageW(page, IDC_GEN_HOTKEY, HKM_SETRULES, HKCOMB_NONE | HKCOMB_S,
                            MAKELPARAM(HOTKEYF_CONTROL | HOTKEYF_ALT, 0));
        FillGeneral(page, *state);
        return TRUE;
    }
    case WM_COMMAND: {
        if (state == nullptr) {
            return FALSE;
        }
        const int id = LOWORD(wParam);
        const int code = HIWORD(wParam);
        if (id == IDC_GEN_OPENFOLDER) {
            const AppConfig& config = state->app->config();
            OpenFolder(!config.dataDir.empty() ? config.dataDir
                                               : std::wstring(ParentOf(config.configPath)));
            return TRUE;
        }
        auto& tasks = state->draft.cleanup;
        const int sel = SelectedRow(GetDlgItem(page, IDC_CLEAN_LIST));
        const bool valid = sel >= 0 && static_cast<std::size_t>(sel) < tasks.size();
        if (id == IDC_CLEAN_ADD) {
            CleanupTask task;
            task.name = LoadStrCopy(IDS_CLEAN_NEW);
            task.folder = L"{Downloads}";
            task.enabled = true;
            if (EditCleanupTask(page, *state->app, task)) {
                tasks.push_back(task);
                FillCleanup(page, *state, static_cast<int>(tasks.size()) - 1);
                Changed(page);
            }
            return TRUE;
        }
        if (id == IDC_CLEAN_EDIT && valid) {
            CleanupTask task = tasks[static_cast<std::size_t>(sel)];
            if (EditCleanupTask(page, *state->app, task)) {
                tasks[static_cast<std::size_t>(sel)] = task;
                FillCleanup(page, *state, sel);
                Changed(page);
            }
            return TRUE;
        }
        if (id == IDC_CLEAN_REMOVE && valid) {
            tasks.erase(tasks.begin() + sel);
            FillCleanup(page, *state, sel > 0 ? sel - 1 : 0);
            Changed(page);
            return TRUE;
        }
        if (id == IDC_CLEAN_PREVIEW && valid) {
            // Preview on request; confirming it runs the task now.
            CleanupTask& task = tasks[static_cast<std::size_t>(sel)];
            if (PreviewTask(page, *state->app, task)) {
                task.previewConfirmed = true;
                state->app->engine().RunCleanupNow(task);
                Changed(page);
            }
            return TRUE;
        }
        if (id == IDC_GEN_RESETALL) {
            if (Confirm(page, IDS_CONFIRM_RESET)) {
                Settings fresh = DefaultSettings(state->app->engine().KnownFolderPaths());
                fresh.setupComplete = true;
                state->app->SaveSettings(fresh, page);
                PropSheet_PressButton(GetParent(page), PSBTN_CANCEL); // already saved
            }
            return TRUE;
        }
        if (code == BN_CLICKED || code == EN_CHANGE || code == CBN_SELCHANGE) {
            Changed(page);
        }
        return FALSE;
    }
    case WM_NOTIFY: {
        const auto* header = reinterpret_cast<const NMHDR*>(lParam);
        if (state == nullptr) {
            return FALSE;
        }
        if (static_cast<int>(header->idFrom) == IDC_CLEAN_LIST && header->code == LVN_ITEMCHANGED &&
            !g_filling) {
            const auto* change = reinterpret_cast<const NMLISTVIEW*>(lParam);
            auto& tasks = state->draft.cleanup;
            if (CheckboxToggled(change) && change->iItem >= 0 &&
                static_cast<std::size_t>(change->iItem) < tasks.size()) {
                CleanupTask& task = tasks[static_cast<std::size_t>(change->iItem)];
                task.enabled = ListView_GetCheckState(header->hwndFrom, change->iItem) != FALSE;
                if (task.enabled && !task.previewConfirmed) {
                    task.previewConfirmed = PreviewTask(page, *state->app, task);
                    if (!task.previewConfirmed) {
                        task.enabled = false; // no unattended run without a preview
                        FillCleanup(page, *state, change->iItem);
                    }
                }
                Changed(page);
            }
            return TRUE;
        }
        if (header->code != PSN_APPLY) {
            return FALSE;
        }
        Settings& s = state->draft;
        s.startWithWindows = IsChecked(page, IDC_GEN_AUTOSTART);
        s.showTrayIcon = IsChecked(page, IDC_GEN_SHOWTRAY);
        s.askBeforeMoving = IsChecked(page, IDC_GEN_ASK);
        s.skipShortcuts = IsChecked(page, IDC_GEN_SHORTCUTS);
        const UINT quiet = GetDlgItemInt(page, IDC_GEN_QUIET, nullptr, FALSE);
        s.quietPeriodMs = quiet < 200 ? 200 : (quiet > 60000 ? 60000 : quiet);
        const int notify = ComboIndex(page, IDC_GEN_NOTIFY);
        s.notifications = static_cast<Notifications>(notify >= 0 && notify <= 2 ? notify : 0);
        const int duplicates = ComboIndex(page, IDC_GEN_DUPLICATES);
        s.duplicates =
            static_cast<DuplicateHandling>(duplicates >= 0 && duplicates <= 2 ? duplicates : 0);
        const Hotkey hotkey = FromHotkeyControl(
            static_cast<WORD>(SendDlgItemMessageW(page, IDC_GEN_HOTKEY, HKM_GETHOTKEY, 0, 0)));
        s.hotkey = hotkey.key != 0 && hotkey.modifiers != 0 ? FormatHotkey(hotkey) : std::wstring();
        RequestSave(page, *state);
        return TRUE;
    }
    default:
        return FALSE;
    }
}

// ---------------------------------------------------------------------------
// Rule editor
// ---------------------------------------------------------------------------

struct RuleArgs {
    TrayApp* app;
    Rule* rule;
};

// File-type groups shown as check boxes, taken from the default rules.
const std::vector<std::wstring>& GroupExtensions(int group) {
    static const std::vector<std::vector<std::wstring>> groups = [] {
        const wchar_t* const names[] = {L"Images",   L"Documents",  L"Videos",      L"Audio",
                                        L"Archives", L"Installers", L"Disk images", L"Ebooks"};
        std::vector<std::vector<std::wstring>> result(8);
        const std::vector<Rule> defaults = DefaultRules();
        for (std::size_t g = 0; g < 8; ++g) {
            for (const Rule& r : defaults) {
                if (r.name == names[g]) {
                    result[g] = r.extensions;
                }
            }
        }
        return result;
    }();
    return groups[static_cast<std::size_t>(group)];
}

bool Contains(const std::vector<std::wstring>& list, const std::wstring& value) {
    for (const std::wstring& item : list) {
        if (EqualsIgnoreCase(item, value)) {
            return true;
        }
    }
    return false;
}

std::wstring SizeKb(std::int64_t bytes) {
    std::wstring text;
    if (bytes >= 0) {
        AppendDecimal(text, static_cast<std::uint64_t>(bytes) / 1024);
    }
    return text;
}

std::int64_t ReadKb(HWND dialog, int id) {
    BOOL ok = FALSE;
    const UINT kb = GetDlgItemInt(dialog, id, &ok, FALSE);
    return ok ? static_cast<std::int64_t>(kb) * 1024 : -1;
}

Rule ReadRule(HWND dialog, const Rule& base) {
    Rule r = base;
    r.name = GetItemText(dialog, IDC_R_NAME);
    r.enabled = IsChecked(dialog, IDC_R_ENABLED);
    r.extensions.clear();
    for (int g = 0; g < 8; ++g) {
        if (IsChecked(dialog, IDC_R_TYPE1 + g)) {
            for (const std::wstring& ext : GroupExtensions(g)) {
                if (!Contains(r.extensions, ext)) {
                    r.extensions.push_back(ext);
                }
            }
        }
    }
    for (const std::wstring& ext : SplitList(GetItemText(dialog, IDC_R_EXTENSIONS))) {
        const std::wstring normalized = NormalizeExtension(ext);
        if (!normalized.empty() && !Contains(r.extensions, normalized)) {
            r.extensions.push_back(normalized);
        }
    }
    r.namePatterns = SplitList(GetItemText(dialog, IDC_R_PATTERNS));
    r.regex = GetItemText(dialog, IDC_R_REGEX);
    r.minSizeBytes = ReadKb(dialog, IDC_R_MINSIZE);
    r.maxSizeBytes = ReadKb(dialog, IDC_R_MAXSIZE);
    BOOL ok = FALSE;
    const UINT age = GetDlgItemInt(dialog, IDC_R_AGE, &ok, FALSE);
    r.olderThanDays = ok ? age : 0;
    r.sourceDomains = SplitList(GetItemText(dialog, IDC_R_DOMAINS));
    r.destination = GetItemText(dialog, IDC_R_DEST);
    return r;
}

std::vector<std::wstring> WatchedPaths(const Settings& s) {
    std::vector<std::wstring> paths;
    for (const WatchedFolder& f : s.folders) {
        if (f.enabled) {
            paths.push_back(NormalizeFolderPath(f.path));
        }
    }
    return paths;
}

// Live feedback below the destination box (FR-D6) and the test box.
void UpdateRuleFeedback(HWND dialog, const RuleArgs& args) {
    const Rule rule = ReadRule(dialog, *args.rule);
    TemplateValues values;
    values.folders = &args.app->engine().KnownFolderPaths();
    SYSTEMTIME now{};
    GetLocalTime(&now);
    values.year = now.wYear;
    values.month = now.wMonth;
    values.day = now.wDay;
    values.extension = L"pdf";
    values.domain = L"example.com";
    std::wstring expanded;
    std::wstring problem;
    std::wstring feedback;
    if (!ExpandDestination(rule.destination, values, expanded, &problem)) {
        feedback = problem;
    } else {
        const DestinationCheck check = CheckDestination(
            expanded, WatchedPaths(args.app->settings()), ProtectedLocations::FromSystem());
        feedback = check.messages.empty() ? Format(IDS_DEST_OK, {expanded})
                                          : JoinList(check.messages, L" ");
    }
    SetItemText(dialog, IDC_R_CHECK, feedback);

    const std::wstring test = GetItemText(dialog, IDC_R_TEST);
    std::wstring result;
    if (!test.empty()) {
        Rule probe = rule;
        probe.enabled = true;
        const auto compiled = RuleSet::Compile({probe});
        if (compiled->Rules().empty() || !compiled->Rules()[0].valid) {
            result = LoadStrCopy(IDS_TEST_NOMATCH);
        } else {
            switch (RuleSet::TestName(compiled->Rules()[0], test)) {
            case NameTest::Matches:
                result = LoadStrCopy(IDS_TEST_MATCH);
                break;
            case NameTest::NeedsFileFacts:
                result = LoadStrCopy(IDS_TEST_PARTIAL);
                break;
            case NameTest::NoMatch:
                result = LoadStrCopy(IDS_TEST_NOMATCH);
                break;
            }
        }
    }
    SetItemText(dialog, IDC_R_TESTRESULT, result);
}

INT_PTR CALLBACK RuleProc(HWND dialog, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* args = reinterpret_cast<RuleArgs*>(GetWindowLongPtrW(dialog, DWLP_USER));
    switch (msg) {
    case WM_INITDIALOG: {
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        args = reinterpret_cast<RuleArgs*>(lParam);
        ApplyTitleBarTheme(dialog);
        const Rule& r = *args->rule;
        SetItemText(dialog, IDC_R_NAME, r.name);
        SetChecked(dialog, IDC_R_ENABLED, r.enabled);
        std::vector<std::wstring> other = r.extensions;
        for (int g = 0; g < 8; ++g) {
            const auto& group = GroupExtensions(g);
            bool all = !group.empty();
            for (const std::wstring& ext : group) {
                all = all && Contains(r.extensions, ext);
            }
            SetChecked(dialog, IDC_R_TYPE1 + g, all);
            if (all) {
                std::vector<std::wstring> rest;
                for (const std::wstring& ext : other) {
                    if (!Contains(group, ext)) {
                        rest.push_back(ext);
                    }
                }
                other = std::move(rest);
            }
        }
        SetItemText(dialog, IDC_R_EXTENSIONS, JoinList(other));
        SetItemText(dialog, IDC_R_PATTERNS, JoinList(r.namePatterns));
        SetItemText(dialog, IDC_R_REGEX, r.regex);
        SetItemText(dialog, IDC_R_MINSIZE, SizeKb(r.minSizeBytes));
        SetItemText(dialog, IDC_R_MAXSIZE, SizeKb(r.maxSizeBytes));
        if (r.olderThanDays > 0) {
            SetDlgItemInt(dialog, IDC_R_AGE, r.olderThanDays, FALSE);
        }
        SetItemText(dialog, IDC_R_DOMAINS, JoinList(r.sourceDomains));
        SetItemText(dialog, IDC_R_DEST, r.destination);
        UpdateRuleFeedback(dialog, *args);
        return TRUE;
    }
    case WM_COMMAND: {
        if (args == nullptr) {
            return FALSE;
        }
        const int id = LOWORD(wParam);
        if (id >= IDC_R_TOKEN1 && id <= IDC_R_TOKEN5) {
            static const wchar_t* const tokens[] = {L"{yyyy}", L"{MM}", L"{dd}", L"{ext}",
                                                    L"{domain}"};
            const HWND dest = GetDlgItem(dialog, IDC_R_DEST);
            SetFocus(dest);
            SendMessageW(dest, EM_REPLACESEL, TRUE,
                         reinterpret_cast<LPARAM>(tokens[id - IDC_R_TOKEN1]));
            return TRUE;
        }
        switch (id) {
        case IDC_R_BROWSE: {
            std::wstring folder;
            if (PickFolder(dialog, args->app->engine().KnownFolderPaths().documents, folder)) {
                SetItemText(dialog, IDC_R_DEST, folder);
            }
            return TRUE;
        }
        case IDOK: {
            const Rule r = ReadRule(dialog, *args->rule);
            Rule probe = r;
            probe.enabled = true;
            const auto compiled = RuleSet::Compile({probe});
            if (compiled->Rules().empty() || !compiled->Rules()[0].valid) {
                const std::wstring problem = compiled->Rules().empty()
                                                 ? LoadStrCopy(IDS_RULE_INVALID)
                                                 : compiled->Rules()[0].problem;
                ShowError(dialog, problem, 0);
                return TRUE;
            }
            *args->rule = r;
            EndDialog(dialog, IDOK);
            return TRUE;
        }
        case IDCANCEL:
            EndDialog(dialog, IDCANCEL);
            return TRUE;
        default:
            if (HIWORD(wParam) == EN_CHANGE || HIWORD(wParam) == BN_CLICKED) {
                UpdateRuleFeedback(dialog, *args);
            }
            return FALSE;
        }
    }
    default:
        return FALSE;
    }
}

int CALLBACK SheetCallback(HWND sheet, UINT msg, LPARAM) {
    if (msg == PSCB_INITIALIZED) {
        ApplyTitleBarTheme(sheet);
    }
    return 0;
}

} // namespace

bool EditRule(HWND owner, TrayApp& app, Rule& rule) {
    RuleArgs args{&app, &rule};
    return DialogBoxParamW(ModuleInstance(), MAKEINTRESOURCEW(IDD_RULE), owner, &RuleProc,
                           reinterpret_cast<LPARAM>(&args)) == IDOK;
}

HWND CreateSettingsSheet(TrayApp& app, int page) {
    g_sheet = std::make_unique<SheetState>();
    g_sheet->app = &app;
    g_sheet->draft = app.settings();

    PROPSHEETPAGEW pages[4] = {};
    const int templates[4] = {IDD_PAGE_FOLDERS, IDD_PAGE_RULES, IDD_PAGE_ACTIVITY,
                              IDD_PAGE_GENERAL};
    const DLGPROC procs[4] = {&FoldersProc, &RulesProc, &ActivityProc, &GeneralProc};
    for (int i = 0; i < 4; ++i) {
        pages[i].dwSize = sizeof(PROPSHEETPAGEW);
        pages[i].hInstance = ModuleInstance();
        pages[i].pszTemplate = MAKEINTRESOURCEW(templates[i]);
        pages[i].pfnDlgProc = procs[i];
        pages[i].lParam = reinterpret_cast<LPARAM>(g_sheet.get());
    }
    const std::wstring title = LoadStrCopy(IDS_SETTINGS_TITLE);
    PROPSHEETHEADERW header{};
    header.dwSize = sizeof(header);
    header.dwFlags =
        PSH_PROPSHEETPAGE | PSH_MODELESS | PSH_NOCONTEXTHELP | PSH_USEICONID | PSH_USECALLBACK;
    header.hwndParent = nullptr; // own taskbar button, can be found with Alt+Tab
    header.hInstance = ModuleInstance();
    header.pszIcon = MAKEINTRESOURCEW(IDI_TIDY);
    header.pszCaption = title.c_str();
    header.nPages = 4;
    header.nStartPage = static_cast<UINT>(page >= 0 && page < 4 ? page : 0);
    header.ppsp = pages;
    header.pfnCallback = &SheetCallback;
    const INT_PTR sheet = PropertySheetW(&header);
    return sheet > 0 ? reinterpret_cast<HWND>(sheet) : nullptr;
}

void CommitSettingsSheet(TrayApp& app) {
    if (g_sheet) {
        g_sheet->savePosted = false;
        app.SaveSettings(g_sheet->draft, nullptr);
    }
}

void ReleaseSettingsSheet() {
    g_sheet.reset();
}

} // namespace tidy::ui
