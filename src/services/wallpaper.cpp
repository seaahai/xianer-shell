#include "services/wallpaper.h"

#include <windows.h>

#include <objbase.h>
#include <shobjidl.h>

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <utility>
#include <vector>

#include "core/utf.h"
#include "platform/log.h"
#include "platform/paths.h"

namespace xs {
namespace {

struct FitInfo {
    WallpaperFit fit;
    const wchar_t* id;
    const wchar_t* label;
    DESKTOP_WALLPAPER_POSITION position;
};

constexpr FitInfo kFits[] = {
    {WallpaperFit::Fill, L"fill", L"填充", DWPOS_FILL},
    {WallpaperFit::Fit, L"fit", L"适应", DWPOS_FIT},
    {WallpaperFit::Stretch, L"stretch", L"拉伸", DWPOS_STRETCH},
    {WallpaperFit::Center, L"center", L"居中", DWPOS_CENTER},
    {WallpaperFit::Tile, L"tile", L"平铺", DWPOS_TILE},
};

const FitInfo& InfoFor(WallpaperFit fit) {
    for (const auto& info : kFits) {
        if (info.fit == fit) return info;
    }
    return kFits[0];
}

}  // namespace

WallpaperFit WallpaperFitFromString(const std::wstring& value) {
    for (const auto& info : kFits) {
        if (value == info.id) return info.fit;
    }
    return WallpaperFit::Fill;
}

const wchar_t* WallpaperFitToString(WallpaperFit fit) { return InfoFor(fit).id; }

const wchar_t* WallpaperFitLabel(WallpaperFit fit) { return InfoFor(fit).label; }

int WallpaperFitCount() { return static_cast<int>(sizeof(kFits) / sizeof(kFits[0])); }

WallpaperFit WallpaperFitAt(int index) {
    if (index < 0 || index >= WallpaperFitCount()) return WallpaperFit::Fill;
    return kFits[index].fit;
}

bool IsSupportedWallpaperFile(const std::wstring& path) {
    const size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    std::wstring ext = path.substr(dot + 1);
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return ext == L"jpg" || ext == L"jpeg" || ext == L"png" || ext == L"bmp" || ext == L"gif" || ext == L"tif" ||
           ext == L"tiff";
}

std::wstring WallpaperCacheDir() {
    const std::wstring base = paths::AppDataDir();
    if (base.empty()) return {};
    const std::wstring cache = base + L"\\cache";
    const std::wstring dir = cache + L"\\wallpapers";
    CreateDirectoryW(cache.c_str(), nullptr);
    if (!CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return {};
    return dir;
}

std::wstring LocalWallpaperDir() {
    const std::wstring base = paths::AppDataDir();
    if (base.empty()) return {};
    const std::wstring root = base + L"\\wallpapers";
    const std::wstring dir = root + L"\\local";
    CreateDirectoryW(root.c_str(), nullptr);
    if (!CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return {};
    return dir;
}

WallpaperWorker::~WallpaperWorker() { Stop(); }

void WallpaperWorker::Start(HWND notify, UINT notifyMsg) {
    notify_ = notify;
    notifyMsg_ = notifyMsg;
    if (thread_.joinable()) return;
    {
        std::lock_guard lk(mutex_);
        stop_ = false;
    }
    thread_ = std::thread([this]() { ThreadMain(); });
}

void WallpaperWorker::Stop() {
    {
        std::lock_guard lk(mutex_);
        stop_ = true;
        pending_.reset();
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void WallpaperWorker::Request(const std::wstring& path, WallpaperFit fit) {
    {
        std::lock_guard lk(mutex_);
        pending_ = Job{path, fit};
    }
    cv_.notify_one();
}

std::optional<WallpaperApplyResult> WallpaperWorker::TakeResult() {
    std::lock_guard lk(mutex_);
    std::optional<WallpaperApplyResult> out = std::move(result_);
    result_.reset();
    return out;
}

void WallpaperWorker::ThreadMain() {
    const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    for (;;) {
        Job job;
        {
            std::unique_lock lk(mutex_);
            cv_.wait(lk, [this]() { return stop_ || pending_.has_value(); });
            if (stop_) break;
            job = std::move(*pending_);
            pending_.reset();
        }

        WallpaperApplyResult r = Apply(job.path, job.fit);
        {
            std::lock_guard lk(mutex_);
            if (stop_) break;  // 退出中：结果不再需要
            result_ = std::move(r);
        }
        if (notify_ && notifyMsg_) PostMessageW(notify_, notifyMsg_, 0, 0);
    }
    if (SUCCEEDED(hrCom)) CoUninitialize();
}

WallpaperApplyResult WallpaperWorker::Apply(const std::wstring& path, WallpaperFit fit) {
    WallpaperApplyResult r;
    r.path = path;

    if (path.empty() || !IsSupportedWallpaperFile(path) ||
        GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        r.message = L"壁纸文件不存在或格式不支持";
        return r;
    }

    IDesktopWallpaper* desk = nullptr;
    HRESULT hr = CoCreateInstance(__uuidof(DesktopWallpaper), nullptr, CLSCTX_ALL, __uuidof(IDesktopWallpaper),
                                  reinterpret_cast<void**>(&desk));
    if (FAILED(hr) || !desk) {
        log::Line(L"Wallpaper: CoCreateInstance(DesktopWallpaper) failed: 0x%08X", static_cast<unsigned>(hr));
        r.message = L"无法访问系统桌面壁纸接口";
        return r;
    }

    hr = desk->SetPosition(InfoFor(fit).position);
    if (SUCCEEDED(hr)) hr = desk->SetWallpaper(nullptr, path.c_str());
    desk->Release();
    if (FAILED(hr)) {
        log::Line(L"Wallpaper: SetWallpaper('%ls') failed: 0x%08X", path.c_str(), static_cast<unsigned>(hr));
        wchar_t buf[96]{};
        _snwprintf_s(buf, _countof(buf), _TRUNCATE, L"设置壁纸失败 (0x%08X)", static_cast<unsigned>(hr));
        r.message = buf;
        return r;
    }

    r.ok = true;
    log::Line(L"Wallpaper: applied '%ls' (%ls)", path.c_str(), WallpaperFitToString(fit));
    return r;
}

}  // namespace xs
