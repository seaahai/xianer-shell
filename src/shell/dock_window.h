#pragma once

#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "core/atlas.h"
#include "core/renderer.h"
#include "core/surface.h"
#include "core/text.h"
#include "platform/monitor.h"
#include "platform/shell_icon.h"
#include "services/asset_cache.h"
#include "services/settings.h"

namespace xs {

// 任务栏镜像出来、显示在 Dock 上的一个运行项（由 App 从 TaskbarMirror 的快照转换而来）。
struct DockRunningItem {
    std::wstring id;          // 交给 TaskbarMirror::Activate 的标识
    std::wstring name;        // 显示名（清理过后缀）
    std::wstring iconSource;  // 图标解析名（shell:AppsFolder\<aumid> 或 exe 路径）
};

// 系统托盘区镜像出来的一项：字形按钮（glyph 为单个 Segoe Fluent Icons 字符）或应用托盘图标（iconSource）。
struct DockTrayItem {
    std::wstring id;          // 交给 TaskbarMirror::ActivateTray / TrayContextMenu 的标识
    std::wstring name;
    std::wstring glyph;       // 空 = 应用图标
    std::wstring iconSource;  // 仅应用图标
};

// 悬停预览：Dock 图标停够延迟后交给 App 的信息（App 负责找出该应用的全部窗口并弹出预览）。
struct DockPreviewTarget {
    bool running = false;
    std::wstring name;
    std::wstring id;          // 运行项 id（镜像项）
    std::wstring path;        // 固定项目标路径
    std::wstring iconSource;  // 运行项图标来源
};

// Dock 上右键点击某一项时交给 App 的上下文信息。
struct DockContextTarget {
    bool running = false;
    std::wstring name;
    std::wstring id;    // 镜像项 id
    std::wstring path;  // 固定项启动目标
};

// 屏幕底部的 Dock：纯 GPU 合成、无重定向位图、不可激活。
// 背景与每个图标各占一块独立 Surface，只光栅化一次；悬停放大只改视觉的变换矩阵并 Commit，
// 不重绘、不重排版。图标由后台 STA 线程（常驻任务队列）用 IShellItemImageFactory 提取后回投 UI 线程。
// 布局 = 固定项 +（有运行项时）细分隔线 + 任务栏镜像项；与固定项重名/同目标的镜像项会被跳过。
class DockWindow {
public:
    // items 为空时使用内置默认项（DefaultDockItems）；不存在目标文件的项会被跳过。
    DockWindow(HINSTANCE hinst, std::vector<DockItem> items);
    ~DockWindow();

    DockWindow(const DockWindow&) = delete;
    DockWindow& operator=(const DockWindow&) = delete;

