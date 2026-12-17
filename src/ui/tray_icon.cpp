#include "tray_icon.h"

#include "app_ids.h"

namespace tidy::ui {
namespace {

template <std::size_t N> void CopyTruncated(wchar_t (&dest)[N], std::wstring_view src) {
    const std::size_t count = src.size() < N - 1 ? src.size() : N - 1;
    for (std::size_t i = 0; i < count; ++i) {
        dest[i] = src[i];
    }
    dest[count] = L'\0';
}

} // namespace

bool TrayIcon::Add(HWND owner, UINT callbackMessage, HICON icon, std::wstring_view tip) {
    owner_ = owner;
    callbackMessage_ = callbackMessage;
    icon_ = icon;
    tip_.assign(tip);
    return Readd();
}

bool TrayIcon::Readd() {
    added_ = false;
    if (useGuid_) {
        // An instance that crashed can leave its icon registered under our
        // GUID until Explorer notices; adding over it would fail.
        NOTIFYICONDATAW stale = Identity();
        Shell_NotifyIconW(NIM_DELETE, &stale);
        if (AddOnce()) {
            return true;
        }
        // No taskbar yet (Tidy started before Explorer at sign-in): keep the
        // GUID and wait for TaskbarCreated.
        if (FindWindowW(L"Shell_TrayWnd", nullptr) == nullptr) {
            return false;
        }
        // The taskbar exists but refused the GUID. The shell ties a GUID icon
        // to the path of the executable that first registered it, so a moved
        // or copied tidy.exe (portable use) cannot reuse it. Fall back to a
        // plain numeric ID for this run; only position memory is lost.
        useGuid_ = false;
    }
    return AddOnce();
}

void TrayIcon::Remove() {
    if (!added_) {
        return;
    }
    NOTIFYICONDATAW nid = Identity();
    Shell_NotifyIconW(NIM_DELETE, &nid);
    added_ = false;
}

void TrayIcon::Update(HICON icon, std::wstring_view tip) {
    icon_ = icon;
    tip_.assign(tip);
    if (!added_) {
        return;
    }
    NOTIFYICONDATAW nid = Identity();
    nid.uFlags |= NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    nid.hIcon = icon_;
    CopyTruncated(nid.szTip, tip_);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void TrayIcon::Notify(std::wstring_view title, std::wstring_view text) {
    if (!added_) {
        return;
    }
    NOTIFYICONDATAW nid = Identity();
    nid.uFlags |= NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO | NIIF_NOSOUND | NIIF_RESPECT_QUIET_TIME;
    CopyTruncated(nid.szInfoTitle, title);
    CopyTruncated(nid.szInfo, text);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

bool TrayIcon::GetRect(RECT& rect) const {
    if (!added_) {
        return false;
    }
    NOTIFYICONIDENTIFIER id{};
    id.cbSize = sizeof(id);
    id.hWnd = owner_;
    if (useGuid_) {
        id.guidItem = kTrayIconGuid;
    } else {
        id.uID = kTrayIconId;
    }
    return SUCCEEDED(Shell_NotifyIconGetRect(&id, &rect));
}

NOTIFYICONDATAW TrayIcon::Identity() const {
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = owner_;
    if (useGuid_) {
        nid.uFlags = NIF_GUID;
        nid.guidItem = kTrayIconGuid;
    } else {
        nid.uID = kTrayIconId;
    }
    return nid;
}

bool TrayIcon::AddOnce() {
    NOTIFYICONDATAW nid = Identity();
    nid.uFlags |= NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    nid.uCallbackMessage = callbackMessage_;
    nid.hIcon = icon_;
    CopyTruncated(nid.szTip, tip_);
    if (!Shell_NotifyIconW(NIM_ADD, &nid)) {
        return false;
    }
    // Version 4 callbacks: NIN_SELECT / NIN_KEYSELECT for activation and
    // WM_CONTEXTMENU with the anchor point in wParam, for mouse and keyboard.
    nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &nid);
    added_ = true;
    return true;
}

} // namespace tidy::ui
