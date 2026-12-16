// One notification-area icon (FR-U1).
#pragma once

#include "core/win.h"

#include <shellapi.h>

#include <string>
#include <string_view>

namespace tidy::ui {

class TrayIcon {
  public:
    // Adds the icon, or adds it again after Explorer restarted (TaskbarCreated).
    // Returns false if the shell refused; the caller retries on TaskbarCreated.
    bool Add(HWND owner, UINT callbackMessage, HICON icon, std::wstring_view tip);
    bool Readd();
    void Remove();
    // State change: new icon and tooltip (no-op when not shown).
    void Update(HICON icon, std::wstring_view tip);
    // Balloon notification; silent, respects Windows "quiet time" and Focus assist.
    void Notify(std::wstring_view title, std::wstring_view text);
    // Screen rectangle of the icon (for anchoring the popup).
    bool GetRect(RECT& rect) const;

    bool Visible() const { return added_; }
    bool UsingGuid() const { return useGuid_; }

  private:
    NOTIFYICONDATAW Identity() const;
    bool AddOnce();

    HWND owner_ = nullptr;
    UINT callbackMessage_ = 0;
    HICON icon_ = nullptr;
    std::wstring tip_;
    bool added_ = false;
    bool useGuid_ = true;
};

} // namespace tidy::ui