    bool Create();
    void Show();
    void Hide();
    void Toggle();
    void SetItems(std::vector<DockItem> items);
    // 更新镜像区；列表（含顺序、标题）完全一致时直接返回，不重建任何表面。
    void SetRunningItems(std::vector<DockRunningItem> items);
    // 更新托盘区镜像（显示在 Dock 最右侧）；列表一致时不重建。
    void SetTrayItems(std::vector<DockTrayItem> items);
    // 点击镜像项时的回调（App 转发给 TaskbarMirror::Activate）。
    void SetRunningActivateHandler(std::function<void(const std::wstring&)> handler);
    // 点击左侧固定项时的回调（App 负责：应用已在运行就切换到窗口，否则启动新实例）。
    void SetPinnedActivateHandler(std::function<void(const std::wstring&)> handler);
    // 悬停预览回调：延迟到点后 show(target, anchorScreenRect) 弹出；hide 收起当前预览。
    void SetPreviewHandlers(std::function<void(const DockPreviewTarget&, const RECT&)> show,
                            std::function<void()> hide);
    // 预览窗口自行收起后调用，复位 Dock 的「已显示」状态。
    void OnPreviewHidden();
    // 点击托盘「上拉框」按钮时的回调（参数为按钮在屏幕上的矩形，App 用于定位上拉框）。
    void SetTrayToggleHandler(std::function<void(const RECT&)> handler);
    // 托盘上拉框当前是否展开（按钮高亮重绘）。
    void SetTrayPanelOpen(bool open);
    // 点击最左 9 宫格按钮时的回调（App 打开/关闭启动台）。
    void SetStartHandler(std::function<void()> handler);
    // 点击「开始菜单」按钮（九宫格右侧 Windows logo）时的回调（App 打开系统开始菜单）。
    void SetStartMenuHandler(std::function<void()> handler);
    // 点击「显示桌面」热区时的回调（App 切换显示桌面）。
    void SetShowDesktopHandler(std::function<void()> handler);
    // 右键托盘项时的回调（App 转发给 TaskbarMirror::TrayContextMenu，在真实托盘按钮处弹菜单）。
    void SetTrayContextMenuHandler(std::function<void(const std::wstring&)> handler);
    // 右键某一项时的回调（App 负责弹出菜单并执行动作）。
    void SetContextMenuHandler(std::function<void(const DockContextTarget&)> handler);
    // 把文件/快捷方式拖到 Dock 上松手：回调收到拖入的文件路径（App 负责固定项落盘）。
    void SetDropHandler(std::function<void(std::vector<std::wstring>)> handler);
    // explorer 重启（TaskbarCreated）后重新注册 AppBar 并重新占位。
    void OnTaskbarCreated();
    // 系统任务栏是否已被本程序隐藏（替代任务栏）：隐藏后任务栏仍占着工作区/被 QUERYPOS 避让，
    // Dock 需要忽略它、直接贴显示器底边（布局随之自动下移）。
    void SetTaskbarHidden(bool hidden);
    // 浮动显示：不注册 AppBar、不占用屏幕空间（最大化窗口可延伸到屏幕底部），Dock 直接浮在显示器底边。
    void SetFloating(bool floating);
    // 全屏预览（Peek）覆盖窗激活期间：忽略系统对「全屏应用出现」的 ABN_FULLSCREENAPP 通知，
    // 否则 explorer 会因我们的覆盖窗把 Dock 自己藏起来（连带收起预览）。
    void SetPeekActive(bool active);
    // 指定 Dock 所在显示器（设备名，空串 = 主显示器）；跨显示器时 AppBar 与 DPI 一起迁移。
    void SetMonitor(const std::wstring& device);
    // 透明度（不透明/半透明/完全透明）与位置偏移（逻辑像素，相对底部居中位置）。
    void SetSurfaceStyle(const SurfaceSettings& style);
    const std::wstring& monitorDevice() const noexcept { return monitorDevice_; }
    // 当前是否已注册为 AppBar（预留工作区），诊断/测试用。
    bool appBarActive() const noexcept { return appBarRegistered_; }
    bool visible() const noexcept { return visible_; }
    // 当前显示项数（含镜像项与托盘项），诊断/测试用。
    size_t itemCount() const noexcept { return items_.size(); }
    size_t trayItemCount() const noexcept { return trayItems_.size(); }
    // Dock 可见条带（不含顶部悬停放大余量）在屏幕上的矩形；启动台用它上拉定位在 Dock 上方。
    bool barScreenRect(RECT* out) const;

private:
    struct Item {
        std::wstring name;
        std::wstring path;  // 固定项：启动目标；镜像项：图标解析名
        std::wstring id;    // 镜像项 id（固定项为空）
        std::wstring glyph; // 托盘字形按钮的单个字形字符（否则为空）
        bool running = false;
        bool tray = false;
        bool start = false;        // 最左 9 宫格按钮（打开/关闭启动台）
        bool startMenu = false;    // 「开始菜单」按钮（Windows logo，打开系统开始菜单）
        bool trayToggle = false;   // 托盘「上拉框」按钮
        bool showDesktop = false;  // 「显示桌面」窄条热区（Dock 最右端）
        bool separatorBefore = false;
        float x = 0.0f;   // 逻辑 x（左边缘）
        float w = 56.0f;  // 逻辑宽度（普通磁贴 = kTile；显示桌面窄条更窄）
        Surface surface;
        AtlasSprite iconSprite;  // 图集里的图标精灵（由 services/asset_cache + core/atlas 提供）
        bool iconLoaded = false;
        bool iconQueued = false;
        uint64_t iconToken = 0;
        float scale = 1.0f;   // 当前缩放（1.0 = 静止尺寸）
        float target = 1.0f;  // 目标缩放
    };

    struct IconJob {
        uint64_t token = 0;
        std::wstring path;
        int sizePx = 0;
    };

