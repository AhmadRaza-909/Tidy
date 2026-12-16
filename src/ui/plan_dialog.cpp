// Dry-run list (FR-D4 organize existing files, approvals, FR-C3 cleanup
// preview): shows exactly what would happen and requires confirmation.
#include "dialogs.h"

#include "resource.h"
#include "strings.h"
#include "ui_util.h"

#include "core/path.h"
#include "core/text.h"

namespace tidy::ui {
namespace {

constexpr std::size_t kMaxRows = 2000; // the plan itself is not truncated

struct PlanArgs {
    PlanKind kind;
    const OrganizePlan* plan;
};

INT_PTR CALLBACK PlanProc(HWND dialog, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_INITDIALOG: {
        const auto* args = reinterpret_cast<const PlanArgs*>(lParam);
        const OrganizePlan& plan = *args->plan;
        const bool cleanup = args->kind == PlanKind::Cleanup;
        ApplyTitleBarTheme(dialog);
        const UINT title = cleanup                           ? IDS_PLAN_CLEANUP_TITLE
                           : args->kind == PlanKind::Approve ? IDS_PLAN_APPROVE_TITLE
                                                             : IDS_PLAN_ORGANIZE_TITLE;
        SetWindowTextW(dialog, LoadStrCopy(title).c_str());

        std::wstring count;
        AppendDecimal(count, plan.moves.size());
        std::wstring summary;
        if (plan.moves.empty()) {
            summary = LoadStrCopy(IDS_PLAN_EMPTY);
        } else if (cleanup) {
            summary = Format(IDS_PLAN_CLEANUP_SUMMARY, {count, FormatSize(plan.bytes)});
        } else if (args->kind == PlanKind::Organize) {
            summary = DescribePlan(plan);
        } else {
            summary = Format(IDS_APPROVALS, {count});
        }
        SetItemText(dialog, IDC_PLAN_SUMMARY, summary);
        const UINT button = cleanup                           ? IDS_PLAN_CLEANUP_BUTTON
                            : args->kind == PlanKind::Approve ? IDS_PLAN_APPROVE_BUTTON
                                                              : IDS_PLAN_ORGANIZE_BUTTON;
        SetItemText(dialog, IDOK, Format(button, {count}));
        EnableItem(dialog, IDOK, !plan.moves.empty());

        const HWND list = GetDlgItem(dialog, IDC_PLAN_LIST);
        ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        AddColumn(list, 0, IDS_COL_FILE, 120);
        AddColumn(list, 1, cleanup ? IDS_COL_SIZE : IDS_COL_RULE, cleanup ? 50 : 60);
        AddColumn(list, 2, cleanup ? IDS_COL_FOLDER : IDS_COL_DESTINATION, 140);
        SendMessageW(list, WM_SETREDRAW, FALSE, 0);
        for (std::size_t i = 0; i < plan.moves.size() && i < kMaxRows; ++i) {
            const PlannedMove& m = plan.moves[i];
            const int row = AddRow(list, static_cast<int>(i), FileNameOf(m.source));
            SetCell(list, row, 1, cleanup ? FormatSize(m.size) : m.rule);
            SetCell(list, row, 2, cleanup ? std::wstring(ParentOf(m.source)) : m.destinationDir);
        }
        SendMessageW(list, WM_SETREDRAW, TRUE, 0);
        return TRUE;
    }
    case WM_COMMAND:
        if (LOWORD(wParam) == IDOK || LOWORD(wParam) == IDCANCEL) {
            EndDialog(dialog, LOWORD(wParam));
            return TRUE;
        }
        return FALSE;
    default:
        return FALSE;
    }
}

} // namespace

bool ShowPlanDialog(HWND owner, PlanKind kind, const OrganizePlan& plan) {
    PlanArgs args{kind, &plan};
    return DialogBoxParamW(ModuleInstance(), MAKEINTRESOURCEW(IDD_PLAN), owner, &PlanProc,
                           reinterpret_cast<LPARAM>(&args)) == IDOK;
}

} // namespace tidy::ui
