#pragma once

#include <windows.h>

#include <condition_variable>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace xs {

enum class WallpaperFit { Fill, Fit, Stretch, Center, Tile };

WallpaperFit WallpaperFitFromString(const std::wstring& value);
const wchar_t* WallpaperFitToString(WallpaperFit fit);
const wchar_t* WallpaperFitLabel(WallpaperFit fit);
// 固定顺序：Fill, Fit, Stretch, Center, Tile（设置面板与托盘菜单共用）
int WallpaperFitCount();
WallpaperFit WallpaperFitAt(int index);

// 扩展名白名单：.jpg .jpeg .png .bmp .gif .tif .tiff
bool IsSupportedWallpaperFile(const std::wstring& path);
// 在线壁纸缓存目录：%LOCALAPPDATA%\XianerShell\cache\wallpapers（确保存在，失败返回空串）
std::wstring WallpaperCacheDir();
// 本地壁纸库目录：%LOCALAPPDATA%\XianerShell\wallpapers\local（导入的图片副本，确保存在，失败返回空串）
std::wstring LocalWallpaperDir();

struct WallpaperApplyResult {
    bool ok = false;
    std::wstring path;
    std::wstring message;  // 失败原因；成功为空
};

// 后台线程应用壁纸：IDesktopWallpaper::SetPosition + SetWallpaper(nullptr, path)。
// UI 线程只投递请求，不阻塞（SetWallpaper 在系统里要做一次图片解码/转码）。
// 完成通知：PostMessage(notify, notifyMsg)，随后在 UI 线程调用 TakeResult() 取结果。
class WallpaperWorker {
public:
    WallpaperWorker() = default;
    ~WallpaperWorker();
    WallpaperWorker(const WallpaperWorker&) = delete;
    WallpaperWorker& operator=(const WallpaperWorker&) = delete;

    void Start(HWND notify, UINT notifyMsg);
    void Stop();

    // 只保留最新一个待处理请求（连续点击时中间态直接丢弃）。
    void Request(const std::wstring& path, WallpaperFit fit);

    // UI 线程调用：取走最近一次完成的结果。
    std::optional<WallpaperApplyResult> TakeResult();

private:
    struct Job {
        std::wstring path;
        WallpaperFit fit = WallpaperFit::Fill;
    };

    static WallpaperApplyResult Apply(const std::wstring& path, WallpaperFit fit);
    void ThreadMain();

    HWND notify_ = nullptr;
    UINT notifyMsg_ = 0;
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable cv_;
    bool stop_ = false;
    std::optional<Job> pending_;
    std::optional<WallpaperApplyResult> result_;
};

}  // namespace xs