    struct PendingIcon {
        IconPixels px;
        int sizePx = 0;
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT Dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    // 合并固定项与镜像项（去重、保留旧项的图标与表面、重算 x），不创建任何表面。
    void RebuildModel();
    void Layout();
    bool RenderBackground();
    bool RenderItemTile(size_t index);
    void ApplyTransforms();

    int HitTest(int clientX, int clientY) const;
    void UpdateHover(int clientX, int clientY);
    void RegisterAppBar();
    void UnregisterAppBar();
    void UpdateAppBarPos();
    void ResolveMonitor(bool logChange);
    bool WorkArea(RECT* out) const;
    void SetHover(int index);
    void CancelPreviewTimer();
    void HidePreviewNow();
    void ShowPreviewFor(int index);
    void StartAnimation();
    void StopAnimation();
    void StepAnimation();
    void LaunchItem(size_t index);

    void StartIconLoader();
    void StopIconLoader();
    void EnsureIconJobs();
    void OnIconReady(uint64_t token);

    float DpiScale() const;
    float LogicalWidth() const;
    float LogicalHeight() const;
    int IconPixelSize() const;

    HINSTANCE hinst_ = nullptr;
    HWND hwnd_ = nullptr;
    MonitorInfo monitor_;            // 当前所在显示器
    std::wstring monitorDevice_;     // 期望的显示器设备名（空 = 主显示器）
    SurfaceSettings style_;          // 背景透明度与位置偏移（桌面美化里逐项设置）
    UINT dpi_ = 96;                  // 当前布局 DPI（来自所在显示器或 WM_DPICHANGED）
    int iconPx_ = 0;                 // 图标线程最近一次按此像素尺寸提取
    std::vector<DockItem> configuredItems_;
    std::vector<DockRunningItem> runningItems_;
    std::vector<DockTrayItem> trayItems_;
    std::function<void(const std::wstring&)> runningActivate_;
    std::function<void(const std::wstring&)> pinnedActivate_;
    std::function<void(const DockPreviewTarget&, const RECT&)> previewShow_;
    std::function<void()> previewHide_;
    std::function<void(const RECT&)> trayToggleHandler_;
    std::function<void(const std::wstring&)> trayContextMenu_;
    std::function<void(const DockContextTarget&)> contextMenu_;
    std::function<void(std::vector<std::wstring>)> dropHandler_;
    std::function<void()> startHandler_;
    std::function<void()> startMenuHandler_;
    std::function<void()> showDesktopHandler_;
    TextRenderer text_;          // 托盘字形（Segoe Fluent Icons / MDL2 Assets）
    bool textReady_ = false;
    std::wstring glyphFamily_;
    bool appBarRegistered_ = false;
    bool taskbarHidden_ = false;  // 系统任务栏已被隐藏：AppBar 定位忽略它仍占着的底部空间
    bool floating_ = false;       // 浮动显示：不注册 AppBar、不占工作区
    bool peekActive_ = false;     // 全屏预览覆盖窗显示中：忽略 ABN_FULLSCREENAPP
    bool autoHidden_ = false;   // 全屏应用出现时临时隐藏
    bool inAppBarUpdate_ = false;
    RECT appBarRect_{};
    std::unique_ptr<Renderer> renderer_;
    Surface background_;
    std::vector<Item> items_;
    float contentWidth_ = 0.0f;
    bool visible_ = false;

    int hovered_ = -1;
    bool trackingMouse_ = false;
    UINT_PTR animTimer_ = 0;
    ULONGLONG lastTick_ = 0;
    bool trayPanelOpen_ = false;
    UINT_PTR previewTimer_ = 0;   // 悬停预览延迟计时器
    int previewIdx_ = -1;         // 等待延迟到点的项
    int previewShownIdx_ = -1;    // 当前已弹出预览的项

    uint64_t nextIconToken_ = 1;
    std::thread iconThread_;
    std::atomic<bool> iconStop_{false};
    std::mutex iconMutex_;
    std::condition_variable iconCv_;
    std::deque<IconJob> iconJobs_;
    std::unordered_map<uint64_t, PendingIcon> pendingIcons_;
    BitmapAtlas atlas_{1024, 2, 1};
};

}  // namespace xs
