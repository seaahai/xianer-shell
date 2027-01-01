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

// “Dock 代替任务栏”：隐藏系统任务栏窗口（无注入、无第三方运行时）。
// 隐藏：
// - Auto 用 ABM_SETSTATE(ABS_AUTOHIDE) 让 explorer 自己自动隐藏，恢复用 ABS_ALWAYSONTOP；
// - Full 把任务栏窗口设为分层透明（WS_EX_LAYERED + WS_EX_TRANSPARENT，alpha 0，鼠标穿透）：
//   视觉上完全消失（Dock 代替），但窗口仍算可见，系统任务栏的 XAML/UIA 树保持可用——
//   Dock 上的任务栏项镜像、托盘区镜像与开始按钮在隐藏任务栏后依然能扫描和点击；
//   恢复时还原原来的扩展样式与不透明度。
// 说明：Win11 22H2+ 的任务栏由 XAML 渲染，外部进程无法改变其背景透明度（SetWindowCompositionAttribute
// 等旧接口会被系统忽略），因此不提供任务栏透明化功能。
// 全部调用都在 UI 线程、非阻塞，是快速消息。
class TaskbarHide {
public:
    // 期望状态：hidden = 是否隐藏；mode = 隐藏方式。返回当前实际是否处于隐藏态。
    bool SetHidden(bool hidden, TaskbarHideMode mode);
    bool hidden() const noexcept { return appliedHidden_; }

    // explorer 重启（TaskbarCreated）后调用：旧句柄作废，按期望状态重新应用
    void OnTaskbarRecreated();
    // 分辨率/显示器变化后调用：重新应用隐藏
    void Reapply();
    // 启动时调用：上一次进程异常退出可能把任务栏留在屏幕外或隐藏状态，这里只做恢复。
    void RecoverIfNeeded();
    // 退出前调用：任务栏必须可见（无论期望状态如何）
    void RestoreAll();
    // 浮动 Dock 联动：系统任务栏完全隐藏（分层透明）后窗口仍占着底部工作区，
    // 把主显示器工作区临时扩展到屏幕底边，让最大化的窗口能铺到屏幕最下面；关闭时恢复。
    void SetFullWorkArea(bool full);

private:
    struct SavedWindow {
        HWND hwnd = nullptr;
        RECT rect{};
        LONG_PTR exStyle = 0;      // 隐藏前的扩展样式（恢复时原样还原）
        bool layeredHidden = false;  // 是否由我们设成透明隐藏
    };

    void Apply();
    void HideNow();
    void RestoreNow();
    bool SetAutoHide(bool on);
    std::vector<SavedWindow> FindTaskbarWindows() const;

    bool wantHidden_ = false;
    TaskbarHideMode wantMode_ = TaskbarHideMode::Full;

    bool appliedHidden_ = false;
    TaskbarHideMode appliedMode_ = TaskbarHideMode::Full;
    std::vector<SavedWindow> saved_;  // 隐藏前记录的任务栏窗口（恢复时逐一 SW_SHOW）
    bool explorerRestarted_ = false;  // 重启后原始矩形已不可信
    bool workAreaOverridden_ = false; // 工作区已临时扩展到屏幕底边（浮动显示联动）
    RECT savedWorkArea_{};            // 扩展前的工作区
    LONG overriddenBottom_ = 0;       // 扩展后的工作区底边
};

}  // namespace xs
