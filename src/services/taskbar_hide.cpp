#include "services/taskbar_hide.h"

#include <shellapi.h>

#include "platform/log.h"

namespace xs {

bool TaskbarOffscreenShift(const RECT& taskbar, const RECT& monitor, LONG* dx, LONG* dy) {
    if (!dx || !dy) return false;
    *dx = 0;
    *dy = 0;
    if (taskbar.right <= taskbar.left || taskbar.bottom <= taskbar.top) return false;
    if (monitor.right <= monitor.left || monitor.bottom <= monitor.top) return false;
    const LONG h = taskbar.bottom - taskbar.top;
    // 任务栏中心在显示器中点以下 → 底部停靠，向下移出；在上半部 → 向上移出。额外留 4px 余量。
    const bool bottomDocked = (taskbar.top + taskbar.bottom) >= (monitor.top + monitor.bottom);
    *dy = bottomDocked ? (h + 4) : -(h + 4);
    return true;
}

bool TaskbarStateAutoHidden(DWORD state) { return (state & ABS_AUTOHIDE) != 0; }

std::vector<TaskbarHide::SavedWindow> TaskbarHide::FindTaskbarWindows() const {
    std::vector<SavedWindow> out;
    const wchar_t* classes[] = {L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd"};
    for (const wchar_t* cls : classes) {
        HWND hwnd = nullptr;
        while ((hwnd = FindWindowExW(nullptr, hwnd, cls, nullptr)) != nullptr) {
            RECT rc{};
            if (GetWindowRect(hwnd, &rc) && (rc.right > rc.left) && (rc.bottom > rc.top)) {
                out.push_back(SavedWindow{hwnd, rc});
            }
        }
    }
    return out;
}

// 实测（Windows 11 build 26300，参考机器）：
// - ABM_SETSTATE(ABS_AUTOHIDE)：explorer 接管窗口位置，摆回底部 2px 残影；
// - 裸 SetWindowPos 移位：explorer 立即把窗口摆回原位（隐藏后移位也会被拒绝，rect 不变）；
// - ShowWindow(SW_HIDE)：持久隐藏直到我们 SW_SHOW，恢复精确。
// 所以这里只做 SW_HIDE/SW_SHOW。任务栏自身的 AppBar 预留保持不变（Dock 的条带高度
// 与任务栏可见时一致，行为可预期）。
void TaskbarHide::HideNow() {
    std::vector<SavedWindow> windows = FindTaskbarWindows();
    if (windows.empty()) {
        log::Line(L"Taskbar: hide requested but no taskbar window found");
        return;
    }
    if (explorerRestarted_) {
        saved_.clear();
        explorerRestarted_ = false;
    }
    if (saved_.empty()) saved_ = windows;  // 记录原始状态（恢复时逐一 SW_SHOW）

    int hidden = 0;
    for (const SavedWindow& w : windows) {
        if (ShowWindow(w.hwnd, SW_HIDE) != 0) ++hidden;
    }
    hidden_ = true;
    log::Line(L"Taskbar: hidden (%d/%zu window(s))", hidden, windows.size());
}

void TaskbarHide::RestoreNow() {
    if (saved_.empty() && !hidden_) return;
    int shown = 0;
    for (const SavedWindow& w : saved_) {
        if (!IsWindow(w.hwnd)) continue;
        if (ShowWindow(w.hwnd, SW_SHOW)) ++shown;
    }
    saved_.clear();
    hidden_ = false;
    log::Line(L"Taskbar: restored (%d window(s) shown again)", shown);
}

bool TaskbarHide::SetHidden(bool hidden) {
    if (hidden == hidden_) return hidden_;
    if (hidden) {
        HideNow();
    } else {
        RestoreNow();
    }
    return hidden_;
}

void TaskbarHide::OnTaskbarRecreated() {
    // explorer 重启：旧窗口句柄与位置全部作废；仍处于隐藏态时马上重新应用
    saved_.clear();
    explorerRestarted_ = true;
    if (hidden_) {
        HideNow();
        log::Line(L"Taskbar: re-applied after explorer restart");
    }
}

void TaskbarHide::RecoverIfNeeded() {
    // 只做位置/可见性恢复（上次进程崩溃可能把任务栏留在屏幕外或隐藏状态）；
    // 随后的 SetHidden(want) 会按设置重新统一管理。
    int fixed = 0;
    for (const SavedWindow& w : FindTaskbarWindows()) {
        if (!IsWindowVisible(w.hwnd)) {
            ShowWindow(w.hwnd, SW_SHOW);
            ++fixed;
            continue;
        }
        HMONITOR mon = MonitorFromWindow(w.hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        RECT monitorRect = w.rect;
        if (mon && GetMonitorInfoW(mon, &mi)) monitorRect = mi.rcMonitor;
        const LONG h = w.rect.bottom - w.rect.top;
        const bool aboveTop = w.rect.bottom <= monitorRect.top;
        const bool belowBottom = w.rect.top >= monitorRect.bottom;
        if (aboveTop || belowBottom) {
            const LONG y = belowBottom ? (monitorRect.bottom - h) : monitorRect.top;
            if (SetWindowPos(w.hwnd, nullptr, w.rect.left, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE)) {
                ++fixed;
            }
        }
    }
    if (fixed) log::Line(L"Taskbar: recovered %d window(s) left hidden/off-screen by a previous run", fixed);
}

}  // namespace xs
