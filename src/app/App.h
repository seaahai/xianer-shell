#pragma once

#include <windows.h>

#include <memory>
#include <string>
#include <vector>

#include "platform/monitor.h"
#include "platform/tray.h"
#include "services/desktop_icons.h"
#include "services/quick_controls.h"
#include "services/settings.h"
#include "services/taskbar_hide.h"
#include "services/wallpaper.h"
#include "shell/dock_window.h"
#include "shell/tray_panel.h"

namespace xs {

class PanelWindow;
class LaunchpadWindow;
class TaskbarMirror;
class IslandWindow;
class SpectrumWidget;
class DockPreviewWindow;

// 应用外壳：单实例、隐藏宿主窗口、托盘图标与消息循环，持有设置存储、壁纸后台线程与面板窗口。
class App {
public:
    explicit App(HINSTANCE hinst);
    ~App();

    App(const App&) = delete;
    App& operator=(const App&) = delete;

    int Run(int showCmd);

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT Dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    bool CreateHostWindow();
    void EnsureTray();
    void ShowTrayMenu();
    void InitSettings();
    void InitPanel();
    void MarkSettingsDirty();
    void FlushSettings();
    void ApplyStartupWallpaper();
    void SetWallpaperFit(WallpaperFit fit);
    void ApplyWallpaperRequest(const std::wstring& path, const std::wstring& source, WallpaperFit fit);
    void OnWallpaperDone();
    void ApplyOnlineWallpaper(const std::wstring& cachePath, const std::wstring& title);

    // 本地壁纸库：导入（复制到 AppData\wallpapers\local；托盘菜单与面板「导入壁纸」共用）、
    // 在线壁纸「导入到本地」、列表内设置 / 移除、定时轮播
    void ImportLocalWallpapers();
    void ImportOnlineWallpaper(const std::wstring& cachePath, const std::wstring& title);
    std::wstring AddLocalWallpaperCopy(const std::wstring& src, const std::wstring& preferStem, bool* added);
    void ApplyLocalWallpaper(const std::wstring& path);
    void RemoveLocalWallpaper(const std::wstring& path);
    void SetLocalRotate(bool enabled, int minutes);
    void UpdateRotateTimer();
    void RotateLocalWallpaper();

    // 面板动作（面板只读模型，所有修改回到这里）
    void ShowSettings();
    void ShowLaunchpad();
    void OnMirrorSnapshot();
    void ShowDockContextMenu(const DockContextTarget& target);
    void ShowSpectrumWidgetMenu(POINT pt);
    void RemovePinnedItem(const DockContextTarget& target);
    // Dock 悬停预览：找出该应用的全部窗口并弹出预览面板；托盘上拉框：展开/收起托盘功能列表
    void ShowDockPreview(const DockPreviewTarget& target, const RECT& anchor);
    void ToggleTrayPanel(const RECT& anchor);
    void SetDockVisible(bool visible);
    void SetIslandVisible(bool visible);
    void SetSpectrumWidget(bool visible);
    void SetSpectrumWidgetStyle(const SpectrumWidgetSettings& style);
    void SetDockSurface(const SurfaceSettings& style);
    void SetIslandSurface(const SurfaceSettings& style);
    void SetHideTaskbar(bool hide);
    void SetDockFloating(bool floating);
    void SetTaskbarHideMode(TaskbarHideMode mode);
    void SetDesktopIconsMode(DesktopIconsMode mode);
    void UpdateTaskbarHide();
    void ToggleShowDesktop();
    void ToggleLaunchpad();
    // Dock 左侧固定项点击：目标应用已有运行窗口就切换/最小化（与任务栏一致），否则启动新实例
    void ActivateOrLaunchPinned(const std::wstring& path);
    void SetDockMonitor(const std::wstring& device);
    void SetIslandMonitor(const std::wstring& device);
    void SetDockTrayVisible(bool visible);
    void SetDockItems(std::vector<DockItem> items);
    // 把文件/快捷方式拖到 Dock 上固定：去重、上限 64，写入 dock.items 并刷新 Dock / 面板
    void AddPinnedPaths(const std::vector<std::wstring>& paths);
    void Shutdown();

    HINSTANCE hinst_ = nullptr;
    HWND hwnd_ = nullptr;
    HICON icon_ = nullptr;
    std::unique_ptr<TrayIcon> tray_;
    std::unique_ptr<SettingsStore> settings_;
    Settings settingsData_;
    UINT_PTR saveTimer_ = 0;
    UINT_PTR rotateTimer_ = 0;  // 本地壁纸轮播定时器
    std::unique_ptr<DockWindow> dock_;
    std::unique_ptr<DockPreviewWindow> preview_;
    std::unique_ptr<TrayPanelWindow> trayPanel_;
    std::unique_ptr<QuickControls> quick_;  // 控制中心后台控件（Wi-Fi/蓝牙/音量/亮度）
    std::unique_ptr<PanelWindow> panel_;
    std::unique_ptr<LaunchpadWindow> launchpad_;
    std::unique_ptr<TaskbarMirror> mirror_;
    std::unique_ptr<IslandWindow> island_;
    std::unique_ptr<SpectrumWidget> spectrumWidget_;  // 桌面组件：音频频谱
    UINT taskbarCreatedMsg_ = 0;
    bool testHooks_ = false;                 // 仅当环境变量 XIANER_TEST_HOOKS=1 时开启合成 DPI 测试消息
    std::vector<MonitorInfo> menuMonitors_;  // 托盘菜单构建时的显示器快照，供命令下标查找

    WallpaperWorker wallpaperWorker_;
    std::wstring applyingSource_;
    WallpaperFit applyingFit_ = WallpaperFit::Fill;
    std::wstring pendingRemoveFile_;  // 移除「当前壁纸」时等切换成功后要删掉的旧副本
    TaskbarHide taskbarHide_;  // “Dock 代替任务栏”：自动隐藏 / 完全隐藏系统任务栏
    DesktopIcons desktopIcons_;  // 桌面图标：显示 / 双击隐藏 / 完全隐藏
};

int RunApp(HINSTANCE hinst, int showCmd);

}  // namespace xs
