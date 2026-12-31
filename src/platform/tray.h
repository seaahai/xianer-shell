#pragma once

#include <windows.h>
#include <shellapi.h>

namespace xs {

// 托盘图标：只做注册、移除与事件分发，不参与任何渲染。
class TrayIcon {
public:
    TrayIcon() = default;
    ~TrayIcon();

    TrayIcon(const TrayIcon&) = delete;
    TrayIcon& operator=(const TrayIcon&) = delete;

    bool Add(HWND owner, UINT callbackMsg, HICON icon, const wchar_t* tip);
    void Remove();

private:
    NOTIFYICONDATAW nid_{};
    bool present_ = false;
};

}  // namespace xs
