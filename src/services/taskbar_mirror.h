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

// 系统通知区域（托盘）镜像出来的一项：一个可见的托盘按钮。
// 字形按钮（网络/音量/输入法/展开箭头…）用 glyph 单字符（Segoe Fluent Icons / Segoe MDL2 Assets）；
// 固定在任务栏上的应用托盘图标没有字形，iconSource 为解析到的 exe 路径（解析不到则为空）。
struct TrayItem {
    std::wstring id;          // 稳定标识：字形按钮 "tray:<class>:<glyph>"；应用图标 "tray:app:<name>"
    std::wstring name;        // 清理后的显示名（tooltip 第一行）
    std::wstring glyph;       // 单个字形字符；空 = 应用图标
    std::wstring iconSource;  // 图标解析名（仅应用图标）；空 = 用字形
    std::wstring className;   // UIA ClassName（SystemTray.*），日志/诊断用
};

// 「显示隐藏的图标」浮层里的一个隐藏托盘图标：名字 + 屏幕抓取的单元位图（BGRA，0x00RRGGBB）。
struct HiddenTrayIcon {
    std::wstring name;          // 清理后的名字（可能为空）
    int w = 0;
    int h = 0;
    std::vector<uint32_t> bgra; // w*h 像素
};

struct MirrorSnapshot {
    std::vector<MirrorItem> items;
    std::vector<TrayItem> tray;
    std::vector<HiddenTrayIcon> hidden;  // 溢出浮层里的隐藏托盘图标（仅在读到托盘按钮后抓取）
    bool fromUia = false;                // true = 读自系统任务栏（UIA）；false = EnumWindows 兜底
    unsigned long long generation = 0;
};

// 两个隐藏托盘图标列表是否一致（按数量与名字逐项比较）。
bool MirrorHiddenIconsEqual(const std::vector<HiddenTrayIcon>& a, const std::vector<HiddenTrayIcon>& b);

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

// ---- 托盘镜像纯函数（单测覆盖）----

// 托盘按钮 tooltip → 显示名：取第一行、去掉首尾空白。例如
//   "网络 XSR\nInternet 访问" → "网络 XSR"；" 显示隐藏的图标" → "显示隐藏的图标"。
std::wstring TrayCleanName(const std::wstring& tooltip);

// 托盘按钮里的图标字形文本 → 单个字形字符；不是单个非空白字符时返回空串。
std::wstring TrayGlyphFromText(const std::wstring& text);

// 稳定的托盘项 id：有字形用 "tray:<ClassName 去掉 SystemTray. 前缀>:<字形>"；
// 应用图标（无字形）用 "tray:app:<name>"，名字为空时退回 "tray:app:#<index>"。
std::wstring TrayItemId(const std::wstring& className, const std::wstring& glyph, const std::wstring& name,
                        size_t index);

// 两份托盘镜像列表是否一致（id、名字、字形、图标来源、类名逐项相同，顺序敏感）。
bool MirrorTrayItemsEqual(const std::vector<TrayItem>& a, const std::vector<TrayItem>& b);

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

    // 托盘镜像开关（settings dock.tray）：关闭后不再扫描托盘按钮，快照里的 tray 清空。
    void SetTrayEnabled(bool enabled);
    // 激活某个托盘按钮（Dock 上左键点击）：走 UIA Invoke / DoDefaultAction（打开快速设置、输入法等）。
    void ActivateTray(const std::wstring& id);
    // 在真实托盘按钮的位置弹它的右键菜单（Dock 上右键点击）：移动指针并右键点击一次。
    void TrayContextMenu(const std::wstring& id);
    // 左键激活「显示隐藏的图标」浮层里的第 index 个隐藏托盘图标：打开浮层 → 触发对应按钮 → 关闭浮层。
    void ActivateHiddenTray(size_t index, const std::wstring& name);
    // 右键隐藏托盘图标（控制中心网格里右键）：打开浮层 → 对该图标发送一次右键，弹出应用自己的菜单（如退出）。
    void ContextMenuHiddenTray(size_t index, const std::wstring& name);
    // 打开/关闭 Windows 开始菜单（Dock「开始菜单」按钮）。dockBar 为 Dock 条带屏幕矩形（可空）：
    // 打开的菜单与 Dock 重叠时上移到 Dock 之上，避免盖住图标。
    // 开始菜单已经打开时再调用 OpenStartMenu 会把它关掉（UIA Toggle）。
    void OpenStartMenu(const RECT* dockBar = nullptr);
    // 主动收起开始菜单（若开着）：启动台 / 右侧上拉框等浮层打开前调用，避免和开始菜单叠在一起。
    // 非阻塞，投递到镜像线程执行。
    void CloseStartMenu();

    // 上次扫描耗时（毫秒），诊断/日志用；0 表示尚未扫描。
    unsigned long long lastScanMs() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace xs
