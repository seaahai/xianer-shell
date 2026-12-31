#pragma once

#include <windows.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace xs {

// Dock 上镜像显示的一项（系统任务栏上的一个按钮，或任务栏不可用时的运行中窗口）。
struct MirrorItem {
    std::wstring id;          // UIA 模式：去掉 "Appid: " 前缀的 AUMID；窗口模式："hwnd:<十六进制>"
    std::wstring title;       // 清理后的显示名（去掉 "已固定" / " - N 个运行窗口" 这类状态后缀）
    std::wstring iconSource;  // 交给 ExtractShellIcon 的解析名：shell:AppsFolder\<aumid> 或 exe 路径
};

struct MirrorSnapshot {
    std::vector<MirrorItem> items;
    bool fromUia = false;     // true = 读自系统任务栏（UIA）；false = EnumWindows 兜底
    unsigned long long generation = 0;
};

// ---- 纯函数（单测覆盖）----

// 从任务栏按钮的 UIA 名称里去掉本地化的状态后缀：
//   "记事本 - 1 个运行窗口" → "记事本"
//   "文件资源管理器 - 2 个运行窗口 已固定" → "文件资源管理器"
//   "Notepad - 2 running windows Pinned" → "Notepad"
//   "Google Chrome" → "Google Chrome"
std::wstring MirrorDisplayName(const std::wstring& buttonName);

// "Appid: MSEdge" → "MSEdge"；其余原样返回（去掉首尾空白）。
std::wstring MirrorAumidFromAutomationId(const std::wstring& automationId);

// "MSEdge" → L"shell:AppsFolder\\MSEdge"；空串返回空串。
std::wstring MirrorIconSourceForAumid(const std::wstring& aumid);

// 两份镜像列表是否完全一致（id、标题、图标来源逐项相同，顺序敏感）。
bool MirrorItemsEqual(const std::vector<MirrorItem>& a, const std::vector<MirrorItem>& b);

// 任务栏镜像：专用 STA 线程持有全部 UIA 对象，通过 WinEvent 钩子去抖触发扫描，
// 低频兜底（≥2 秒）；每次 UIA 调用有超时预算；扫描结果与上一次快照做 diff，
// 只有变化时才向 UI 线程 PostMessage(notifyMsg)。系统任务栏不可见时退回 EnumWindows。
// 约定：UI 线程只调用 Start/Stop/TakeSnapshot/RequestRebuild/Activate，全部非阻塞。
class TaskbarMirror {
public:
    TaskbarMirror();
    ~TaskbarMirror();

    TaskbarMirror(const TaskbarMirror&) = delete;
    TaskbarMirror& operator=(const TaskbarMirror&) = delete;

    // 启动专用线程并安装钩子。notifyWnd 收到 notifyMsg 时用 TakeSnapshot() 取最新快照。
    bool Start(HWND notifyWnd, UINT notifyMsg);
    // 停止线程并释放全部 UIA 对象（Dock 隐藏、退出时调用）。
    void Stop();
    bool running() const noexcept;

    // 线程安全地取最新快照（拷贝）。
    MirrorSnapshot TakeSnapshot() const;
    // 请求立即丢弃缓存重建（explorer 重启、TaskbarCreated 后调用）。
    void RequestRebuild();
    // 激活某个镜像项（点击 Dock 上的镜像图标后由 UI 线程调用）。
    void Activate(const std::wstring& id);
    // 关闭某个镜像项对应的窗口（Dock 右键菜单「关闭窗口」）：对其顶层窗口 PostMessage(WM_CLOSE)。
    void Close(const std::wstring& id);

    // 上次扫描耗时（毫秒），诊断/日志用；0 表示尚未扫描。
    unsigned long long lastScanMs() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace xs
