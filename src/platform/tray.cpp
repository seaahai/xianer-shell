#include "platform/tray.h"

#include <shellapi.h>
#include <strsafe.h>

#include "platform/log.h"

namespace xs {

TrayIcon::~TrayIcon() { Remove(); }

bool TrayIcon::Add(HWND owner, UINT callbackMsg, HICON icon, const wchar_t* tip) {
    nid_ = {};
    nid_.cbSize = sizeof(nid_);
    nid_.hWnd = owner;
    nid_.uID = 1;
    nid_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid_.uCallbackMessage = callbackMsg;
    nid_.hIcon = icon;
    StringCchCopyW(nid_.szTip, ARRAYSIZE(nid_.szTip), tip);

    present_ = Shell_NotifyIconW(NIM_ADD, &nid_) != FALSE;
    if (!present_) log::Line(L"Tray: Shell_NotifyIcon(NIM_ADD) failed, err=%lu", GetLastError());
    return present_;
}

void TrayIcon::Remove() {
    if (!present_) return;
    Shell_NotifyIconW(NIM_DELETE, &nid_);
    present_ = false;
}

}  // namespace xs
