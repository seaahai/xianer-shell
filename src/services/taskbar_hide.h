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

// “Dock 代替任务栏”：把系统任务栏窗口 ShowWindow(SW_HIDE) 隐藏（无注入、无第三方运行时）。
// 实测 ABS_AUTOHIDE 会被 explorer 接管窗口位置（2px 残影）、移位会被立即纠正，
// 只有 SW_HIDE 能持久；恢复用 SW_SHOW。任务栏自身的 AppBar 预留保持不变。
// - SetHidden(true)：记录任务栏窗口（Shell_TrayWnd / Shell_SecondaryTrayWnd）→ SW_HIDE；
// - SetHidden(false)：SW_SHOW 还原；
// - OnTaskbarRecreated()：explorer 重启（TaskbarCreated）后重新应用；
// - RecoverIfNeeded()：启动时修复上次异常退出遗留的隐藏/屏幕外任务栏；
// - 全部调用都在 UI 线程、非阻塞：ShowWindow/SetWindowPos 都是快速消息。
class TaskbarHide {
public:
    // 期望状态（设置项 && Dock 可见）；返回实际是否处于隐藏态。
    bool SetHidden(bool hidden);
    bool hidden() const noexcept { return hidden_; }
    // explorer 重启后重新应用期望状态（由 App 在 TaskbarCreated 里调用）。
    void OnTaskbarRecreated();
    // 启动时调用：上一次进程异常退出可能把任务栏留在屏幕外或隐藏状态，这里只做恢复。
    void RecoverIfNeeded();

private:
    struct SavedWindow {
        HWND hwnd = nullptr;
        RECT rect{};
    };

    void HideNow();
    void RestoreNow();
    std::vector<SavedWindow> FindTaskbarWindows() const;

    bool hidden_ = false;
    std::vector<SavedWindow> saved_;  // 移出/隐藏前记录的原始矩形（explorer 重启后作废）
    bool explorerRestarted_ = false;  // 重启后原始矩形已不可信
};

}  // namespace xs
