#pragma once

#include <windows.h>

#include <functional>
#include <string>

namespace xs {

// 桌面图标隐藏方式：
// - Show：正常显示
// - DoubleClick：双击桌面空白处隐藏 / 恢复（默认显示，双击切换）
// - Hidden：完全隐藏（始终不显示）
enum class DesktopIconsMode { Show = 0, DoubleClick = 1, Hidden = 2 };

// 纯函数（供单测）：设置名 <-> 模式（show | doubleclick | hidden），未知值回退 Show。
std::wstring DesktopIconsModeName(DesktopIconsMode mode);
DesktopIconsMode DesktopIconsModeFromName(const std::wstring& name);

// 找到桌面图标所在的 SysListView32 窗口（Progman / WorkerW → SHELLDLL_DefView → SysListView32）。
HWND FindDesktopIconList();

// 桌面图标显隐：通过 ShowWindow 隐藏 / 显示桌面列表视图（非注入，不改注册表）。
// 双击隐藏通过 WH_MOUSE_LL 低级鼠标钩子检测「桌面空白处双击」再切换显隐；
// 钩子安装在本服务所在线程（App UI 线程，有消息循环），回调里直接切换（ShowWindow 很快）。
class DesktopIcons {
public:
    using ToggleCallback = std::function<void(bool hidden)>;  // 双击切换后回调（用于状态日志等）

    DesktopIcons();
    ~DesktopIcons();

    DesktopIcons(const DesktopIcons&) = delete;
    DesktopIcons& operator=(const DesktopIcons&) = delete;

    // 应用显示方式；返回实际是否处于隐藏态。
    bool SetMode(DesktopIconsMode mode);
    DesktopIconsMode mode() const noexcept { return mode_; }
    bool hidden() const noexcept { return hidden_; }

    void SetToggleCallback(ToggleCallback cb) { onToggle_ = std::move(cb); }

    // explorer 重启（TaskbarCreated）后重新查找窗口并按当前模式应用
    void OnExplorerRestarted();
    // 启动时调用：若上次异常退出把图标藏起来了，先恢复显示（随后 SetMode 按设置应用）
    void RecoverIfNeeded();
    // 退出前调用：恢复显示并卸载钩子
    void Shutdown();

private:
    static LRESULT CALLBACK MouseHookProc(int code, WPARAM wp, LPARAM lp);
    LRESULT OnMouseEvent(WPARAM wp, LPARAM lp);
    bool InstallHook();
    void RemoveHook();
    static bool IsDesktopEmptyPoint(POINT screenPt, HWND* listViewOut);
    void SetListVisible(bool visible);

    DesktopIconsMode mode_ = DesktopIconsMode::Show;
    bool hidden_ = false;
    bool hookInstalled_ = false;
    HHOOK hook_ = nullptr;
    ULONGLONG lastDownTick_ = 0;
    POINT lastDownPt_{};
    bool hasLastDown_ = false;
    ToggleCallback onToggle_;
};

}  // namespace xs
