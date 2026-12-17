// Tidy's windows other than the tray: popup, settings, rule editor, first-run
// wizard and the dry-run list. All are dialog templates in resources.rc, so
// they get keyboard navigation, mnemonics, screen-reader names from their
// labels, and per-monitor DPI scaling from the system.
#pragma once

#include "core/organize.h"
#include "core/settings.h"
#include "core/win.h"

namespace tidy::ui {

class TrayApp;

enum class PlanKind {
    Organize,
    Approve,
    Cleanup
};

// Popup (section 5.2). Modeless; destroys itself when it loses activation.
HWND CreatePopup(TrayApp& app);
// Anchors the popup next to the tray icon, inside the work area.
void PositionPopup(HWND popup, const RECT* trayIcon);

// Settings window (section 5.3): modeless property sheet with four pages.
HWND CreateSettingsSheet(TrayApp& app, int page);
// Saves the sheet's draft (posted once per OK/Apply as kMsgSaveSettings).
void CommitSettingsSheet(TrayApp& app);
// Frees the draft after the sheet window was destroyed (FR-U3).
void ReleaseSettingsSheet();

// Rule editor; returns true if the user pressed OK with a valid rule.
bool EditRule(HWND owner, TrayApp& app, Rule& rule);

// Dry-run list (FR-D4, FR-C3); returns true if the user confirmed.
bool ShowPlanDialog(HWND owner, PlanKind kind, const OrganizePlan& plan);

// First-run wizard (FR-D3); returns true when finished or skipped (settings
// filled in), false when cancelled.
bool RunSetupWizard(TrayApp& app, Settings& settings);
// Cancels the wizard if it is open (Tidy is exiting).
void CancelSetupWizard();

} // namespace tidy::ui
