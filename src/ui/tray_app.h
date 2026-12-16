// The UI thread's window: a hidden top-level window that owns the tray icon
// and receives shell, session and inter-instance messages.
#pragma once

#include "core/engine.h"
#include "tray_icon.h"

namespace tidy::ui {

class TrayApp {
  public:
    TrayApp(Engine& engine, bool headless);
    ~TrayApp();
    TrayApp(const TrayApp&) = delete;
    TrayApp& operator=(const TrayApp&) = delete;

    // Registers the window class, creates the window and (unless headless)
    // adds the tray icon. Returns false if the window cannot be created.
    bool Create();

    // Runs the message loop until the window is destroyed; returns the exit code.
    int Run();

    HWND Window() const { return hwnd_; }

  private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) noexcept;

    void AddTrayIcon();
    void ShowContextMenu(POINT anchor);
    void OnShowRequest(const wchar_t* source);

    Engine& engine_;
    const bool headless_;
    HWND hwnd_ = nullptr;
    HICON icon_ = nullptr;
    bool ownsIcon_ = false;
    UINT taskbarCreatedMsg_ = 0;
    TrayIcon tray_;
};

} // namespace tidy::ui
