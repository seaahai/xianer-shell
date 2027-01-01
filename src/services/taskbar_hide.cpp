#include "services/taskbar_hide.h"

#include <shellapi.h>

#include <cstdint>

#include "platform/log.h"

namespace xs {
namespace {

// Windows 未公开的窗口合成属性接口（user32!SetWindowCompositionAttribute，Win10/11 均可用）。
// 用于让任务栏半透明模糊（ACCENT_ENABLE_BLURBEHIND），不改变窗口位置、不影响图标清晰度。
struct AccentPolicy {
    DWORD accentState;
    DWORD accentFlags;
    DWORD gradientColor;
    DWORD animationId;
};
struct WindowCompositionAttributeData {
    DWORD attrib;
    void* data;
    SIZE_T size;
};
constexpr DWORD kAccentDisabled = 0;
constexpr DWORD kAccentEnableBlurBehind = 3;
constexpr DWORD kWindowCompositionAttributeAccentPolicy = 19;

using SetWindowCompositionAttributeFn = BOOL(WINAPI*)(HWND, WindowCompositionAttributeData*);
SetWindowCompositionAttributeFn GetSetWindowCompositionAttribute() {
    static SetWindowCompositionAttributeFn fn = [] {
        HMODULE user32 = GetModuleHandleW(L"user32.dll");
        return user32 ? reinterpret_cast<SetWindowCompositionAttributeFn>(
                            GetProcAddress(user32, "SetWindowCompositionAttribute"))
                      : nullptr;
    }();
    return fn;
}

// 让单个任务栏窗口透明/恢复；返回是否成功。
bool ApplyWindowTransparency(HWND hwnd, bool on) {
    if (!IsWindow(hwnd)) return false;
    if (const auto fn = GetSetWindowCompositionAttribute()) {
        AccentPolicy policy{};
        policy.accentState = on ? kAccentEnableBlurBehind : kAccentDisabled;
        policy.accentFlags = on ? 2 : 0;  // 2 = 绘制所有边（让模糊铺满整个窗口）
        policy.gradientColor = 0;
        WindowCompositionAttributeData data{kWindowCompositionAttributeAccentPolicy, &policy, sizeof(policy)};
        if (fn(hwnd, &data)) return true;
    }
    // 兜底：WS_EX_LAYERED 分层窗口整体半透明（图标也会一起变淡，仅在合成接口不可用时使用）
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (on) {
        if ((style & WS_EX_LAYERED) == 0) SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style | WS_EX_LAYERED);
        return SetLayeredWindowAttributes(hwnd, 0, 190, LWA_ALPHA) != 0;
    }
    if ((style & WS_EX_LAYERED) != 0) {
        SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style & ~static_cast<LONG_PTR>(WS_EX_LAYERED));
        return true;
    }
    return true;
}

}  // namespace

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
// - ShowWindow(SW_HIDE)：持久隐藏直到我们 SW_SHOW，恢复精确；
// - ABM_SETSTATE(ABS_AUTOHIDE)：进入系统自带的自动隐藏（鼠标碰到屏幕边缘滑出）。
// 所以 Full 做 SW_HIDE/SW_SHOW，Auto 做 ABM_SETSTATE。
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
    if (saved_.empty()) saved_ = windows;  // 记录原始窗口（恢复时逐一 SW_SHOW）

    int hidden = 0;
    for (const SavedWindow& w : windows) {
        if (ShowWindow(w.hwnd, SW_HIDE) != 0) ++hidden;
    }
    log::Line(L"Taskbar: hidden (%d/%zu window(s))", hidden, windows.size());
}

void TaskbarHide::RestoreNow() {
    if (saved_.empty() && !appliedHidden_) return;
    int shown = 0;
    for (const SavedWindow& w : saved_) {
        if (!IsWindow(w.hwnd)) continue;
        if (ShowWindow(w.hwnd, SW_SHOW)) ++shown;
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

void TaskbarHide::ApplyTransparency() {
    int ok = 0;
    int total = 0;
    for (const SavedWindow& w : FindTaskbarWindows()) {
        ++total;
        if (ApplyWindowTransparency(w.hwnd, wantTransparent_)) ++ok;
    }
    log::Line(L"Taskbar: transparent %ls (%d/%d)", wantTransparent_ ? L"on" : L"off", ok, total);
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
    ApplyTransparency();
}

bool TaskbarHide::SetHidden(bool hidden, TaskbarHideMode mode) {
    wantHidden_ = hidden;
    wantMode_ = mode;
    Apply();
    return appliedHidden_;
}

bool TaskbarHide::SetTransparent(bool on) {
    if (wantTransparent_ == on) return true;
    wantTransparent_ = on;
    ApplyTransparency();
    return true;
}

void TaskbarHide::OnTaskbarRecreated() {
    // explorer 重启：旧窗口句柄作废，任务栏回到可见且不透明；按期望状态重新应用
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

void TaskbarHide::RestoreAll() {
    wantHidden_ = false;
    wantTransparent_ = false;
    Apply();
}

}  // namespace xs
