// The UI controller (SPEC.md section 5). Owns the hidden top-level window,
// the tray icon, the global hotkey and the lazily created popup, settings
// and wizard windows. It is the only UI code that talks to the engine, and
// only through tidy::Engine's public interface.
#pragma once

#include "core/engine.h"
#include "core/settings.h"
#include "tray_icon.h"

#include <string>
#include <vector>

namespace tidy::ui {

struct AppConfig {
    Settings settings;
    std::wstring configPath; // empty: settings cannot be saved
    std::wstring dataDir;
    bool portable = false;
    bool headless = false;
    std::vector<std::wstring> warnings; // from loading config.json
};

// Engine -> UI notifications, coalesced into one posted window message.
class EngineBridge final : public EngineObserver {
  public:
    void Attach(HWND window) { window_ = window; }
    void OnEngineChanged() override;
    void Handled() { InterlockedExchange(&posted_, 0); }

  private:
    HWND window_ = nullptr;
    volatile long posted_ = 0;
};

class TrayApp {
  public:
    TrayApp(Engine& engine, EngineBridge& bridge, AppConfig config);
    ~TrayApp();
    TrayApp(const TrayApp&) = delete;
    TrayApp& operator=(const TrayApp&) = delete;

    bool Create();
    int Run();
    HWND Window() const { return hwnd_; }

    // --- used by the popup, settings and wizard windows ---
    Engine& engine() { return engine_; }
    const Settings& settings() const { return config_.settings; }
    const AppConfig& config() const { return config_; }
    // Saves config.json (atomically), hot-reloads the engine and applies the
    // UI-side settings (tray icon, hotkey, start with Windows).
    bool SaveSettings(const Settings& settings, HWND owner);

    void ShowPopup();
    void TogglePopup();
    void OpenSettings(int page);
    void OpenOrganize(HWND owner);
    void OpenApprovals(HWND owner);
    void RunWizard();
    void HideTrayIcon(HWND owner);
    void RestoreTrayIcon();
    void Refresh(); // re-read engine state into the icon and open windows

    // Window lifetime accounting (FR-U3): EcoQoS is off while a window is
    // open; the working set is trimmed when the last one closes.
    void WindowOpened(HWND window);
    void WindowClosed(HWND window);

  private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) noexcept;

    void AddTrayIcon();
    void UpdateTrayIcon();
    void ShowContextMenu(POINT anchor);
    void RegisterPopupHotkey();
    void ApplyUiSettings(const Settings& previous);
    void NotifyMoves();
    HICON StateIcon(int resource);
    void AfterModal();

    Engine& engine_;
    EngineBridge& bridge_;
    AppConfig config_;
    HWND hwnd_ = nullptr;
    HWND popup_ = nullptr;
    HWND settings_ = nullptr;
    bool wizardOpen_ = false;
    bool quitting_ = false; // WM_DESTROY seen; re-post WM_QUIT after nested modal loops
    int openWindows_ = 0;
    HICON icons_[3] = {};
    UINT taskbarCreatedMsg_ = 0;
    TrayIcon tray_;
    bool hotkeyRegistered_ = false;
    std::uint64_t lastNotifiedId_ = 0;
    std::uint64_t summaryCount_ = 0;
};

} // namespace tidy::ui
