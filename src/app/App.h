#pragma once

#include <windows.h>

#include <memory>
#include <string>

#include "platform/tray.h"
#include "services/settings.h"
#include "services/wallpaper.h"
#include "shell/dock_window.h"

namespace xs {

// 应用外壳：单实例、隐藏宿主窗口、托盘图标与消息循环，持有设置存储与壁纸后台线程。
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
    void MarkSettingsDirty();
    void FlushSettings();
    void ApplyStartupWallpaper();
    void PickLocalWallpaper();
    void SetWallpaperFit(WallpaperFit fit);
    void ApplyWallpaperRequest(const std::wstring& path, const std::wstring& source, WallpaperFit fit);
    void OnWallpaperDone();
    void Shutdown();

    HINSTANCE hinst_ = nullptr;
    HWND hwnd_ = nullptr;
    HICON icon_ = nullptr;
    std::unique_ptr<TrayIcon> tray_;
    std::unique_ptr<SettingsStore> settings_;
    Settings settingsData_;
    UINT_PTR saveTimer_ = 0;
    std::unique_ptr<DockWindow> dock_;
    UINT taskbarCreatedMsg_ = 0;

    WallpaperWorker wallpaperWorker_;
    std::wstring applyingSource_;
    WallpaperFit applyingFit_ = WallpaperFit::Fill;
};

int RunApp(HINSTANCE hinst, int showCmd);

}  // namespace xs
