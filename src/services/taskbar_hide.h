#pragma once

#include <windows.h>

#include <string>
#include <vector>

namespace xs {

// 纯函数（供单测）：给定任务栏窗口矩形与所在显示器矩形，算出把它整体移出屏幕所需的位移。
// 任务栏在屏幕下半部 → 向下移出；在上半部 → 向上移出。额外留 4px 余量，避免 DWM 圆角/阴影露边。
bool TaskbarOffscreenShift(const RECT& taskbar, const RECT& monitor, LONG* dx, LONG* dy);

// 纯函数（供单测）：ABM_GETSTATE 的返回值里是否带 ABS_AUTOHIDE。
bool TaskbarStateAutoHidden(DWORD state);

// 隐藏系统任务栏的方式：
// - Auto：自动隐藏（ABM_SETSTATE / ABS_AUTOHIDE，鼠标移到屏幕边缘时滑出）
// - Full：完全隐藏（SW_HIDE，Dock 代替；恢复用 SW_SHOW）
enum class TaskbarHideMode { Auto = 0, Full = 1 };

// “Dock 代替任务栏”：隐藏 / 透明化系统任务栏窗口（无注入、无第三方运行时）。
// 隐藏：
// - Auto 用 ABM_SETSTATE(ABS_AUTOHIDE) 让 explorer 自己自动隐藏，恢复用 ABS_ALWAYSONTOP；
// - Full 用 ShowWindow(SW_HIDE) 持久隐藏，恢复用 SW_SHOW（实测 ABS_AUTOHIDE 会被 explorer 接管
//   窗口位置，只有 SW_HIDE 最彻底）。
// 透明化：优先 SetWindowCompositionAttribute（ACCENT_ENABLE_BLURBEHIND，模糊半透明，图标不受影响），
// 失败时退回 WS_EX_LAYERED + SetLayeredWindowAttributes。
// 全部调用都在 UI 线程、非阻塞，是快速消息。
class TaskbarHide {
public:
    // 期望状态：hidden = 是否隐藏；mode = 隐藏方式。返回当前实际是否处于隐藏态。
    bool SetHidden(bool hidden, TaskbarHideMode mode);
    bool hidden() const noexcept { return appliedHidden_; }

    // 任务栏透明化（true = 半透明模糊，false = 恢复不透明）
    bool SetTransparent(bool on);
    bool transparent() const noexcept { return wantTransparent_; }

    // explorer 重启（TaskbarCreated）后调用：旧句柄作废，按期望状态重新应用
    void OnTaskbarRecreated();
    // 分辨率/显示器变化后调用：重新应用隐藏与透明化
    void Reapply();
    // 启动时调用：上一次进程异常退出可能把任务栏留在屏幕外或隐藏状态，这里只做恢复。
    void RecoverIfNeeded();
    // 退出前调用：任务栏必须可见且不透明（无论期望状态如何）
    void RestoreAll();

private:
    struct SavedWindow {
        HWND hwnd = nullptr;
        RECT rect{};
    };

    void Apply();
    void HideNow();
    void RestoreNow();
    bool SetAutoHide(bool on);
    void ApplyTransparency();
    std::vector<SavedWindow> FindTaskbarWindows() const;

    bool wantHidden_ = false;
    TaskbarHideMode wantMode_ = TaskbarHideMode::Full;
    bool wantTransparent_ = false;

    bool appliedHidden_ = false;
    TaskbarHideMode appliedMode_ = TaskbarHideMode::Full;
    std::vector<SavedWindow> saved_;  // 隐藏前记录的任务栏窗口（恢复时逐一 SW_SHOW）
    bool explorerRestarted_ = false;  // 重启后原始矩形已不可信
};

}  // namespace xs
