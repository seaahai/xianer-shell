#include "services/taskbar_hide.h"

#include <shellapi.h>

#include <cstdint>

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
// - 裸 SetWindowPos 移位：explorer 立即把窗口摆回原位（隐藏后移位也会被拒绝，rect 不变）；
// - ShowWindow(SW_HIDE)：隐藏持久，但系统任务栏的 UIA 子树会整个消失，隐藏后托盘区镜像与任务栏项镜像
//   都没法扫描（Dock 只剩 EnumWindows 的运行窗口）；
// - WS_EX_LAYERED + SetLayeredWindowAttributes(alpha = 0)（再加 WS_EX_TRANSPARENT 鼠标穿透）：
//   视觉上完全隐藏且鼠标点击穿透，窗口仍算可见，UIA 树保持完整（托盘 Invoke、开始按钮 Toggle 都有效），
//   所以 Full 用分层透明隐藏，恢复时还原原扩展样式与不透明度。
// - ABM_SETSTATE(ABS_AUTOHIDE)：进入系统自带的自动隐藏（鼠标碰到屏幕边缘滑出）。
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
    if (saved_.empty()) saved_ = windows;  // 记录原始窗口与扩展样式（恢复时逐一还原）

    int hidden = 0;
    for (SavedWindow& w : saved_) {
        if (!IsWindow(w.hwnd)) continue;
        if (!IsWindowVisible(w.hwnd)) ShowWindow(w.hwnd, SW_SHOWNOACTIVATE);
        if (!w.layeredHidden) {
            w.exStyle = GetWindowLongPtrW(w.hwnd, GWL_EXSTYLE);
            const LONG_PTR layered = w.exStyle | WS_EX_LAYERED | WS_EX_TRANSPARENT;
            if (layered != w.exStyle) SetWindowLongPtrW(w.hwnd, GWL_EXSTYLE, layered);
        }
        if (SetLayeredWindowAttributes(w.hwnd, 0, 0, LWA_ALPHA)) {
            w.layeredHidden = true;
            ++hidden;
        }
    }
    log::Line(L"Taskbar: hidden (%d/%zu window(s), layered alpha 0)", hidden, saved_.size());
}

void TaskbarHide::RestoreNow() {
    if (saved_.empty() && !appliedHidden_) return;
    int shown = 0;
    for (SavedWindow& w : saved_) {
        if (!IsWindow(w.hwnd)) continue;
        if (!IsWindowVisible(w.hwnd)) ShowWindow(w.hwnd, SW_SHOW);
        if (w.layeredHidden) {
            SetLayeredWindowAttributes(w.hwnd, 0, 255, LWA_ALPHA);
            SetWindowLongPtrW(w.hwnd, GWL_EXSTYLE, w.exStyle);
            w.layeredHidden = false;
        }
        ++shown;
    }
    saved_.clear();
    log::Line(L"Taskbar: restored (%d window(s) shown again)", shown);
}

bool TaskbarHide::SetAutoHide(bool on) {
    APPBARDATA abd{};
    abd.cbSize = sizeof(abd);
    abd.hWnd = FindWindowW(L"Shell_TrayWnd", nullptr);
    abd.lParam = on ? ABS_AUTOHIDE : ABS_ALWAYSONTOP;
    const bool ok = SHAppBarMessage(ABM_SETSTATE, &abd) != 0;
    log::Line(L"Taskbar: auto-hide %ls (%ls)", on ? L"on" : L"off", ok ? L"ok" : L"failed");
    return ok;
}

void TaskbarHide::Apply() {
    // 先撤销已应用的隐藏（切换模式或关闭时都要回到可见状态，再按新期望应用）
    if (appliedHidden_) {
        if (appliedMode_ == TaskbarHideMode::Auto) {
            SetAutoHide(false);
        } else {
            RestoreNow();
        }
        appliedHidden_ = false;
    }
    if (wantHidden_) {
        if (wantMode_ == TaskbarHideMode::Auto) {
            appliedHidden_ = SetAutoHide(true);
            appliedMode_ = TaskbarHideMode::Auto;
        } else {
            HideNow();
            appliedHidden_ = true;
            appliedMode_ = TaskbarHideMode::Full;
        }
    }
}

bool TaskbarHide::SetHidden(bool hidden, TaskbarHideMode mode) {
    wantHidden_ = hidden;
    wantMode_ = mode;
    Apply();
    return appliedHidden_;
}

void TaskbarHide::OnTaskbarRecreated() {
    // explorer 重启：旧窗口句柄作废，任务栏回到可见状态；按期望状态重新应用
    saved_.clear();
    explorerRestarted_ = true;
    appliedHidden_ = false;
    Apply();
    log::Line(L"Taskbar: re-applied after explorer restart");
}

void TaskbarHide::Reapply() {
    // 分辨率/显示器变化可能让任务栏恢复位置：按期望状态重新应用
    Apply();
}

void TaskbarHide::RecoverIfNeeded() {
    // 只做可见性/透明度/位置恢复（上次进程崩溃可能把任务栏留在隐藏、全透明或屏幕外状态）；
    // 随后的 SetHidden(want) 会按设置重新统一管理。
    int fixed = 0;
    for (const SavedWindow& w : FindTaskbarWindows()) {
        if (!IsWindowVisible(w.hwnd)) {
            ShowWindow(w.hwnd, SW_SHOW);
            ++fixed;
            // 旧版用 SW_HIDE：继续往下检查透明确认没有叠加的分层隐藏
        }
        const LONG_PTR ex = GetWindowLongPtrW(w.hwnd, GWL_EXSTYLE);
        if (ex & WS_EX_LAYERED) {
            BYTE alpha = 255;
            DWORD flags = 0;
            if (GetLayeredWindowAttributes(w.hwnd, nullptr, &alpha, &flags) && (flags & LWA_ALPHA) && alpha == 0) {
                SetLayeredWindowAttributes(w.hwnd, 0, 255, LWA_ALPHA);
                SetWindowLongPtrW(w.hwnd, GWL_EXSTYLE, ex & ~static_cast<LONG_PTR>(WS_EX_LAYERED | WS_EX_TRANSPARENT));
                ++fixed;
                continue;
            }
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

void TaskbarHide::RestoreAll() {
    SetFullWorkArea(false);
    wantHidden_ = false;
    Apply();
}

void TaskbarHide::SetFullWorkArea(bool full) {
    RECT cur{};
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &cur, 0)) return;
    if (full) {
        HMONITOR mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (!mon || !GetMonitorInfoW(mon, &mi)) return;
        const LONG bottom = mi.rcMonitor.bottom;
        if (cur.bottom >= bottom) {
            // 工作区已经是整屏（例如任务栏本就自动隐藏），记下状态以便关闭时无需恢复
            if (!workAreaOverridden_) {
                savedWorkArea_ = cur;
                overriddenBottom_ = cur.bottom;
                workAreaOverridden_ = true;
            }
            return;
        }
        if (!workAreaOverridden_) {
            savedWorkArea_ = cur;
            overriddenBottom_ = bottom;
            workAreaOverridden_ = true;
        }
        RECT want = cur;
        want.bottom = bottom;
        if (SystemParametersInfoW(SPI_SETWORKAREA, 0, &want, SPIF_UPDATEINIFILE)) {
            log::Line(L"WorkArea: extended to %ld (floating Dock)", bottom);
        } else {
            log::Line(L"WorkArea: extend failed: %lu", GetLastError());
        }
        return;
    }
    if (!workAreaOverridden_) return;
    workAreaOverridden_ = false;
    // 只有工作区仍是我们扩展后的值才恢复；中途 AppBar 管理器若已重算（Dock 重新注册占位等），以系统结果为准
    if (cur.bottom == overriddenBottom_ && savedWorkArea_.bottom > savedWorkArea_.top) {
        SystemParametersInfoW(SPI_SETWORKAREA, 0, &savedWorkArea_, SPIF_UPDATEINIFILE);
        log::Line(L"WorkArea: restored to %ld", savedWorkArea_.bottom);
    }
}

}  // namespace xs
