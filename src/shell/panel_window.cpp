#include "shell/panel_window.h"

#include <windows.h>
#include <windowsx.h>

#include <shellapi.h>
#include <knownfolders.h>
#include <shlobj.h>

#include <d2d1_1helper.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <cwchar>
#include <utility>

#include "core/utf.h"
#include "platform/log.h"
#include "platform/paths.h"
#include "services/asset_cache.h"
#include "services/autostart.h"
#include "services/http.h"

#ifndef EM_SETCUEBANNER
#define EM_SETCUEBANNER 0x1501
#endif

namespace xs {
namespace {

constexpr wchar_t kPanelClass[] = L"XianerShell.Panel";
// 适中窗口：逻辑尺寸上限 1240x780，随显示器缩放，四周至少留 120 逻辑边距。
constexpr float kMaxUiW = 1240.0f;
constexpr float kMaxUiH = 780.0f;
constexpr float kMinUiW = 880.0f;
constexpr float kMinUiH = 580.0f;
constexpr float kWinMargin = 120.0f;
constexpr float kTopBar = 72.0f;          // 顶部胶囊导航叠放高度
constexpr size_t kMaxThumbEntries = 18;
constexpr int kThumbEdge = 512;           // 缩略图长边上限（卡片显示宽度约 176 逻辑 px，足够锐利）
constexpr int kCarouselPer = 12;          // 首页轮播请求的 per（服务端 featured=1 会按后台配置返回全部，不限 12 张；未配置时默认 12 张）
constexpr int kHeroEdge = 1600;           // 轮播大图长边上限
constexpr int kMaxBigEntries = 4;         // 轮播/详情大图图集 LRU 上限
constexpr size_t kMaxLocalThumbs = 96;    // 本地壁纸库缩略图图集 LRU 上限
constexpr int kOffsetStep = 8;            // 桌面美化：每次点击位置调整的逻辑像素步长
constexpr int kOffsetLimit = 800;         // 位置偏移上限（逻辑像素，窗口自己再 clamp 到显示器内）
constexpr int kSurfaceItemDock = 0;
constexpr int kSurfaceItemIsland = 1;
constexpr int kSurfaceItemSpectrum = 2;  // 桌面组件：音频频谱（背景透明度 / 位置）
constexpr UINT kMsgWorker = WM_APP + 300;

constexpr UINT_PTR kTimerLogin = 1;
constexpr UINT_PTR kTimerHero = 2;        // 轮播自动切换（5s）

constexpr size_t kMaxPageBytes = 512 * 1024;
constexpr size_t kMaxThumbBytes = 4 * 1024 * 1024;
constexpr size_t kMaxDownloadBytes = 48 * 1024 * 1024;

const wchar_t* const kSortIds[] = {L"yesterday", L"newest", L"favs"};

D2D1_COLOR_F Rgba(float r, float g, float b, float a) { return D2D1::ColorF(r, g, b, a); }
D2D1_COLOR_F White(float a) { return D2D1::ColorF(1.0f, 1.0f, 1.0f, a); }

// xianer.vip 站点设计变量（wp-content/themes/xianer/style.css）
constexpr float kRadius = 14.0f;          // --radius
constexpr float kRadiusLg = 18.0f;        // --radius-lg
D2D1_COLOR_F ColBg() { return Rgba(0.0667f, 0.0667f, 0.0863f, 0.99f); }   // #111116
D2D1_COLOR_F ColCard() { return Rgba(0.1059f, 0.1059f, 0.1294f, 1.0f); }  // #1b1b21
D2D1_COLOR_F ColSoft() { return Rgba(0.0941f, 0.0941f, 0.1225f, 1.0f); }  // #18181f
D2D1_COLOR_F ColInk() { return Rgba(0.9412f, 0.9412f, 0.9569f, 1.0f); }   // #f0f0f4
D2D1_COLOR_F ColMuted() { return Rgba(0.5804f, 0.5804f, 0.6196f, 1.0f); } // #94949e
D2D1_COLOR_F ColGold() { return Rgba(0.7882f, 0.5804f, 0.1804f, 1.0f); }  // #c9942e
D2D1_COLOR_F ColGoldBright() { return Rgba(0.9216f, 0.7059f, 0.2902f, 1.0f); }
D2D1_COLOR_F ColErr() { return Rgba(1.0f, 0.62f, 0.62f, 1.0f); }

std::wstring FileNameOf(const std::wstring& path) {
    const size_t pos = path.find_last_of(L"\\/");
    return pos == std::wstring::npos ? path : path.substr(pos + 1);
}

bool WriteWholeFile(const std::wstring& path, const std::string& bytes) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const BOOL ok = WriteFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
    CloseHandle(h);
    return ok && written == static_cast<DWORD>(bytes.size());
}

bool ReadWholeFile(const std::wstring& path, size_t maxBytes, std::string& bytes) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || static_cast<ULONGLONG>(sz.QuadPart) > maxBytes) {
        CloseHandle(h);
        return false;
    }
    bytes.resize(static_cast<size_t>(sz.QuadPart));
    DWORD got = 0;
    const BOOL ok = ReadFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &got, nullptr);
    CloseHandle(h);
    return ok && got == bytes.size() && !bytes.empty();
}

bool FileNonEmpty(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    return GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data) && data.nFileSizeHigh == 0 &&
           data.nFileSizeLow > 0;
}

long long NowUnixSec() {
    return static_cast<long long>(
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
            .count());
}

std::wstring FormatDate(long long unixSec) {
    const time_t t = static_cast<time_t>(unixSec);
    struct tm tmv {};
    if (localtime_s(&tmv, &t) != 0) return {};
    wchar_t buf[32]{};
    if (wcsftime(buf, 32, L"%Y-%m-%d", &tmv) == 0) return {};
    return buf;
}

std::wstring LowerAscii(std::wstring s) {
    for (auto& c : s) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    return s;
}

std::wstring TrimAscii(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == L' ' || s[a] == L'\t')) ++a;
    while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t')) --b;
    return s.substr(a, b - a);
}

// 按估算字宽截断（CJK ≈ size，ASCII ≈ 0.58*size），超出宽度时补省略号。
std::wstring FitText(const std::wstring& text, float maxW, float size) {
    float w = 0.0f;
    std::wstring out;
    for (const wchar_t c : text) {
        const float cw = (c >= 0x2E80) ? size : size * 0.58f;
        if (w + cw > maxW - size * 0.8f) {
            out.push_back(L'…');
            return out;
        }
        out.push_back(c);
        w += cw;
    }
    return out;
}

}  // namespace

PanelWindow::PanelWindow(HINSTANCE hinst, Settings* model, PanelActions actions)
    : hinst_(hinst), model_(model), actions_(std::move(actions)) {}

PanelWindow::~PanelWindow() {
    StopWorker();
    ReleaseRenderer();
    if (hwnd_) DestroyWindow(hwnd_);
    hwnd_ = nullptr;
    if (editBrush_) DeleteObject(editBrush_);
    if (editFont_) DeleteObject(editFont_);
    if (hinst_) UnregisterClassW(kPanelClass, hinst_);
}

float PanelWindow::DpiScale() const { return scale_ > 0.0f ? scale_ : 1.0f; }

void PanelWindow::UpdateScaleFor(const MonitorInfo& m) {
    monitor_ = m.handle;
    dpi_ = m.dpiX ? m.dpiX : 96;
    scale_ = static_cast<float>(dpi_) / 96.0f;
    // 近全屏：工作区（物理像素）换算成逻辑坐标后减去四周边距；屏幕过小时钳制到工作区本身。
    uiW_ = std::min(std::min(kMaxUiW, std::max(kMinUiW, static_cast<float>(RectWidth(m.work)) / scale_ - kWinMargin)),
                    static_cast<float>(RectWidth(m.work)) / scale_);
    uiH_ = std::min(std::min(kMaxUiH, std::max(kMinUiH, static_cast<float>(RectHeight(m.work)) / scale_ - kWinMargin)),
                    static_cast<float>(RectHeight(m.work)) / scale_);
}

RECT PanelWindow::WorkArea() const {
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (monitor_ && GetMonitorInfoW(monitor_, &mi)) return mi.rcWork;
    return PrimaryMonitor().work;
}

bool PanelWindow::EnsureWindow() {
    if (hwnd_) return true;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &PanelWindow::WndProc;
    wc.hInstance = hinst_;
    wc.lpszClassName = kPanelClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = static_cast<HICON>(LoadImageW(hinst_, MAKEINTRESOURCEW(101), IMAGE_ICON, 0, 0, LR_DEFAULTCOLOR | LR_SHARED));
    wc.hIconSm = wc.hIcon;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        log::Line(L"Panel: RegisterClassEx failed: %lu", GetLastError());
        return false;
    }
    // 不置顶：普通顶层窗口（WS_EX_TOPMOST 去掉），和网站一样的窗口层级；
    // WS_EX_APPWINDOW：打开时出现在任务栏 / Dock 任务栏镜像与 Alt-Tab 里；不再用 WS_EX_TOOLWINDOW
    // （工具窗口最小化会缩成屏幕左下角一条黑框且没有任务栏按钮）；WS_EX_NOREDIRECTIONBITMAP 走 DirectComposition。
    const DWORD exStyle = WS_EX_NOREDIRECTIONBITMAP | WS_EX_APPWINDOW;
    // WS_OVERLAPPEDWINDOW 提供可缩放边框与最大化能力；标准边框由 WM_NCCALCSIZE 移除，
    // 边缘缩放靠 WM_NCHITTEST 返回 HT* 边缘码。
    const DWORD style = WS_OVERLAPPEDWINDOW;
    hwnd_ = CreateWindowExW(exStyle, kPanelClass, L"Xianer", style, 0, 0, 100, 100, nullptr, nullptr,
                            hinst_, this);
    if (!hwnd_) {
        log::Line(L"Panel: CreateWindowEx failed: %lu", GetLastError());
        return false;
    }
    if (!edit_) {
        edit_ = CreateWindowExW(0, L"EDIT", nullptr, WS_CHILD | WS_CLIPSIBLINGS | ES_AUTOHSCROLL, 0, 0, 10, 10,
                                hwnd_, nullptr, hinst_, nullptr);
        if (edit_) {
            SendMessageW(edit_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"搜索壁纸…"));
            // 子类化 EDIT：回车提交搜索、Esc 关闭面板（单行 EDIT 默认对回车只会“叮”一声）
            SetWindowLongPtrW(edit_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
            editOrigProc_ = reinterpret_cast<WNDPROC>(
                SetWindowLongPtrW(edit_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&PanelWindow::EditProc)));
        }
    }
    return true;
}

void PanelWindow::EnsureEditFont() {
    if (!edit_) return;
    if (editFont_ && editFontDpi_ == dpi_) return;
    if (editFont_) DeleteObject(editFont_);
    const int px = -static_cast<int>(std::lround(13.0f * DpiScale()));
    editFont_ = CreateFontW(px, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                            CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                            L"Microsoft YaHei UI");
    if (editFont_) SendMessageW(edit_, WM_SETFONT, reinterpret_cast<WPARAM>(editFont_), TRUE);
    editFontDpi_ = dpi_;
}

bool PanelWindow::EnsureRenderer() {
    if (renderer_ && surface_.valid()) return true;
    ReleaseRenderer();
    auto renderer = std::make_unique<Renderer>();
    if (!renderer->Init(hwnd_)) {
        log::Line(L"Panel: renderer init failed");
        return false;
    }
    if (!text_.Init()) {
        log::Line(L"Panel: DirectWrite init failed");
        return false;
    }
    renderer_ = std::move(renderer);
    if (!RecreateSurface()) {
        ReleaseRenderer();
        return false;
    }
    return true;
}

bool PanelWindow::RecreateSurface() {
    if (!renderer_ || !hwnd_) return false;
    surface_.Destroy();
    const float s = DpiScale();
    const UINT w = static_cast<UINT>(std::lround(uiW_ * s));
    const UINT h = static_cast<UINT>(std::lround(uiH_ * s));
    if (!surface_.Create(*renderer_, w, h)) {
        log::Line(L"Panel: surface create failed (%ux%u)", w, h);
        return false;
    }
    return true;
}

void PanelWindow::ReleaseRenderer() {
    thumbs_.clear();
    cardSprites_.clear();
    thumbPending_.clear();
    bigs_.clear();
    heroPending_.clear();
    localThumbs_.clear();
    localPending_.clear();
    heroIndex_ = 0;
    atlas_.Release();
    bigAtlas_.Release();
    cardClip_.Reset();
    heroClip_.Reset();
    surface_.Destroy();
    renderer_.reset();
}

void PanelWindow::PlaceWindow() {
    // 默认尺寸：适中窗口（上限 1240x780 逻辑），居中于工作区；用户可再拖边缩放/最大化
    if (!hwnd_) return;
    const float s = DpiScale();
    const RECT work = WorkArea();
    const float maxW = static_cast<float>(RectWidth(work)) / s;
    const float maxH = static_cast<float>(RectHeight(work)) / s;
    uiW_ = std::min(std::min(kMaxUiW, std::max(kMinUiW, maxW - kWinMargin)), maxW);
    uiH_ = std::min(std::min(kMaxUiH, std::max(kMinUiH, maxH - kWinMargin)), maxH);
    const int w = static_cast<int>(std::lround(uiW_ * s));
    const int h = static_cast<int>(std::lround(uiH_ * s));
    const int mx = std::max(0, (RectWidth(work) - w) / 2);
    const int my = std::max(0, (RectHeight(work) - h) / 2);
    SetWindowPos(hwnd_, HWND_TOP, work.left + mx, work.top + my, w, h, SWP_NOACTIVATE);
    userSized_ = false;
}

void PanelWindow::ApplyDpiChange(UINT newDpi, const RECT* suggested) {
    // WM_DPICHANGED：尺寸按新缩放重算（保持近全屏），位置沿用系统建议并收拢进工作区。
    MonitorInfo target = suggested ? MonitorForRect(*suggested) : MonitorForWindow(hwnd_);
    const UINT oldDpi = dpi_;
    monitor_ = target.handle;
    dpi_ = newDpi ? newDpi : target.dpiX;
    if (!dpi_) dpi_ = 96;
    scale_ = static_cast<float>(dpi_) / 96.0f;
    const RECT work = WorkArea();
    // 保持窗口当前物理尺寸（用户可自由缩放），逻辑尺寸按新 scale 换算
    RECT rcClient{};
    GetClientRect(hwnd_, &rcClient);
    uiW_ = std::max(kMinUiW, static_cast<float>(RectWidth(rcClient)) / scale_);
    uiH_ = std::max(kMinUiH, static_cast<float>(RectHeight(rcClient)) / scale_);
    const int w = static_cast<int>(std::lround(uiW_ * scale_));
    const int h = static_cast<int>(std::lround(uiH_ * scale_));
    RECT want;
    if (suggested) {
        RECT rc{suggested->left, suggested->top, suggested->left + w, suggested->top + h};
        want = ClampRectIn(rc, work);
    } else {
        const int mx = std::max(0, (RectWidth(work) - w) / 2);
        const int my = std::max(0, (RectHeight(work) - h) / 2);
        want = RECT{work.left + mx, work.top + my, work.left + mx + w, work.top + my + h};
    }
    SetWindowPos(hwnd_, HWND_TOP, want.left, want.top, w, h, SWP_NOACTIVATE);
    if (RecreateSurface()) {
        if (view_ == View::Online && !page_.items.empty() && !pageLoading_ &&
            ComputeGrid().capacity() != pageCapacity_) {
            LoadPage(1);
        } else {
            Render();
        }
    }
    log::Line(L"Panel: dpi %u -> %u on '%ls' (%dx%d)", oldDpi, dpi_, target.device.c_str(), w, h);
}

void PanelWindow::HandleDisplayChange() {
    if (!visible_ || !renderer_ || !hwnd_) return;
    const MonitorInfo target = MonitorForWindow(hwnd_);
    monitor_ = target.handle;
    dpi_ = target.dpiX ? target.dpiX : 96;
    scale_ = static_cast<float>(dpi_) / 96.0f;
    const RECT work = WorkArea();
    RECT rcClient{};
    GetClientRect(hwnd_, &rcClient);
    uiW_ = std::max(kMinUiW, static_cast<float>(RectWidth(rcClient)) / scale_);
    uiH_ = std::max(kMinUiH, static_cast<float>(RectHeight(rcClient)) / scale_);
    const int w = static_cast<int>(std::lround(uiW_ * scale_));
    const int h = static_cast<int>(std::lround(uiH_ * scale_));
    RECT cur{};
    GetWindowRect(hwnd_, &cur);
    RECT want{cur.left, cur.top, cur.left + w, cur.top + h};
    want = ClampRectIn(want, work);
    SetWindowPos(hwnd_, HWND_TOP, want.left, want.top, w, h, SWP_NOACTIVATE);
    const bool resized = !surface_.valid() || surface_.width() != static_cast<UINT>(w) ||
                         surface_.height() != static_cast<UINT>(h);
    if (!resized || RecreateSurface()) {
        if (view_ == View::Online && !page_.items.empty() && !pageLoading_ &&
            ComputeGrid().capacity() != pageCapacity_) {
            LoadPage(1);
        } else {
            Render();
        }
    }
    log::Line(L"Panel: display change on '%ls' (%dx%d)", target.device.c_str(), w, h);
}

// 托盘/菜单「打开设置」= 打开面板：窗口打开即首页全屏轮播壁纸，
// 在线壁纸 / 本地壁纸 / 桌面美化从顶栏胶囊导航进入。
void PanelWindow::ShowSettings() { ShowView(View::Home); }

void PanelWindow::ShowLibrary() { ShowView(View::Online); }

void PanelWindow::ShowView(View view) {
    CacheCurrentList();  // 离开当前列表前先记下，切回来可直接还原
    view_ = view;
    if (detailOpen_) {
        detailOpen_ = false;
        detailIndex_ = -1;
        detailId_ = 0;
        detailDl4k_.clear();
        detailNotice_.clear();
        detailNoticeErr_ = false;
        detailBusy_ = 0;
    }
    if (!EnsureWindow()) return;
    EnsureEditFont();
    // 在鼠标所在显示器上打开（多显示器下符合「在哪块屏幕点就在哪块屏幕弹」的直觉）
    POINT cursor{};
    if (!GetCursorPos(&cursor)) cursor = POINT{0, 0};
    const MonitorInfo active = MonitorForPoint(cursor);
    const HMONITOR oldMonitor = monitor_;
    const UINT oldDpi = dpi_;
    UpdateScaleFor(active);
    const bool monitorChanged = active.handle != oldMonitor || dpi_ != oldDpi;
    if (!visible_ || monitorChanged) {
        if (userSized_ && hwnd_ && !IsZoomed(hwnd_)) {
            // 保持用户调整过的尺寸：仅把窗口收拢进目标显示器工作区
            const RECT workNow = WorkArea();
            RECT cur{};
            GetWindowRect(hwnd_, &cur);
            const int w = cur.right - cur.left;
            const int h = cur.bottom - cur.top;
            const int x = std::max(workNow.left, std::min(cur.left, workNow.right - w));
            const int y = std::max(workNow.top, std::min(cur.top, workNow.bottom - h));
            SetWindowPos(hwnd_, HWND_TOP, x, y, w, h, SWP_NOACTIVATE);
        } else {
            PlaceWindow();
        }
    }
    // 逻辑尺寸跟随实际客户区（支持自由缩放/最大化）
    RECT rcClient{};
    GetClientRect(hwnd_, &rcClient);
    uiW_ = std::max(kMinUiW, static_cast<float>(RectWidth(rcClient)) / scale_);
    uiH_ = std::max(kMinUiH, static_cast<float>(RectHeight(rcClient)) / scale_);
    if (!EnsureRenderer()) return;
    EnsureEditFont();
    const UINT ew = static_cast<UINT>(std::lround(uiW_ * scale_));
    const UINT eh = static_cast<UINT>(std::lround(uiH_ * scale_));
    if (surface_.width() != ew || surface_.height() != eh) {
        if (!RecreateSurface()) return;
    }
    if (!visible_ || monitorChanged) {
        log::Line(L"Panel: open on '%ls' (%ux%u, dpi %u)", active.device.c_str(), ew, eh, dpi_);
    }
    if (!visible_) {
        ShowWindow(hwnd_, SW_SHOW);
        visible_ = true;
    } else if (IsIconic(hwnd_)) {
        ShowWindow(hwnd_, SW_RESTORE);
    }
    SetForegroundWindow(hwnd_);
    SetFocus(hwnd_);
    StartWorker();
    RequestMeIfStale(false);
    if (view_ == View::Home) {
        // 首页（轮播列表）：有缓存就直接还原上次的轮播内容与位置，再后台静默刷新；
        // 不先清空/不沿用另一份列表，切回来不会闪。
        if (homeCached_ && !homePage_.items.empty()) {
            ++pageGen_;  // 作废在途旧请求
            dataMode_ = 1;
            page_ = homePage_;
            pageCapacity_ = DesiredPageCapacity();
            pageKey_ = L"home";
            listIdentity_ = L"home";
            requestedPage_ = 1;
            pageLoading_ = false;
            libraryError_.clear();
            statusText_.clear();
            statusError_ = false;
            heroIndex_ = std::clamp(homeHeroIndex_, 0, static_cast<int>(page_.items.size()) - 1);
            RebuildCardSpritesFromThumbs();
            PushPageJob(1, true, pageCapacity_);
        } else {
            LoadPage(1);
        }
    } else if (view_ == View::Online) {
        // 在线壁纸（网格列表）：同一搜索/排序/页码/容量有缓存时先还原，再后台静默刷新
        const int page = onlinePage_.page > 0 ? onlinePage_.page : 1;
        const int capacity = DesiredPageCapacity();
        const std::wstring key = OnlineListKey(page, capacity);
        if (!onlinePage_.items.empty() && onlineKey_ == key) {
            ++pageGen_;
            dataMode_ = 2;
            page_ = onlinePage_;
            pageCapacity_ = capacity;
            pageKey_ = key;
            listIdentity_ = OnlineListIdentity();
            requestedPage_ = page;
            pageLoading_ = false;
            libraryError_.clear();
            statusText_.clear();
            statusError_ = false;
            RebuildCardSpritesFromThumbs();
            PushPageJob(page, false, capacity);
        } else {
            LoadPage(1);
        }
    } else if (view_ == View::Local) {
        statusText_.clear();
        statusError_ = false;
    }
    UpdateHeroTimer();
    Render();
}

void PanelWindow::Refresh() {
    if (visible_ && renderer_) Render();
}

void PanelWindow::Hide() {
    const bool wasVisible = visible_;
    CancelLoginFlow(false);
    CacheCurrentList();  // 记下当前列表与轮播位，重新打开时直接还原
    SuspendWorker();
    ReleaseRenderer();
    if (hwnd_) {
        KillTimer(hwnd_, kTimerHero);
        ShowWindow(hwnd_, SW_HIDE);
    }
    visible_ = false;
    hovered_ = -1;
    trackingMouse_ = false;
    sliderDragItem_ = -1;
    if (hwnd_ && GetCapture() == hwnd_) ReleaseCapture();
    pageLoading_ = false;
    downloadingIndex_ = -1;
    downloadingId_ = 0;
    statusText_.clear();
    if (wasVisible) {
        // 面板是临时界面：隐藏时把刚用过的页面还给系统（工作集），常驻内存回到 Dock 基线。
        SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
        log::Line(L"Panel: hidden");
    }
}

// ---------------------------------------------------------------------------
// 绘制基础
// ---------------------------------------------------------------------------

void PanelWindow::FillRound(ID2D1DeviceContext* dc, const D2D1_RECT_F& rect, float radius,
                            const D2D1_COLOR_F& color) {
    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(dc->CreateSolidColorBrush(color, brush.Put()))) return;
    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(rect, radius, radius);
    dc->FillRoundedRectangle(&rr, brush.Get());
}

void PanelWindow::StrokeRound(ID2D1DeviceContext* dc, const D2D1_RECT_F& rect, float radius,
                              const D2D1_COLOR_F& color, float width) {
    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(dc->CreateSolidColorBrush(color, brush.Put()))) return;
    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(rect, radius, radius);
    dc->DrawRoundedRectangle(&rr, brush.Get(), width);
}

void PanelWindow::Label(ID2D1DeviceContext* dc, const std::wstring& text, const D2D1_RECT_F& rect, float size,
                        int weight, const D2D1_COLOR_F& color, DWRITE_TEXT_ALIGNMENT align, bool wrap) {
    IDWriteTextFormat* fmt = text_.Format(size, weight, align, wrap);
    text_.Draw(dc, text, rect, fmt, color);
}

void PanelWindow::DrawSpriteCover(ID2D1DeviceContext* dc, const AtlasSprite& sp, const D2D1_RECT_F& dst) {
    const float bw = static_cast<float>(sp.w);
    const float bh = static_cast<float>(sp.h);
    const float dw = dst.right - dst.left;
    const float dh = dst.bottom - dst.top;
    if (bw <= 0 || bh <= 0 || dw <= 0 || dh <= 0) return;
    float srcW = bw;
    float srcH = bw * dh / dw;
    if (srcH > bh) {
        srcH = bh;
        srcW = bh * dw / dh;
    }
    const D2D1_RECT_F src =
        D2D1::RectF((bw - srcW) * 0.5f, (bh - srcH) * 0.5f, (bw + srcW) * 0.5f, (bh + srcH) * 0.5f);
    bigAtlas_.Draw(dc, sp, dst, 1.0f, &src);
}

int PanelWindow::AddHot(const D2D1_RECT_F& rect, int action, int param, bool enabled) {
    hots_.push_back(Hot{rect, action, param, enabled});
    return static_cast<int>(hots_.size()) - 1;
}

int PanelWindow::HitTest(float lx, float ly, Hot& out) const {
    for (size_t i = 0; i < hots_.size(); ++i) {
        const Hot& hot = hots_[i];
        if (!hot.enabled) continue;
        if (lx >= hot.rect.left && lx <= hot.rect.right && ly >= hot.rect.top && ly <= hot.rect.bottom) {
            out = hot;
            return static_cast<int>(i);
        }
    }
    return -1;
}

PanelWindow::GridMetrics PanelWindow::ComputeGrid() const {
    // 与 xianer.vip 网站横屏壁纸列表一致的排列：4 列等宽、16:10 封面、列距 24、卡片距 20，
    // 标题压在封面底部的渐变浮层上（.wallpaper-card / .wp-cap）。
    GridMetrics g;
    g.cols = 4;
    g.gapX = 24.0f;
    g.gapY = 20.0f;
    const float inner = uiW_ - g.gx * 2.0f;
    g.cw = (inner - g.gapX * static_cast<float>(g.cols - 1)) / static_cast<float>(g.cols);
    g.ch = g.cw * 10.0f / 16.0f;
    const float gridTop = 84.0f;   // 顶栏（16..52）之下（排序行已去掉）
    g.gy = gridTop;
    const float gridBottom = uiH_ - 96.0f;
    g.rows = std::clamp(static_cast<int>((gridBottom - gridTop + g.gapY) / (g.ch + g.gapY)), 1, 4);
    return g;
}

int PanelWindow::DesiredPageCapacity() const {
    if (view_ == View::Home) return kCarouselPer;
    return ComputeGrid().capacity();
}

void PanelWindow::Render() {
    if (!renderer_ || !surface_.valid() || !model_) return;
    if (!surface_.BeginDraw()) return;
    ID2D1DeviceContext* dc = surface_.dc();
    const float s = DpiScale();
    dc->SetDpi(96.0f * s, 96.0f * s);

    hots_.clear();
    sliderTrackValid_[0] = sliderTrackValid_[1] = sliderTrackValid_[2] = false;
    FillRound(dc, D2D1::RectF(0.5f, 0.5f, uiW_ - 0.5f, uiH_ - 0.5f), kRadiusLg, ColBg());
    StrokeRound(dc, D2D1::RectF(0.5f, 0.5f, uiW_ - 0.5f, uiH_ - 0.5f), kRadiusLg, White(0.08f), 1.0f);

    switch (view_) {
        case View::Home:
            RenderHome(dc);
            break;
        case View::Online:
            RenderOnline(dc);
            break;
        case View::Local:
            RenderLocal(dc);
            break;
        case View::Beautify:
            RenderBeautify(dc);
            break;
    }
    RenderTopBar(dc);
    LayoutChrome();
    surface_.EndDraw();
    renderer_->Commit();  // 新加的视觉与尺寸变化必须提交后才上屏
}

// ---------------------------------------------------------------------------
// 顶栏：纯文字导航 + 无底色搜索（右侧放大镜提交）+ 登录 + 窗口按钮 / 最小化 / 最大化 / 关闭
// ---------------------------------------------------------------------------

void PanelWindow::RenderTopBar(ID2D1DeviceContext* dc) {
    // 左侧：四个导航（首页 / 在线壁纸 / 本地壁纸 / 桌面美化）—— 不画底色，只留文字；当前页加粗提亮
    const wchar_t* navLabels[] = {L"首页", L"在线壁纸", L"本地壁纸", L"桌面美化"};
    const float navWidths[] = {66.0f, 92.0f, 92.0f, 92.0f};
    const View navViews[] = {View::Home, View::Online, View::Local, View::Beautify};
    float x = 20.0f;
    for (int i = 0; i < 4; ++i) {
        const D2D1_RECT_F pill = D2D1::RectF(x, 16.0f, x + navWidths[i], 52.0f);
        const int h = AddHot(pill, ActNavHome + i, 0, true);
        const bool sel = view_ == navViews[i];
        if (h == hovered_ && !sel) FillRound(dc, pill, 18.0f, White(0.08f));
        Label(dc, navLabels[i], pill, 14.0f, sel ? 600 : 400,
              sel ? White(0.98f) : (h == hovered_ ? White(0.88f) : White(0.62f)), DWRITE_TEXT_ALIGNMENT_CENTER);
        x += navWidths[i] + 6.0f;
    }
    const float navEnd = x - 6.0f;

    // 右上窗口按钮：最小化 / 最大化（还原）/ 关闭 —— 不画底色，悬停才淡显
    const float btnRight = uiW_ - 24.0f;
    const float btnW = 32.0f;
    const float btnGap = 4.0f;
    const D2D1_RECT_F close = D2D1::RectF(btnRight - btnW, 16.0f, btnRight, 52.0f);
    const D2D1_RECT_F maxBtn = D2D1::RectF(close.left - btnGap - btnW, 16.0f, close.left - btnGap, 52.0f);
    const D2D1_RECT_F minBtn = D2D1::RectF(maxBtn.left - btnGap - btnW, 16.0f, maxBtn.left - btnGap, 52.0f);
    {
        const int hMin = AddHot(minBtn, ActMinimize, 0, true);
        if (hMin == hovered_) FillRound(dc, minBtn, 10.0f, White(0.14f));
        Label(dc, L"–", minBtn, 17.0f, 400, hMin == hovered_ ? White(0.98f) : White(0.80f),
              DWRITE_TEXT_ALIGNMENT_CENTER);

        const int hMax = AddHot(maxBtn, ActToggleMax, 0, true);
        if (hMax == hovered_) FillRound(dc, maxBtn, 10.0f, White(0.14f));
        Label(dc, IsZoomed(hwnd_) ? L"❒" : L"□", maxBtn, 14.0f, 400,
              hMax == hovered_ ? White(0.98f) : White(0.80f), DWRITE_TEXT_ALIGNMENT_CENTER);

        const int hClose = AddHot(close, ActClose, 0, true);
        if (hClose == hovered_) FillRound(dc, close, 10.0f, White(0.14f));
        Label(dc, L"×", close, 18.0f, 400, hClose == hovered_ ? White(0.98f) : White(0.80f),
              DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    // 登录入口（窗口按钮左边）：未登录只是一行“登录”，不带底色和站点域名
    const AccountSettings& acc = model_->account;
    D2D1_RECT_F login{};
    {
        float lw = 56.0f;
        std::wstring text = L"登录";
        bool primary = false;
        if (acc.linked) {
            lw = 172.0f;
            const bool vipOn = IsAccountVip(acc.vipLevel, acc.vipExpire, NowUnixSec());
            const wchar_t* tag = acc.vipLevel >= 2 ? L"SVIP" : L"VIP";
            text = (acc.name.empty() ? L"已登录" : acc.name) + (vipOn ? (std::wstring(L" · ") + tag) : std::wstring());
        } else if (loginStage_ == LoginStage::Waiting) {
            lw = 216.0f;
            text = L"代码 " + deviceLogin_.userCode + L" · 点击取消";
        } else if (loginStage_ == LoginStage::Requesting) {
            lw = 168.0f;
            text = L"正在获取代码…";
        } else {
            primary = true;
        }
        login = D2D1::RectF(minBtn.left - 16.0f - lw, 16.0f, minBtn.left - 16.0f, 52.0f);
        const int h = AddHot(login, ActTopLogin, 0, true);
        if (primary) {
            if (h == hovered_) FillRound(dc, login, 18.0f, White(0.12f));
            Label(dc, text, login, 13.0f, 600, h == hovered_ ? White(1.0f) : White(0.92f),
                  DWRITE_TEXT_ALIGNMENT_CENTER);
        } else {
            FillRound(dc, login, 18.0f, h == hovered_ ? White(0.14f) : White(0.08f));
            StrokeRound(dc, login, 18.0f, White(0.10f), 1.0f);
            Label(dc, text, login, 13.0f, 500, ColInk(), DWRITE_TEXT_ALIGNMENT_CENTER);
        }
    }

    // 搜索（首页与在线壁纸视图都显示）：无底色无边框，左侧是输入内容/占位文字，右侧一枚放大镜即提交按钮
    // （EDIT 子窗口只负责接收输入与输入法，画面上的文字由这里自行绘制）
    if (view_ == View::Home || view_ == View::Online) {
        const float right = login.left - 12.0f;
        const float left = std::max(navEnd + 12.0f, right - 300.0f);
        if (right - left >= 150.0f) {
            const D2D1_RECT_F search = D2D1::RectF(left, 16.0f, right, 52.0f);
            const int h = AddHot(search, ActSearchSubmit, 0, true);
            editRect_ = D2D1::RectF(search.left + 6.0f, 22.0f, search.right - 42.0f, 46.0f);
            const D2D1_RECT_F textRect = D2D1::RectF(search.left + 6.0f, 22.0f, search.right - 44.0f, 46.0f);
            wchar_t qbuf[160]{};
            if (edit_) GetWindowTextW(edit_, qbuf, 160);
            if (qbuf[0]) {
                Label(dc, qbuf, textRect, 13.0f, 400, White(0.94f), DWRITE_TEXT_ALIGNMENT_LEADING);
            } else {
                Label(dc, L"搜索壁纸…", textRect, 13.0f, 400, White(0.50f), DWRITE_TEXT_ALIGNMENT_LEADING);
            }
            ComPtr<ID2D1SolidColorBrush> icon;
            if (SUCCEEDED(dc->CreateSolidColorBrush(h == hovered_ ? White(0.95f) : White(0.72f), icon.Put()))) {
                const D2D1_POINT_2F c = D2D1::Point2F(search.right - 26.0f, 33.0f);
                dc->DrawEllipse(D2D1::Ellipse(c, 6.0f, 6.0f), icon.Get(), 1.6f);
                dc->DrawLine(D2D1::Point2F(c.x + 4.4f, c.y + 4.4f), D2D1::Point2F(c.x + 8.6f, c.y + 8.6f), icon.Get(),
                             1.8f);
            }
        } else {
            editRect_ = D2D1_RECT_F{};
        }
    } else {
        editRect_ = D2D1_RECT_F{};
    }
}

void PanelWindow::LayoutChrome() {
    if (!edit_ || !hwnd_) return;
    const float s = DpiScale();
    const int x = static_cast<int>(std::lround(editRect_.left * s));
    const int y = static_cast<int>(std::lround(editRect_.top * s));
    const int w = static_cast<int>(std::lround((editRect_.right - editRect_.left) * s));
    const int h = static_cast<int>(std::lround((editRect_.bottom - editRect_.top) * s));
    if (w > 0 && h > 0 && (!editPlaced_ || x != editPlacedX_ || y != editPlacedY_)) {
        SetWindowPos(edit_, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
        editPlaced_ = true;
        editPlacedX_ = x;
        editPlacedY_ = y;
    }
    const bool show = visible_ && (view_ == View::Home || view_ == View::Online) && w > 0;
    ShowWindow(edit_, show ? SW_SHOWNOACTIVATE : SW_HIDE);
}

// ---------------------------------------------------------------------------
// 首页视图：全屏轮播壁纸（张数 = 网站后台「设置 → 桌面端轮播」配置的张数，未配置默认 12 张）
// ---------------------------------------------------------------------------

void PanelWindow::RenderHome(ID2D1DeviceContext* dc) {
    RenderHero(dc);
    if (!statusText_.empty()) {
        Label(dc, statusText_, D2D1::RectF(28.0f, 100.0f, uiW_ - 28.0f, 124.0f), 12.0f, 500,
              statusError_ ? ColErr() : Rgba(0.62f, 0.82f, 0.68f, 1.0f), DWRITE_TEXT_ALIGNMENT_LEADING);
    }
}

// ---------------------------------------------------------------------------
// 在线壁纸视图：与 xianer.vip 网站同款的 4 列纯封面卡片网格（+ 搜索 / 分页）
// ---------------------------------------------------------------------------

void PanelWindow::RenderOnline(ID2D1DeviceContext* dc) {
    const GridMetrics g = ComputeGrid();
    if (searchActive_) {
        wchar_t buf[160]{};
        _snwprintf_s(buf, _countof(buf), _TRUNCATE, L"搜索 “%ls” · 共 %d 张", searchQuery_.c_str(), page_.total);
        Label(dc, buf, D2D1::RectF(g.gx, 54.0f, g.gx + 420.0f, 78.0f), 13.0f, 500, ColInk(),
              DWRITE_TEXT_ALIGNMENT_LEADING);
        const D2D1_RECT_F clear = D2D1::RectF(g.gx + 432.0f, 52.0f, g.gx + 512.0f, 78.0f);
        const int h = detailOpen_ ? -1 : AddHot(clear, ActSearchClear, 0, true);
        FillRound(dc, clear, 13.0f, h == hovered_ ? White(0.14f) : White(0.07f));
        Label(dc, L"清除", clear, 12.0f, 400, ColMuted(), DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    if (pageLoading_ && page_.items.empty()) {
        Label(dc, L"正在加载壁纸…", D2D1::RectF(g.gx, g.gy, uiW_ - g.gx, g.gy + 120.0f), 14.0f, 400, ColMuted(),
              DWRITE_TEXT_ALIGNMENT_CENTER);
    } else if (!libraryError_.empty()) {
        Label(dc, libraryError_, D2D1::RectF(g.gx, g.gy, uiW_ - g.gx, g.gy + 60.0f), 14.0f, 500, ColErr(),
              DWRITE_TEXT_ALIGNMENT_CENTER);
        const D2D1_RECT_F retry = D2D1::RectF(uiW_ * 0.5f - 52.0f, g.gy + 80.0f, uiW_ * 0.5f + 52.0f, g.gy + 116.0f);
        const int h = detailOpen_ ? -1 : AddHot(retry, ActReload, 0, true);
        FillRound(dc, retry, 10.0f, h == hovered_ ? White(0.14f) : White(0.07f));
        Label(dc, L"重试", retry, 13.0f, 500, ColInk(), DWRITE_TEXT_ALIGNMENT_CENTER);
    } else if (page_.items.empty()) {
        Label(dc, searchActive_ ? L"没有匹配的壁纸，换个关键词试试" : L"这个分类下暂时没有静态壁纸",
              D2D1::RectF(g.gx, g.gy + 40.0f, uiW_ - g.gx, g.gy + 100.0f), 14.0f, 400, ColMuted(),
              DWRITE_TEXT_ALIGNMENT_CENTER);
    } else {
        // 封面圆角裁剪几何（半径与网站卡片 --radius 一致）
        if (!cardClip_ || cardClipW_ != g.cw || cardClipH_ != g.ch) {
            cardClip_.Reset();
            if (ID2D1Factory1* factory = renderer_->d2dFactory()) {
                factory->CreateRoundedRectangleGeometry(
                    D2D1::RoundedRect(D2D1::RectF(0.0f, 0.0f, g.cw, g.ch), kRadius, kRadius), cardClip_.Put());
                cardClipW_ = g.cw;
                cardClipH_ = g.ch;
            }
        }
        const int n = std::min<int>(static_cast<int>(page_.items.size()), g.capacity());
        for (int i = 0; i < n; ++i) {
            const int col = i % g.cols;
            const int row = i / g.cols;
            const float x = g.gx + static_cast<float>(col) * (g.cw + g.gapX);
            const float y = g.gy + static_cast<float>(row) * (g.ch + g.gapY);
            const D2D1_RECT_F card = D2D1::RectF(x, y, x + g.cw, y + g.ch);
            const int h = detailOpen_ ? -1 : AddHot(card, ActPickCard, i, !pageLoading_);

            // 纯封面卡片：不叠标题、不加底部渐变层；悬停时描一圈细边
            FillRound(dc, card, kRadius, ColCard());
            if (i < static_cast<int>(cardSprites_.size()) && EnsureCardSprite(static_cast<size_t>(i))) {
                const AtlasSprite& sp = cardSprites_[static_cast<size_t>(i)];
                const float bw = static_cast<float>(sp.w);
                const float bh = static_cast<float>(sp.h);
                float srcW = bw;
                float srcH = bw * g.ch / g.cw;
                if (srcH > bh) {
                    srcH = bh;
                    srcW = bh * g.cw / g.ch;
                }
                const D2D1_RECT_F src = D2D1::RectF((bw - srcW) * 0.5f, (bh - srcH) * 0.5f, (bw + srcW) * 0.5f,
                                                    (bh + srcH) * 0.5f);
                if (cardClip_) {
                    const D2D1_LAYER_PARAMETERS1 layer = D2D1::LayerParameters1(
                        D2D1::InfiniteRect(), cardClip_.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                        D2D1::Matrix3x2F::Translation(x, y));
                    dc->PushLayer(layer, nullptr);
                    atlas_.Draw(dc, sp, card, 1.0f, &src);
                    dc->PopLayer();
                } else {
                    atlas_.Draw(dc, sp, card, 1.0f, &src);
                }
            } else {
                Label(dc, L"加载中…", card, 11.0f, 400, ColMuted(), DWRITE_TEXT_ALIGNMENT_CENTER);
            }
            if (h == hovered_) StrokeRound(dc, card, kRadius, ColGoldBright(), 1.5f);
        }
    }

    // 状态行
    {
        std::wstring st = statusText_;
        bool err = statusError_;
        if (st.empty() && pageLoading_) {
            st = L"正在加载…";
            err = false;
        }
        if (st.empty()) st = L"点击卡片查看壁纸详情";
        const D2D1_COLOR_F color =
            statusText_.empty() ? ColMuted() : (err ? ColErr() : Rgba(0.62f, 0.82f, 0.68f, 1.0f));
        Label(dc, st, D2D1::RectF(g.gx, uiH_ - 78.0f, uiW_ - g.gx, uiH_ - 54.0f), 12.0f, 400, color,
              DWRITE_TEXT_ALIGNMENT_LEADING);
    }

    // 分页
    const bool canPrev = page_.page > 1 && !pageLoading_;
    const bool canNext = page_.page < page_.pages && !pageLoading_;
    {
        const D2D1_RECT_F prev = D2D1::RectF(g.gx, uiH_ - 50.0f, g.gx + 104.0f, uiH_ - 20.0f);
        const int h = detailOpen_ ? -1 : AddHot(prev, ActPrevPage, 0, canPrev);
        FillRound(dc, prev, 15.0f, (h == hovered_ && canPrev) ? White(0.13f) : White(0.06f));
        Label(dc, L"上一页", prev, 12.0f, 400, canPrev ? ColInk() : White(0.28f), DWRITE_TEXT_ALIGNMENT_CENTER);

        wchar_t pbuf[96]{};
        _snwprintf_s(pbuf, _countof(pbuf), _TRUNCATE, L"第 %d / %d 页 · 共 %d 张", page_.page, page_.pages,
                     page_.total);
        Label(dc, pbuf, D2D1::RectF(g.gx + 120.0f, uiH_ - 50.0f, uiW_ - g.gx - 120.0f, uiH_ - 20.0f), 12.0f, 400,
              ColMuted(), DWRITE_TEXT_ALIGNMENT_CENTER);

        const D2D1_RECT_F next = D2D1::RectF(uiW_ - g.gx - 104.0f, uiH_ - 50.0f, uiW_ - g.gx, uiH_ - 20.0f);
        const int h2 = detailOpen_ ? -1 : AddHot(next, ActNextPage, 0, canNext);
        FillRound(dc, next, 15.0f, (h2 == hovered_ && canNext) ? White(0.13f) : White(0.06f));
        Label(dc, L"下一页", next, 12.0f, 400, canNext ? ColInk() : White(0.28f), DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    if (detailOpen_) RenderDetail(dc);
}

// 壁纸详情弹层：大图预览 + 「设为壁纸」+「下载 4K 原图」（下载过之后变成「打开文件夹」）
void PanelWindow::RenderDetail(ID2D1DeviceContext* dc) {
    // 遮罩（全窗变暗；顶栏在视图之后绘制，保持可用）
    FillRound(dc, D2D1::RectF(0.0f, 0.0f, uiW_, uiH_), kRadiusLg, Rgba(0.0f, 0.0f, 0.0f, 0.58f));

    const float mw = std::clamp(uiW_ * 0.70f, 540.0f, 1000.0f);
    const float maxH = std::clamp(uiH_ * 0.80f, 380.0f, 640.0f);
    const float top = 84.0f;
    const float avail = std::max(200.0f, uiH_ - top - 20.0f);
    const float mh = std::min(maxH, avail);
    const float mx = (uiW_ - mw) * 0.5f;
    const float my = top + (avail - mh) * 0.5f;
    const D2D1_RECT_F modal = D2D1::RectF(mx, my, mx + mw, my + mh);

    FillRound(dc, modal, 18.0f, ColSoft());
    StrokeRound(dc, modal, 18.0f, White(0.10f), 1.0f);

    const float barH = 78.0f;
    const D2D1_RECT_F img = D2D1::RectF(mx + 16.0f, my + 16.0f, mx + mw - 16.0f, my + mh - barH);

    // 大图：原图（hero:<id>）→ 缩略图撑场 → 占位；没有原图就排队下载
    const std::wstring key = L"hero:" + std::to_wstring(detailId_);
    const auto bigIt = bigs_.find(key);
    const bool haveBig = (bigIt != bigs_.end() && bigAtlas_.Alive(bigIt->second.sprite));
    bool drew = false;
    if (haveBig) {
        bigIt->second.lastUse = ++useClock_;
        bigAtlas_.Touch(key);
        DrawSpriteCover(dc, bigIt->second.sprite, img);
        drew = true;
    } else if (detailIndex_ >= 0 && detailIndex_ < static_cast<int>(cardSprites_.size()) &&
               EnsureCardSprite(static_cast<size_t>(detailIndex_))) {
        const AtlasSprite& sp = cardSprites_[static_cast<size_t>(detailIndex_)];
        const float bw = static_cast<float>(sp.w);
        const float bh = static_cast<float>(sp.h);
        const float dw = img.right - img.left;
        const float dh = img.bottom - img.top;
        float srcW = bw;
        float srcH = bw * dh / dw;
        if (srcH > bh) {
            srcH = bh;
            srcW = bh * dw / dh;
        }
        const D2D1_RECT_F src =
            D2D1::RectF((bw - srcW) * 0.5f, (bh - srcH) * 0.5f, (bw + srcW) * 0.5f, (bh + srcH) * 0.5f);
        atlas_.Draw(dc, sp, img, 1.0f, &src);
        drew = true;
    }
    if (!drew) {
        FillRound(dc, img, 8.0f, ColCard());
        Label(dc, L"高清图加载中…", img, 13.0f, 400, ColMuted(), DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    if (!haveBig && !detailFullUrl_.empty() && heroPending_.insert(detailId_).second) {
        WorkerJob job;
        job.kind = JobKind::FetchHero;
        job.gen = pageGen_;
        job.index = detailIndex_;
        job.id = detailId_;
        job.url = detailFullUrl_;
        PushJob(std::move(job));
    }

    // 关闭按钮（弹层右上角，压在图上）
    {
        const D2D1_RECT_F close =
            D2D1::RectF(modal.right - 48.0f, modal.top + 26.0f, modal.right - 16.0f, modal.top + 58.0f);
        const int h = AddHot(close, ActDetailClose, 0, true);
        FillRound(dc, close, 16.0f, h == hovered_ ? Rgba(0.0f, 0.0f, 0.0f, 0.72f) : Rgba(0.0f, 0.0f, 0.0f, 0.48f));
        Label(dc, L"×", close, 18.0f, 400, White(0.95f), DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    // 底部信息：标题 + #id · 分辨率 · 今日 4K / 导入剩余次数 · 状态
    const float barRight = mx + mw - 18.0f;
    const float dlW = 132.0f;
    const float impW = 112.0f;
    const float setW = 108.0f;
    const float gap = 10.0f;
    const float infoRight = barRight - dlW - gap - impW - gap - setW - 14.0f;
    const float infoW = std::max(100.0f, infoRight - (mx + 18.0f));
    const std::wstring title = detailTitle_.empty() ? (L"#" + std::to_wstring(detailId_)) : detailTitle_;
    Label(dc, FitText(title, infoW, 13.0f),
          D2D1::RectF(mx + 18.0f, my + mh - barH + 14.0f, infoRight, my + mh - barH + 38.0f), 13.0f, 600,
          White(0.95f), DWRITE_TEXT_ALIGNMENT_LEADING);
    std::wstring sub = L"#" + std::to_wstring(detailId_);
    if (detailW_ > 0 && detailH_ > 0) {
        sub += L" · " + std::to_wstring(detailW_) + L" × " + std::to_wstring(detailH_);
    }
    if (page_.quotaLeft >= 0) {
        sub += L" · 4K 剩余 " + std::to_wstring(page_.quotaLeft) + L" 次";
    }
    if (page_.importLeft >= 0) {
        sub += L" · 导入剩余 " + std::to_wstring(page_.importLeft) + L" 次";
    }
    const bool hasNotice = !detailNotice_.empty();
    if (hasNotice) sub += L" · " + detailNotice_;
    Label(dc, FitText(sub, infoW, 11.0f),
          D2D1::RectF(mx + 18.0f, my + mh - barH + 40.0f, infoRight, my + mh - barH + 62.0f), 11.0f, 400,
          hasNotice ? (detailNoticeErr_ ? ColErr() : Rgba(0.62f, 0.82f, 0.68f, 1.0f)) : White(0.55f),
          DWRITE_TEXT_ALIGNMENT_LEADING);

    // 按钮：设为壁纸 / 导入到本地（复制进本地壁纸库，消耗每日导入次数）/ 下载 4K 原图（打开网站 4K 链接）
    const float by = my + mh - barH + (barH - 38.0f) * 0.5f;
    const D2D1_RECT_F dl = D2D1::RectF(barRight - dlW, by, barRight, by + 38.0f);
    const D2D1_RECT_F imp = D2D1::RectF(dl.left - gap - impW, by, dl.left - gap, by + 38.0f);
    const D2D1_RECT_F set = D2D1::RectF(imp.left - gap - setW, by, imp.left - gap, by + 38.0f);
    {
        const int h1 = AddHot(dl, ActDownloadDetail, 0, detailBusy_ == 0);
        FillRound(dc, dl, 12.0f, h1 == hovered_ ? White(0.18f) : White(0.10f));
        StrokeRound(dc, dl, 12.0f, White(0.14f), 1.0f);
        const bool has4k = !detailDl4k_.empty();
        Label(dc, L"下载 4K 原图", dl, 12.0f, 500, has4k ? White(0.92f) : White(0.45f),
              DWRITE_TEXT_ALIGNMENT_CENTER);

        const int hi = AddHot(imp, ActImportDetail, 0, detailBusy_ == 0);
        const bool importing = detailBusy_ == 2;
        FillRound(dc, imp, 12.0f,
                  detailBusy_ != 0 ? White(0.10f) : (hi == hovered_ ? ColGoldBright() : ColGold()));
        Label(dc, importing ? L"导入中…" : L"导入到本地", imp, 12.0f, 600,
              detailBusy_ != 0 ? White(0.55f) : White(0.98f), DWRITE_TEXT_ALIGNMENT_CENTER);

        const int h2 = AddHot(set, ActApplyDetail, 0, detailBusy_ == 0);
        FillRound(dc, set, 12.0f, h2 == hovered_ ? White(0.26f) : White(0.16f));
        StrokeRound(dc, set, 12.0f, White(0.18f), 1.0f);
        Label(dc, detailBusy_ == 1 ? L"设置中…" : L"设为壁纸", set, 12.0f, 600,
              detailBusy_ == 1 ? White(0.55f) : White(0.96f), DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    // 弹层本体吞掉点击（点在图/空白处不关闭），弹层外点遮罩关闭（顶栏区域除外）
    AddHot(modal, ActNone, 0, true);
    AddHot(D2D1::RectF(0.0f, kTopBar, uiW_, uiH_), ActDetailClose, 0, true);
}

void PanelWindow::RenderHero(ID2D1DeviceContext* dc) {
    // 全屏轮播：铺满整个窗口
    const D2D1_RECT_F hero = D2D1::RectF(0.0f, 0.0f, uiW_, uiH_);
    const int n = static_cast<int>(page_.items.size());

    if (pageLoading_ && n == 0) {
        FillRound(dc, hero, kRadiusLg, ColSoft());
        Label(dc, L"正在加载壁纸…", hero, 15.0f, 400, ColMuted(), DWRITE_TEXT_ALIGNMENT_CENTER);
        return;
    }
    if (!libraryError_.empty()) {
        FillRound(dc, hero, kRadiusLg, ColSoft());
        Label(dc, libraryError_, D2D1::RectF(0.0f, uiH_ * 0.38f - 30.0f, uiW_, uiH_ * 0.38f + 10.0f), 15.0f, 500,
              ColErr(), DWRITE_TEXT_ALIGNMENT_CENTER);
        const D2D1_RECT_F retry = D2D1::RectF(uiW_ * 0.5f - 56.0f, uiH_ * 0.38f + 32.0f, uiW_ * 0.5f + 56.0f,
                                              uiH_ * 0.38f + 72.0f);
        const int h = AddHot(retry, ActReload, 0, true);
        FillRound(dc, retry, 10.0f, h == hovered_ ? White(0.14f) : White(0.07f));
        Label(dc, L"重试", retry, 13.0f, 500, ColInk(), DWRITE_TEXT_ALIGNMENT_CENTER);
        return;
    }
    if (n == 0) {
        FillRound(dc, hero, kRadiusLg, ColSoft());
        Label(dc, L"这个分类下暂时没有静态壁纸", hero, 14.0f, 400, ColMuted(), DWRITE_TEXT_ALIGNMENT_CENTER);
        return;
    }

    const int idx = std::clamp(heroIndex_, 0, n - 1);
    const OnlineWallpaper& w = page_.items[static_cast<size_t>(idx)];

    // 圆角裁剪（与窗口圆角重合）
    if (!heroClip_ || heroClipW_ != uiW_ || heroClipH_ != uiH_) {
        heroClip_.Reset();
        if (ID2D1Factory1* factory = renderer_->d2dFactory()) {
            factory->CreateRoundedRectangleGeometry(D2D1::RoundedRect(hero, kRadiusLg, kRadiusLg), heroClip_.Put());
            heroClipW_ = uiW_;
            heroClipH_ = uiH_;
        }
    }
    if (heroClip_) {
        const D2D1_LAYER_PARAMETERS1 layer = D2D1::LayerParameters1(
            D2D1::InfiniteRect(), heroClip_.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::Matrix3x2F::Identity());
        dc->PushLayer(layer, nullptr);
    }
    const std::wstring heroKey = L"hero:" + std::to_wstring(w.id);
    const auto bigIt = bigs_.find(heroKey);
    if (bigIt != bigs_.end() && bigAtlas_.Alive(bigIt->second.sprite)) {
        bigIt->second.lastUse = ++useClock_;
        bigAtlas_.Touch(heroKey);
        DrawSpriteCover(dc, bigIt->second.sprite, hero);
    } else {
        // 高清图未就绪：先用缩略图撑满（模糊但即时），同时排队下载原图
        if (EnsureCardSprite(static_cast<size_t>(idx))) {
            const AtlasSprite& sp = cardSprites_[static_cast<size_t>(idx)];
            const float bw = static_cast<float>(sp.w);
            const float bh = static_cast<float>(sp.h);
            float srcW = bw;
            float srcH = bw * uiH_ / uiW_;
            if (srcH > bh) {
                srcH = bh;
                srcW = bh * uiW_ / uiH_;
            }
            const D2D1_RECT_F src = D2D1::RectF((bw - srcW) * 0.5f, (bh - srcH) * 0.5f, (bw + srcW) * 0.5f,
                                                (bh + srcH) * 0.5f);
            atlas_.Draw(dc, sp, hero, 1.0f, &src);
        } else {
            FillRound(dc, hero, kRadiusLg, ColSoft());
        }
        if (heroPending_.insert(w.id).second) {
            WorkerJob job;
            job.kind = JobKind::FetchHero;
            job.gen = pageGen_;
            job.index = idx;
            job.id = w.id;
            job.url = w.fullUrl;
            PushJob(std::move(job));
        }
        Label(dc, L"高清图加载中…", D2D1::RectF(uiW_ - 180.0f, 100.0f, uiW_ - 24.0f, 124.0f), 11.0f, 400,
              White(0.55f), DWRITE_TEXT_ALIGNMENT_TRAILING);
    }
    if (heroClip_) dc->PopLayer();

    // 底部不加任何渐变/背景层：壁纸原样铺到底

    // 底部只保留一行小字 #id-xianer.vip（去掉标题）+ 半透明底色的「设为壁纸」
    wchar_t sub[96]{};
    _snwprintf_s(sub, _countof(sub), _TRUNCATE, L"#%lld-xianer.vip", w.id);
    Label(dc, sub, D2D1::RectF(28.0f, uiH_ - 42.0f, 420.0f, uiH_ - 18.0f), 11.0f, 400, White(0.62f),
          DWRITE_TEXT_ALIGNMENT_LEADING);

    const D2D1_RECT_F apply = D2D1::RectF(uiW_ - 232.0f, uiH_ - 84.0f, uiW_ - 28.0f, uiH_ - 48.0f);
    {
        const int h = AddHot(apply, ActApplyHero, 0, !pageLoading_ && downloadingId_ == 0);
        FillRound(dc, apply, 18.0f, h == hovered_ ? Rgba(0.0f, 0.0f, 0.0f, 0.62f) : Rgba(0.0f, 0.0f, 0.0f, 0.42f));
        StrokeRound(dc, apply, 18.0f, White(0.18f), 1.0f);
        Label(dc, downloadingId_ == w.id ? L"下载中…" : L"设为壁纸", apply, 14.0f, 600, White(0.98f),
              DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    // 左右箭头
    {
        const D2D1_RECT_F left = D2D1::RectF(28.0f, uiH_ * 0.5f - 26.0f, 76.0f, uiH_ * 0.5f + 26.0f);
        const int h = AddHot(left, ActHeroPrev, 0, n > 1);
        FillRound(dc, left, 24.0f, h == hovered_ ? White(0.26f) : White(0.14f));
        Label(dc, L"‹", left, 22.0f, 400, White(0.9f), DWRITE_TEXT_ALIGNMENT_CENTER);
        const D2D1_RECT_F right = D2D1::RectF(uiW_ - 76.0f, uiH_ * 0.5f - 26.0f, uiW_ - 28.0f, uiH_ * 0.5f + 26.0f);
        const int h2 = AddHot(right, ActHeroNext, 0, n > 1);
        FillRound(dc, right, 24.0f, h2 == hovered_ ? White(0.26f) : White(0.14f));
        Label(dc, L"›", right, 22.0f, 400, White(0.9f), DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    // 圆点指示器（个数跟随后台配置的张数；张数很多时自动收紧间距）
    float step = 16.0f;
    const float maxSpan = std::max(120.0f, uiW_ - 160.0f);
    if (static_cast<float>(n) * step > maxSpan) step = std::max(6.0f, maxSpan / static_cast<float>(n));
    const float half = std::min(9.0f, step * 0.5f);
    for (int k = 0; k < n; ++k) {
        const float cx = uiW_ * 0.5f - static_cast<float>(n - 1) * (step * 0.5f) + static_cast<float>(k) * step;
        const D2D1_RECT_F dot = D2D1::RectF(cx - half, uiH_ - 38.0f, cx + half, uiH_ - 10.0f);
        const int h = AddHot(dot, ActHeroDot, k, true);
        ComPtr<ID2D1SolidColorBrush> brush;
        const float alpha = (h == hovered_ ? 0.65f : 0.35f);
        if (SUCCEEDED(dc->CreateSolidColorBrush(k == heroIndex_ ? White(0.95f) : White(alpha), brush.Put()))) {
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, uiH_ - 24.0f), k == heroIndex_ ? 4.5f : 3.5f,
                                          k == heroIndex_ ? 4.5f : 3.5f),
                            brush.Get());
        }
    }
}

// ---------------------------------------------------------------------------
// 本地壁纸视图
// ---------------------------------------------------------------------------

void PanelWindow::RenderLocal(ID2D1DeviceContext* dc) {
    // 本地壁纸 = 导入制：图片复制进壁纸库后在下面的网格里列出，点卡片设为壁纸、右上角 × 移除；
    // 顶部两行分别是「导入壁纸 / 填充方式」与「壁纸轮播开关 + 间隔」。
    const WallpaperSettings& wp = model_->wallpaper;
    const std::vector<std::wstring>& list = wp.localList;
    const float gx = 24.0f;

    // ---- 第 1 行（y 84..118）：导入壁纸 / 填充方式（右对齐） ----
    {
        const float y = 84.0f;
        const float h = 34.0f;
        const D2D1_RECT_F imp = D2D1::RectF(gx, y, gx + 116.0f, y + h);
        const int hImp = AddHot(imp, ActPickLocal, 0, true);
        FillRound(dc, imp, 17.0f, hImp == hovered_ ? ColGoldBright() : ColGold());
        Label(dc, L"导入壁纸", imp, 13.0f, 600, White(0.98f), DWRITE_TEXT_ALIGNMENT_CENTER);

        const float chipW = 62.0f;
        const float chipGap = 6.0f;
        const int fitCount = WallpaperFitCount();
        const float chipsW = fitCount * chipW + (fitCount - 1) * chipGap;
        const float chipsX = uiW_ - gx - chipsW;
        Label(dc, L"填充方式", D2D1::RectF(chipsX - 72.0f, y, chipsX - 10.0f, y + h), 12.5f, 500, ColMuted(),
              DWRITE_TEXT_ALIGNMENT_LEADING);
        const WallpaperFit currentFit = WallpaperFitFromString(wp.fit);
        for (int i = 0; i < fitCount; ++i) {
            const float bx = chipsX + static_cast<float>(i) * (chipW + chipGap);
            const D2D1_RECT_F seg = D2D1::RectF(bx, y, bx + chipW, y + h);
            const int hFit = AddHot(seg, ActSetFit, i, true);
            const WallpaperFit fit = WallpaperFitAt(i);
            const bool sel = fit == currentFit;
            FillRound(dc, seg, 17.0f, sel ? White(0.14f) : (hFit == hovered_ ? White(0.10f) : White(0.06f)));
            Label(dc, WallpaperFitLabel(fit), seg, 12.0f, sel ? 600 : 400, sel ? White(0.95f) : ColInk(),
                  DWRITE_TEXT_ALIGNMENT_CENTER);
        }
    }

    // ---- 第 2 行（y 128..158）：壁纸轮播开关 + 间隔 + 说明 ----
    {
        const float y = 128.0f;
        const float h = 30.0f;
        const D2D1_RECT_F toggle = D2D1::RectF(gx, y, gx + 152.0f, y + h);
        const int hTog = AddHot(toggle, ActToggleRotate, 0, true);
        Label(dc, L"壁纸轮播", D2D1::RectF(gx, y, gx + 68.0f, y + h), 13.0f, 600, ColInk(),
              DWRITE_TEXT_ALIGNMENT_LEADING);
        const float cy = y + h * 0.5f;
        const D2D1_RECT_F track = D2D1::RectF(gx + 78.0f, cy - 11.0f, gx + 116.0f, cy + 11.0f);
        FillRound(dc, track, 11.0f,
                  wp.rotate ? (hTog == hovered_ ? ColGoldBright() : ColGold())
                            : (hTog == hovered_ ? White(0.26f) : White(0.18f)));
        ComPtr<ID2D1SolidColorBrush> knob;
        if (SUCCEEDED(dc->CreateSolidColorBrush(White(wp.rotate ? 1.0f : 0.88f), knob.Put()))) {
            const float kx = wp.rotate ? track.right - 11.0f : track.left + 11.0f;
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, cy), 8.0f, 8.0f), knob.Get());
        }

        static const int kPresets[] = {5, 15, 30, 60};
        static const wchar_t* const kPresetLabels[] = {L"5 分钟", L"15 分钟", L"30 分钟", L"1 小时"};
        const float chipW = 66.0f;
        const float chipGap = 6.0f;
        float cx = gx + 190.0f;
        Label(dc, L"间隔", D2D1::RectF(cx - 46.0f, y, cx - 8.0f, y + h), 12.0f, 400, ColMuted(),
              DWRITE_TEXT_ALIGNMENT_LEADING);
        for (int i = 0; i < 4; ++i) {
            const D2D1_RECT_F seg = D2D1::RectF(cx, y + 1.0f, cx + chipW, y + h - 1.0f);
            const int hChip = AddHot(seg, ActSetRotateMinutes, kPresets[i], true);
            const bool sel = wp.rotate && wp.rotateMinutes == kPresets[i];
            FillRound(dc, seg, 14.0f, sel ? White(0.14f) : (hChip == hovered_ ? White(0.10f) : White(0.05f)));
            Label(dc, kPresetLabels[i], seg, 12.0f, sel ? 600 : 400,
                  sel ? White(0.95f) : (wp.rotate ? ColInk() : White(0.55f)), DWRITE_TEXT_ALIGNMENT_CENTER);
            cx += chipW + chipGap;
        }

        std::wstring hint;
        bool hintErr = false;
        if (wp.rotate && list.size() < 2) {
            hint = L"至少导入 2 张壁纸后才会自动切换";
            hintErr = true;
        } else if (wp.rotate) {
            wchar_t buf[96]{};
            _snwprintf_s(buf, _countof(buf), _TRUNCATE, L"每 %d 分钟自动切换到下一张（共 %zu 张）", wp.rotateMinutes,
                         list.size());
            hint = buf;
        } else {
            hint = L"开启后按间隔自动切换本地壁纸";
        }
        const float hintLeft = cx + 8.0f;
        if (uiW_ - gx - hintLeft > 120.0f) {
            Label(dc, hint, D2D1::RectF(hintLeft, y, uiW_ - gx, y + h), 12.0f, 400,
                  hintErr ? ColErr() : ColMuted(), DWRITE_TEXT_ALIGNMENT_LEADING);
        }
    }

    // ---- 壁纸库网格（4 列 16:10 封面，分页） ----
    const float gridTop = 172.0f;
    const float gridBottom = uiH_ - 64.0f;
    const int cols = 4;
    const float gapX = 24.0f;
    const float gapY = 20.0f;
    const float cw = (uiW_ - gx * 2.0f - gapX * static_cast<float>(cols - 1)) / static_cast<float>(cols);
    const float ch = cw * 10.0f / 16.0f;
    const int rows = std::clamp(static_cast<int>((gridBottom - gridTop + gapY) / (ch + gapY)), 1, 6);
    const int perPage = cols * rows;
    const int total = static_cast<int>(list.size());
    const int pageCount = std::max(1, (total + perPage - 1) / perPage);
    localPage_ = std::clamp(localPage_, 0, pageCount - 1);
    const int startIdx = localPage_ * perPage;
    const int count = std::min(perPage, total - startIdx);

    if (total == 0) {
        Label(dc, L"还没有导入壁纸", D2D1::RectF(gx, gridTop + 56.0f, uiW_ - gx, gridTop + 92.0f), 16.0f, 600,
              ColInk(), DWRITE_TEXT_ALIGNMENT_CENTER);
        Label(dc, L"点击左上角「导入壁纸」选择图片（可多选），或在「在线壁纸」详情里点「导入到本地」；导入后出现在这里，点一下即可设为壁纸",
              D2D1::RectF(gx, gridTop + 100.0f, uiW_ - gx, gridTop + 132.0f), 12.5f, 400, ColMuted(),
              DWRITE_TEXT_ALIGNMENT_CENTER);
    } else {
        if (!cardClip_ || cardClipW_ != cw || cardClipH_ != ch) {
            cardClip_.Reset();
            if (ID2D1Factory1* factory = renderer_->d2dFactory()) {
                factory->CreateRoundedRectangleGeometry(
                    D2D1::RoundedRect(D2D1::RectF(0.0f, 0.0f, cw, ch), kRadius, kRadius), cardClip_.Put());
                cardClipW_ = cw;
                cardClipH_ = ch;
            }
        }
        for (int i = 0; i < count; ++i) {
            const int idx = startIdx + i;
            const std::wstring& path = list[static_cast<size_t>(idx)];
            const int col = i % cols;
            const int row = i / cols;
            const float x = gx + static_cast<float>(col) * (cw + gapX);
            const float y = gridTop + static_cast<float>(row) * (ch + gapY);
            const D2D1_RECT_F card = D2D1::RectF(x, y, x + cw, y + ch);
            const bool current = wp.source == L"local" && _wcsicmp(wp.path.c_str(), path.c_str()) == 0;

            // × 移除先入命中表：它在卡片右上角，命中优先于「设为壁纸」
            const D2D1_RECT_F del =
                D2D1::RectF(card.right - 36.0f, card.top + 8.0f, card.right - 8.0f, card.top + 36.0f);
            const int hDel = AddHot(del, ActRemoveLocal, idx, true);
            const int hCard = AddHot(card, ActApplyLocal, idx, true);

            FillRound(dc, card, kRadius, ColCard());
            if (EnsureLocalSprite(path)) {
                const auto it = localThumbs_.find(L"localthumb:" + LowerAscii(path));
                if (it != localThumbs_.end() && atlas_.Alive(it->second.sprite)) {
                    const AtlasSprite& sp = it->second.sprite;
                    const float bw = static_cast<float>(sp.w);
                    const float bh = static_cast<float>(sp.h);
                    float srcW = bw;
                    float srcH = bw * ch / cw;
                    if (srcH > bh) {
                        srcH = bh;
                        srcW = bh * cw / ch;
                    }
                    const D2D1_RECT_F src = D2D1::RectF((bw - srcW) * 0.5f, (bh - srcH) * 0.5f, (bw + srcW) * 0.5f,
                                                        (bh + srcH) * 0.5f);
                    if (cardClip_) {
                        const D2D1_LAYER_PARAMETERS1 layer = D2D1::LayerParameters1(
                            D2D1::InfiniteRect(), cardClip_.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                            D2D1::Matrix3x2F::Translation(x, y));
                        dc->PushLayer(layer, nullptr);
                        atlas_.Draw(dc, sp, card, 1.0f, &src);
                        dc->PopLayer();
                    } else {
                        atlas_.Draw(dc, sp, card, 1.0f, &src);
                    }
                }
            } else {
                Label(dc, localFailed_.count(LowerAscii(path)) ? L"无法预览" : L"加载中…", card, 11.0f, 400, ColMuted(),
                      DWRITE_TEXT_ALIGNMENT_CENTER);
            }

            if (current) {
                StrokeRound(dc, card, kRadius, ColGoldBright(), 2.0f);
                const D2D1_RECT_F badge =
                    D2D1::RectF(card.left + 8.0f, card.top + 8.0f, card.left + 52.0f, card.top + 30.0f);
                FillRound(dc, badge, 11.0f, Rgba(0.0f, 0.0f, 0.0f, 0.55f));
                Label(dc, L"当前", badge, 11.0f, 600, White(0.95f), DWRITE_TEXT_ALIGNMENT_CENTER);
            } else if (hCard == hovered_) {
                StrokeRound(dc, card, kRadius, ColGoldBright(), 1.5f);
            }

            // 悬停在卡片上时露出右上角移除按钮（悬停在按钮上变红）
            if (hCard == hovered_ || hDel == hovered_) {
                const float dcx = (del.left + del.right) * 0.5f;
                const float dcy = (del.top + del.bottom) * 0.5f;
                ComPtr<ID2D1SolidColorBrush> circle;
                if (SUCCEEDED(dc->CreateSolidColorBrush(
                        hDel == hovered_ ? Rgba(0.86f, 0.30f, 0.30f, 0.95f) : Rgba(0.0f, 0.0f, 0.0f, 0.62f),
                        circle.Put()))) {
                    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(dcx, dcy), 11.0f, 11.0f), circle.Get());
                }
                ComPtr<ID2D1SolidColorBrush> xb;
                if (SUCCEEDED(dc->CreateSolidColorBrush(White(0.96f), xb.Put()))) {
                    dc->DrawLine(D2D1::Point2F(dcx - 4.0f, dcy - 4.0f), D2D1::Point2F(dcx + 4.0f, dcy + 4.0f),
                                 xb.Get(), 1.6f);
                    dc->DrawLine(D2D1::Point2F(dcx + 4.0f, dcy - 4.0f), D2D1::Point2F(dcx - 4.0f, dcy + 4.0f),
                                 xb.Get(), 1.6f);
                }
            }
        }
    }

    // ---- 底部：状态行（左）+ 分页（右） ----
    float rightLimit = uiW_ - gx;
    if (pageCount > 1) {
        const float y = uiH_ - 46.0f;
        const float btnW = 76.0f;
        const D2D1_RECT_F next = D2D1::RectF(rightLimit - btnW, y, rightLimit, y + 28.0f);
        const bool canNext = localPage_ + 1 < pageCount;
        const int hNext = AddHot(next, ActLocalPageNext, 0, canNext);
        FillRound(dc, next, 14.0f, (hNext == hovered_ && canNext) ? White(0.13f) : White(0.06f));
        Label(dc, L"下一页", next, 12.0f, 400, canNext ? ColInk() : White(0.28f), DWRITE_TEXT_ALIGNMENT_CENTER);

        wchar_t pbuf[48]{};
        _snwprintf_s(pbuf, _countof(pbuf), _TRUNCATE, L"第 %d / %d 页", localPage_ + 1, pageCount);
        const D2D1_RECT_F pageText =
            D2D1::RectF(next.left - 8.0f - 96.0f, y, next.left - 8.0f, y + 28.0f);
        Label(dc, pbuf, pageText, 12.0f, 400, ColMuted(), DWRITE_TEXT_ALIGNMENT_CENTER);

        const D2D1_RECT_F prev =
            D2D1::RectF(pageText.left - 8.0f - btnW, y, pageText.left - 8.0f, y + 28.0f);
        const bool canPrev = localPage_ > 0;
        const int hPrev = AddHot(prev, ActLocalPagePrev, 0, canPrev);
        FillRound(dc, prev, 14.0f, (hPrev == hovered_ && canPrev) ? White(0.13f) : White(0.06f));
        Label(dc, L"上一页", prev, 12.0f, 400, canPrev ? ColInk() : White(0.28f), DWRITE_TEXT_ALIGNMENT_CENTER);
        rightLimit = prev.left - 16.0f;
    }

    std::wstring st = statusText_;
    bool err = statusError_;
    if (st.empty()) {
        if (total == 0) {
            st = L"导入的图片副本保存在 %LOCALAPPDATA%\\XianerShell\\wallpapers\\local";
        } else {
            wchar_t buf[128]{};
            _snwprintf_s(buf, _countof(buf), _TRUNCATE, L"已导入 %d 张 · 点击卡片设为壁纸，右上角 × 移除", total);
            st = buf;
        }
        err = false;
    }
    const D2D1_COLOR_F color =
        statusText_.empty() ? ColMuted() : (err ? ColErr() : Rgba(0.62f, 0.82f, 0.68f, 1.0f));
    Label(dc, st, D2D1::RectF(gx, uiH_ - 46.0f, rightLimit, uiH_ - 18.0f), 12.0f, 400, color,
          DWRITE_TEXT_ALIGNMENT_LEADING);
}

// ---------------------------------------------------------------------------
// 桌面美化视图：全部设置项
// ---------------------------------------------------------------------------

void PanelWindow::RenderToggle(ID2D1DeviceContext* dc, const D2D1_RECT_F& row, const std::wstring& title, bool on,
                               int action) {
    const int h = AddHot(row, action, 0, true);
    if (h == hovered_) FillRound(dc, row, 10.0f, White(0.05f));
    Label(dc, title, D2D1::RectF(row.left + 16.0f, row.top, row.right - 90.0f, row.bottom), 14.0f, 500, ColInk(),
          DWRITE_TEXT_ALIGNMENT_LEADING);
    const float cy = (row.top + row.bottom) * 0.5f;
    const D2D1_RECT_F track = D2D1::RectF(row.right - 64.0f, cy - 13.0f, row.right - 24.0f, cy + 13.0f);
    FillRound(dc, track, 13.0f, on ? ColGold() : White(0.18f));
    ComPtr<ID2D1SolidColorBrush> knob;
    if (SUCCEEDED(dc->CreateSolidColorBrush(White(on ? 1.0f : 0.85f), knob.Put()))) {
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(on ? track.right - 13.0f : track.left + 13.0f, cy), 7.5f, 7.5f),
                        knob.Get());
    }
}

void PanelWindow::RenderBeautify(ID2D1DeviceContext* dc) {
    const float L = 24.0f;
    const float R2 = uiW_ - 24.0f;

    // 顶部账号条横跨整行；下方左列是收窄的切换卡片，右列是当前卡片对应的设置
    RenderAccountBar(dc, L, R2, 84.0f);

    const float R1 = L + 252.0f;
    const float L2 = R1 + 18.0f;

    const wchar_t* const kCardTitles[6] = {L"Dock", L"灵动岛", L"任务栏", L"桌面图标", L"桌面组件", L"系统设置"};
    constexpr int kCardCount = 6;
    // 卡片右侧的内联开关：先登记热区（先于整张卡片，点开关不会切卡片）并画在卡片底色之上
    struct InlineToggle {
        float left = 0.0f;
        float right = 0.0f;
        const wchar_t* text = L"";
        bool on = false;
        int action = ActNone;
        int hot = -1;
    };
    InlineToggle rowToggles[2];
    int rowToggleCount = 0;
    auto addInlineToggle = [&](float rightEdge, float labelW, const wchar_t* text, bool on, int action) -> float {
        const float labelLeft = rightEdge - 36.0f - 6.0f - labelW;
        InlineToggle& t = rowToggles[rowToggleCount++];
        t.left = labelLeft;
        t.right = rightEdge;
        t.text = text;
        t.on = on;
        t.action = action;
        return labelLeft;
    };
    const float y0 = 156.0f;
    const float gap = 10.0f;
    // 单张卡片高度随窗口高度伸缩（比原来的 46 更高，范围 48..76）
    const float cardH =
        std::clamp((uiH_ - 56.0f - y0 - gap * static_cast<float>(kCardCount - 1)) / kCardCount, 48.0f, 76.0f);
    float y = y0;
    for (int i = 0; i < kCardCount; ++i) {
        const D2D1_RECT_F card = D2D1::RectF(L, y, R1, y + cardH);
        rowToggleCount = 0;
        if (i == 0) {
            addInlineToggle(card.right - 14.0f, 60.0f, L"显示 Dock", model_->dockVisible, ActToggleDock);
        } else if (i == 1) {
            addInlineToggle(card.right - 14.0f, 70.0f, L"显示灵动岛", model_->islandVisible, ActToggleIsland);
        } else if (i == 2) {
            addInlineToggle(card.right - 14.0f, 64.0f, L"隐藏任务栏", model_->dockHideTaskbar, ActToggleHideTaskbar);
        } else if (i == 3) {
            addInlineToggle(card.right - 14.0f, 54.0f, L"隐藏图标", model_->desktopIcons != L"show",
                            ActToggleDesktopIcons);
        }
        for (int k = 0; k < rowToggleCount; ++k) {
            const D2D1_RECT_F hit =
                D2D1::RectF(rowToggles[k].left - 4.0f, card.top + 4.0f, rowToggles[k].right, card.bottom - 4.0f);
            rowToggles[k].hot = AddHot(hit, rowToggles[k].action, 0, true);
        }
        const int h = AddHot(card, ActBeautifyTab, i, true);
        const bool sel = beautifyTab_ == i;
        FillRound(dc, card, 14.0f, sel ? White(0.10f) : (h == hovered_ ? White(0.06f) : White(0.032f)));
        if (sel) StrokeRound(dc, card, 14.0f, White(0.14f), 1.0f);
        Label(dc, kCardTitles[i], D2D1::RectF(card.left + 16.0f, card.top, card.left + 96.0f, card.bottom), 14.5f,
              sel ? 600 : 400, sel ? White(0.98f) : (h == hovered_ ? White(0.86f) : White(0.68f)),
              DWRITE_TEXT_ALIGNMENT_LEADING);
        const float cy = (card.top + card.bottom) * 0.5f;
        for (int k = 0; k < rowToggleCount; ++k) {
            const InlineToggle& t = rowToggles[k];
            const D2D1_RECT_F track = D2D1::RectF(t.right - 36.0f, cy - 10.0f, t.right, cy + 10.0f);
            FillRound(dc, track, 10.0f, t.on ? ColGold() : White(0.18f));
            ComPtr<ID2D1SolidColorBrush> knob;
            if (SUCCEEDED(dc->CreateSolidColorBrush(White(t.on ? 1.0f : 0.85f), knob.Put()))) {
                const float kx = t.on ? track.right - 10.0f : track.left + 10.0f;
                dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, cy), 6.5f, 6.5f), knob.Get());
            }
            Label(dc, t.text, D2D1::RectF(t.left, card.top, t.right - 42.0f, card.bottom), 12.0f, 500,
                  t.hot == hovered_ ? White(0.95f) : ColInk(), DWRITE_TEXT_ALIGNMENT_TRAILING);
        }
        y += cardH + gap;
    }

    // 右列：当前卡片对应的设置
    RenderBeautifyDetail(dc, L2, R2);

    // footer
    Label(dc, L"Xianer · xianer.vip 桌面端 · 设置实时保存到 %LOCALAPPDATA%\\XianerShell\\settings.json",
          D2D1::RectF(24.0f, uiH_ - 36.0f, uiW_ - 24.0f, uiH_ - 12.0f), 11.0f, 400, White(0.35f),
          DWRITE_TEXT_ALIGNMENT_LEADING);
}

void PanelWindow::RenderBeautifyDetail(ID2D1DeviceContext* dc, float x0, float x1) {
    const float L2 = x0;
    const float R2 = x1;
    const int tab = std::clamp(beautifyTab_, 0, 5);
    const wchar_t* const kTitles[6] = {L"Dock", L"灵动岛", L"任务栏", L"桌面图标", L"桌面组件", L"系统设置"};
    Label(dc, kTitles[tab], D2D1::RectF(L2 + 4.0f, 156.0f, R2, 156.0f + 18.0f), 12.0f, 600, ColMuted(),
          DWRITE_TEXT_ALIGNMENT_LEADING);

    // 每个桌面元素（Dock / 灵动岛）的外观设置：透明度滑杆 0..100 + 位置调整（横/纵，步进 8 逻辑 px，点数值归零）
    auto renderOpacityRow = [&](float rowX, float rowY, float rowW, int item, const SurfaceSettings& st) {
        Label(dc, L"透明度", D2D1::RectF(rowX + 16.0f, rowY, rowX + 76.0f, rowY + 30.0f), 12.0f, 400, ColMuted(),
              DWRITE_TEXT_ALIGNMENT_LEADING);
        const int pct = std::clamp(st.opacity, 0, 100);
        const float valueW = 48.0f;
        const float trackL = rowX + 86.0f;
        const float trackR = std::max(trackL + 80.0f, rowX + rowW - 8.0f - valueW - 12.0f);
        const float cy = rowY + 15.0f;
        // 记录轨道几何供拖动换算（同样只在美化页当前卡片渲染时有效）
        sliderTrack_[item] = D2D1::RectF(trackL, cy - 3.0f, trackR, cy + 3.0f);
        sliderTrackValid_[item] = true;
        // 命中区上下放宽，轨道左右略放宽，点击/拖动都走同一个动作
        const int h = AddHot(D2D1::RectF(trackL - 10.0f, cy - 14.0f, trackR + 10.0f, cy + 14.0f), ActOpacitySlider,
                             item, true);
        const D2D1_RECT_F track = D2D1::RectF(trackL, cy - 3.0f, trackR, cy + 3.0f);
        FillRound(dc, track, 3.0f, White(0.14f));
        const float knobX = trackL + (trackR - trackL) * (static_cast<float>(pct) / 100.0f);
        if (pct > 0) {
            FillRound(dc, D2D1::RectF(trackL, cy - 3.0f, std::max(trackL + 6.0f, knobX), cy + 3.0f), 3.0f,
                      ColGold());
        }
        ComPtr<ID2D1SolidColorBrush> knob;
        if (SUCCEEDED(dc->CreateSolidColorBrush(White(h == hovered_ ? 1.0f : 0.92f), knob.Put()))) {
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(knobX, cy), 8.0f, 8.0f), knob.Get());
        }
        const D2D1_RECT_F val = D2D1::RectF(rowX + rowW - 8.0f - valueW, rowY + 1.0f, rowX + rowW - 8.0f, rowY + 29.0f);
        FillRound(dc, val, 8.0f, h == hovered_ ? White(0.09f) : White(0.05f));
        wchar_t buf[16]{};
        swprintf_s(buf, L"%d%%", pct);
        Label(dc, buf, val, 11.5f, 500, ColInk(), DWRITE_TEXT_ALIGNMENT_CENTER);
    };
    auto renderOffsetRow = [&](float rowX, float rowY, float rowW, int item, const SurfaceSettings& st) {
        Label(dc, L"位置", D2D1::RectF(rowX + 16.0f, rowY, rowX + 76.0f, rowY + 30.0f), 12.0f, 400, ColMuted(),
              DWRITE_TEXT_ALIGNMENT_LEADING);
        float cx = rowX + 86.0f;
        const wchar_t* const axisNames[2] = {L"横向", L"纵向"};
        const int axisValues[2] = {st.offsetX, st.offsetY};
        for (int axis = 0; axis < 2; ++axis) {
            Label(dc, axisNames[axis], D2D1::RectF(cx, rowY, cx + 30.0f, rowY + 30.0f), 11.5f, 400, ColMuted(),
                  DWRITE_TEXT_ALIGNMENT_LEADING);
            cx += 30.0f;
            const D2D1_RECT_F minus = D2D1::RectF(cx, rowY + 1.0f, cx + 26.0f, rowY + 29.0f);
            int h = AddHot(minus, ActSurfaceStep, item * 100 + axis * 10 + 0, true);
            FillRound(dc, minus, 8.0f, h == hovered_ ? White(0.13f) : White(0.07f));
            Label(dc, L"−", minus, 13.0f, 500, ColInk(), DWRITE_TEXT_ALIGNMENT_CENTER);
            cx += 30.0f;
            const D2D1_RECT_F value = D2D1::RectF(cx, rowY + 1.0f, cx + 44.0f, rowY + 29.0f);
            h = AddHot(value, ActSurfaceReset, item, true);
            FillRound(dc, value, 8.0f, h == hovered_ ? White(0.10f) : White(0.03f));
            wchar_t buf[16]{};
            swprintf_s(buf, L"%d", axisValues[axis]);
            Label(dc, buf, value, 11.5f, 500, ColInk(), DWRITE_TEXT_ALIGNMENT_CENTER);
            cx += 48.0f;
            const D2D1_RECT_F plus = D2D1::RectF(cx, rowY + 1.0f, cx + 26.0f, rowY + 29.0f);
            h = AddHot(plus, ActSurfaceStep, item * 100 + axis * 10 + 1, true);
            FillRound(dc, plus, 8.0f, h == hovered_ ? White(0.13f) : White(0.07f));
            Label(dc, L"+", plus, 13.0f, 500, ColInk(), DWRITE_TEXT_ALIGNMENT_CENTER);
            cx += 40.0f;
        }
        (void)rowW;
    };
    // 分段选择行（任务栏隐藏方式 / 桌面图标隐藏方式）
    auto renderSegmentRow = [&](const wchar_t* title, float rowY, const wchar_t* const* opts, int count, int cur,
                                int action, int paramBase) {
        Label(dc, title, D2D1::RectF(L2 + 16.0f, rowY, L2 + 76.0f, rowY + 30.0f), 12.0f, 400, ColMuted(),
              DWRITE_TEXT_ALIGNMENT_LEADING);
        const float bx = L2 + 86.0f;
        const float bw = (R2 - 8.0f - bx - static_cast<float>(count - 1) * 6.0f) / static_cast<float>(count);
        for (int i = 0; i < count; ++i) {
            const D2D1_RECT_F chip =
                D2D1::RectF(bx + i * (bw + 6.0f), rowY + 1.0f, bx + i * (bw + 6.0f) + bw, rowY + 29.0f);
            const int h = AddHot(chip, action, paramBase + i, true);
            const bool sel = i == cur;
            FillRound(dc, chip, 14.0f, sel ? White(0.14f) : (h == hovered_ ? White(0.10f) : White(0.05f)));
            Label(dc, opts[i], chip, 12.0f, sel ? 600 : 400, sel ? White(0.95f) : ColInk(),
                  DWRITE_TEXT_ALIGNMENT_CENTER);
        }
    };

    float y = 182.0f;
    if (tab == 0) {  // Dock
        RenderToggle(dc, D2D1::RectF(L2, y, R2, y + 48.0f), L"浮动显示", model_->dockFloating, ActToggleDockFloating);
        y += 48.0f;
        Label(dc, L"浮动显示：Dock 浮在窗口上方、不占用屏幕空间，最大化的窗口可以延伸到屏幕底部。",
              D2D1::RectF(L2 + 4.0f, y, R2 - 4.0f, y + 30.0f), 11.5f, 400, White(0.45f),
              DWRITE_TEXT_ALIGNMENT_LEADING, true);
        y += 36.0f;
        RenderToggle(dc, D2D1::RectF(L2, y, R2, y + 48.0f), L"托盘区镜像", model_->dockTray, ActToggleDockTray);
        y += 56.0f;
        renderOpacityRow(L2, y, R2 - L2, kSurfaceItemDock, model_->dockSurface);
        y += 36.0f;
        renderOffsetRow(L2, y, R2 - L2, kSurfaceItemDock, model_->dockSurface);
        y += 48.0f;
        // 固定应用已改为拖到 Dock 上固定（右键 Dock 项可移除）
        Label(dc, L"固定应用：把应用或快捷方式拖到 Dock 上即可固定；在 Dock 项上右键可移除。",
              D2D1::RectF(L2 + 4.0f, y, R2 - 4.0f, y + 44.0f), 11.5f, 400, White(0.45f),
              DWRITE_TEXT_ALIGNMENT_LEADING, true);
    } else if (tab == 1) {  // 灵动岛
        renderOpacityRow(L2, y, R2 - L2, kSurfaceItemIsland, model_->islandSurface);
        y += 36.0f;
        renderOffsetRow(L2, y, R2 - L2, kSurfaceItemIsland, model_->islandSurface);
    } else if (tab == 2) {  // 任务栏
        const wchar_t* const kHideModes[2] = {L"自动隐藏", L"完全隐藏"};
        const int curMode = model_->taskbarHideMode == L"auto" ? 0 : 1;
        renderSegmentRow(L"隐藏方式", y, kHideModes, 2, curMode, ActSetTaskbarHideMode, 0);
        y += 44.0f;
        Label(dc, L"隐藏方式在「隐藏任务栏」开启后生效（任务栏卡片右侧开关）。自动隐藏：鼠标移到屏幕边缘时系统任务栏滑出；完全隐藏：系统任务栏彻底隐藏，由 Dock 代替。",
              D2D1::RectF(L2 + 4.0f, y, R2 - 4.0f, y + 48.0f), 11.5f, 400, White(0.45f),
              DWRITE_TEXT_ALIGNMENT_LEADING, true);
    } else if (tab == 3) {  // 桌面图标
        // 隐藏方式只保留「双击隐藏 / 完全隐藏」；开关关闭即显示（不再单独提供「显示」档）
        const wchar_t* const kIconModes[2] = {L"双击隐藏", L"完全隐藏"};
        int curIcon = -1;
        if (model_->desktopIcons == L"doubleclick") {
            curIcon = 0;
        } else if (model_->desktopIcons == L"hidden") {
            curIcon = 1;
        }
        renderSegmentRow(L"隐藏方式", y, kIconModes, 2, curIcon, ActSetDesktopIcons, 1);
        y += 44.0f;
        Label(dc, L"开关（桌面图标卡片右侧「隐藏图标」）关闭时显示桌面图标；开启后按隐藏方式生效：双击隐藏在桌面空白处双击即可隐藏或恢复；完全隐藏则始终不显示。",
              D2D1::RectF(L2 + 4.0f, y, R2 - 4.0f, y + 48.0f), 11.5f, 400, White(0.45f),
              DWRITE_TEXT_ALIGNMENT_LEADING, true);
    } else if (tab == 4) {  // 桌面组件
        RenderToggle(dc, D2D1::RectF(L2, y, R2, y + 48.0f), L"音频频谱",
                     model_->spectrumWidget, ActToggleSpectrumWidget);
        y += 48.0f;
        Label(dc, L"音频频谱：实时音频频谱桌面组件（86 根彩虹渐变柱 + 暗缝格纹 + 倒影），默认透明背景；在桌面上按住拖动可移动、滚轮放大缩小、右下角拖动缩放、右键菜单可重置或隐藏。",
              D2D1::RectF(L2 + 4.0f, y, R2 - 4.0f, y + 44.0f), 11.5f, 400, White(0.45f),
              DWRITE_TEXT_ALIGNMENT_LEADING, true);
        y += 52.0f;
        // 尺寸（与位置行同款 − 值 + 控件，点数值归 100%）
        Label(dc, L"尺寸", D2D1::RectF(L2 + 16.0f, y, L2 + 76.0f, y + 30.0f), 12.0f, 400, ColMuted(),
              DWRITE_TEXT_ALIGNMENT_LEADING);
        {
            float cx = L2 + 86.0f;
            const D2D1_RECT_F minus = D2D1::RectF(cx, y + 1.0f, cx + 26.0f, y + 29.0f);
            int h = AddHot(minus, ActSpectrumScaleStep, 0, true);
            FillRound(dc, minus, 8.0f, h == hovered_ ? White(0.13f) : White(0.07f));
            Label(dc, L"−", minus, 13.0f, 500, ColInk(), DWRITE_TEXT_ALIGNMENT_CENTER);
            cx += 30.0f;
            const D2D1_RECT_F value = D2D1::RectF(cx, y + 1.0f, cx + 60.0f, y + 29.0f);
            h = AddHot(value, ActSpectrumScaleReset, 0, true);
            FillRound(dc, value, 8.0f, h == hovered_ ? White(0.10f) : White(0.03f));
            wchar_t buf[16]{};
            swprintf_s(buf, L"%d%%", std::clamp(model_->spectrum.scale, kSpectrumScaleMin, kSpectrumScaleMax));
            Label(dc, buf, value, 11.5f, 500, ColInk(), DWRITE_TEXT_ALIGNMENT_CENTER);
            cx += 64.0f;
            const D2D1_RECT_F plus = D2D1::RectF(cx, y + 1.0f, cx + 26.0f, y + 29.0f);
            h = AddHot(plus, ActSpectrumScaleStep, 1, true);
            FillRound(dc, plus, 8.0f, h == hovered_ ? White(0.13f) : White(0.07f));
            Label(dc, L"+", plus, 13.0f, 500, ColInk(), DWRITE_TEXT_ALIGNMENT_CENTER);
        }
        y += 40.0f;
        const SurfaceSettings specStyle{model_->spectrum.opacity, model_->spectrum.offsetX, model_->spectrum.offsetY};
        renderOpacityRow(L2, y, R2 - L2, kSurfaceItemSpectrum, specStyle);
        y += 36.0f;
        renderOffsetRow(L2, y, R2 - L2, kSurfaceItemSpectrum, specStyle);
        y += 40.0f;
        Label(dc, L"透明度 0% 为完全透明（只显示频谱与倒影，默认）；位置为相对默认位置（灵动岛下方居中）的偏移。",
              D2D1::RectF(L2 + 4.0f, y, R2 - 4.0f, y + 30.0f), 11.5f, 400, White(0.45f),
              DWRITE_TEXT_ALIGNMENT_LEADING, true);
    } else {  // 系统设置
        RenderToggle(dc, D2D1::RectF(L2, y, R2, y + 48.0f), L"开机自启",
                     IsAutoStartEnabled(CurrentExePath()), ActToggleAutoStart);
    }
}

void PanelWindow::RenderAccountBar(ID2D1DeviceContext* dc, float x0, float x1, float y) {
    if (!model_) return;
    const AccountSettings& acc = model_->account;
    const D2D1_RECT_F row = D2D1::RectF(x0, y, x1, y + 56.0f);
    FillRound(dc, row, kRadius, ColCard());

    std::wstring label;
    D2D1_COLOR_F labelColor = ColInk();
    int action = ActNone;
    std::wstring button;
    bool primary = false;

    if (loginStage_ == LoginStage::Waiting) {
        const long long remain = std::max<long long>(0, loginDeadline_ - NowUnixSec());
        label = L"在浏览器中输入代码 " + deviceLogin_.userCode + L" 完成登录（" +
                std::to_wstring((remain + 59) / 60) + L" 分钟内有效）";
        labelColor = ColGoldBright();
        action = ActTopLogin;  // 点击按钮 = 取消
        button = L"取消";
    } else if (loginStage_ == LoginStage::Requesting) {
        label = L"正在获取登录代码…";
        labelColor = ColMuted();
        action = ActTopLogin;
        button = L"取消";
    } else if (acc.linked) {
        if (!accountNotice_.empty()) {
            label = accountNotice_;
            labelColor = accountNoticeError_ ? ColErr() : ColMuted();
        } else {
            const bool vipOn = IsAccountVip(acc.vipLevel, acc.vipExpire, NowUnixSec());
            std::wstring vip = L" · 普通用户";
            if (vipOn) {
                const wchar_t* tag = acc.vipLevel >= 2 ? L"SVIP" : L"VIP";
                vip = acc.vipExpire == 0 ? std::wstring(L" · ") + tag + L" 永久"
                                         : std::wstring(L" · ") + tag + L" 至 " + FormatDate(acc.vipExpire);
            }
            label = L"xianer.vip：" + (acc.name.empty() ? L"已登录" : acc.name) + vip;
        }
        action = ActLogout;
        button = L"退出登录";
    } else {
        label = accountNotice_.empty() ? L"未登录 · 登录后可同步 xianer.vip 会员权益" : accountNotice_;
        labelColor = accountNoticeError_ && !accountNotice_.empty() ? ColErr() : ColMuted();
        action = ActTopLogin;
        button = L"登录";
        primary = true;
    }

    Label(dc, label, D2D1::RectF(x0 + 16.0f, y, x1 - 152.0f, y + 56.0f), 13.0f, 500, labelColor,
          DWRITE_TEXT_ALIGNMENT_LEADING);
    const D2D1_RECT_F btn = D2D1::RectF(x1 - 140.0f, y + 10.0f, x1 - 14.0f, y + 46.0f);
    const int h = AddHot(btn, action, 0, action != ActNone);
    if (primary) {
        FillRound(dc, btn, 12.0f, h == hovered_ ? ColGoldBright() : ColGold());
    } else {
        FillRound(dc, btn, 12.0f, h == hovered_ ? White(0.13f) : White(0.07f));
    }
    Label(dc, button, btn, 12.0f, 500, primary ? White(0.98f) : ColInk(), DWRITE_TEXT_ALIGNMENT_CENTER);
}

// ---------------------------------------------------------------------------
// 交互
// ---------------------------------------------------------------------------

void PanelWindow::Execute(int action, int param) {
    // 命中区在下一次 Render 时会重建，旧的悬停下标不再有效：先清空，
    // 避免切换视图后同一个下标落到新视图的另一个控件上出现错位高亮。
    hovered_ = -1;
    switch (action) {
        case ActClose:
            Hide();
            break;
        case ActMinimize:
            // 最小化 = 收进托盘（隐藏窗口，不产生最小化残影/黑条）；点击托盘图标或桌面快捷方式恢复
            Hide();
            log::Line(L"Panel: minimized to hidden tray");
            break;
        case ActToggleMax:
            if (hwnd_) {
                if (IsZoomed(hwnd_)) {
                    ShowWindow(hwnd_, SW_RESTORE);
                } else {
                    ShowWindow(hwnd_, SW_MAXIMIZE);
                }
            }
            break;
        case ActNavHome:
            ShowView(View::Home);
            break;
        case ActNavOnline:
            ShowView(View::Online);
            break;
        case ActNavLocal:
            ShowView(View::Local);
            break;
        case ActNavBeautify:
            ShowView(View::Beautify);
            break;
        case ActSearchSubmit:
            if (edit_) SetFocus(edit_);
            SubmitSearch();
            break;
        case ActSearchClear:
            ClearSearch();
            break;
        case ActTopLogin:
            if (model_->account.linked) {
                ShowView(View::Beautify);
            } else if (loginStage_ != LoginStage::Idle) {
                CancelLoginFlow(true);
                Render();
            } else {
                StartLoginFlow();
            }
            break;
        case ActPrevPage:
            if (page_.page > 1 && !pageLoading_) LoadPage(page_.page - 1);
            break;
        case ActNextPage:
            if (page_.page < page_.pages && !pageLoading_) LoadPage(page_.page + 1);
            break;
        case ActReload:
            LoadPage(std::max(1, requestedPage_));
            break;
        case ActPickCard:
            PickCard(param);
            break;
        case ActDetailClose:
            if (detailOpen_) CloseDetail();
            break;
        case ActApplyDetail:
            ApplyDetail();
            break;
        case ActDownloadDetail:
            DownloadDetail();
            break;
        case ActImportDetail:
            ImportDetail();
            break;
        case ActApplyHero:
            ApplyHero();
            break;
        case ActHeroPrev: {
            const int n = static_cast<int>(page_.items.size());
            if (n >= 2) {
                heroIndex_ = (heroIndex_ - 1 + n) % n;
                Render();
            }
            break;
        }
        case ActHeroNext:
            AdvanceHero();
            break;
        case ActHeroDot:
            if (param >= 0 && param < static_cast<int>(page_.items.size())) {
                heroIndex_ = param;
                Render();
            }
            break;
        case ActPickLocal:
            if (actions_.pickLocalWallpaper) actions_.pickLocalWallpaper();
            break;
        case ActApplyLocal: {
            const auto& list = model_->wallpaper.localList;
            if (param >= 0 && param < static_cast<int>(list.size()) && actions_.applyLocalWallpaper) {
                statusText_.clear();  // 反馈由「当前」角标与托盘通知给出
                statusError_ = false;
                actions_.applyLocalWallpaper(list[static_cast<size_t>(param)]);
            }
            break;
        }
        case ActRemoveLocal: {
            const auto& list = model_->wallpaper.localList;
            if (param >= 0 && param < static_cast<int>(list.size()) && actions_.removeLocalWallpaper) {
                statusText_.clear();
                statusError_ = false;
                actions_.removeLocalWallpaper(list[static_cast<size_t>(param)]);
            }
            break;
        }
        case ActToggleRotate:
            if (actions_.setLocalRotate) {
                statusText_.clear();
                statusError_ = false;
                actions_.setLocalRotate(!model_->wallpaper.rotate, model_->wallpaper.rotateMinutes);
            }
            break;
        case ActSetRotateMinutes:
            if (actions_.setLocalRotate) {
                statusText_.clear();
                statusError_ = false;
                actions_.setLocalRotate(true, param);
            }
            break;
        case ActLocalPagePrev:
            if (localPage_ > 0) {
                --localPage_;
                Render();
            }
            break;
        case ActLocalPageNext:
            ++localPage_;
            Render();
            break;
        case ActSetFit:
            if (param >= 0 && param < WallpaperFitCount() && actions_.setWallpaperFit) {
                actions_.setWallpaperFit(WallpaperFitAt(param));
            }
            break;
        case ActBeautifyTab:
            beautifyTab_ = std::clamp(param, 0, 5);
            Render();
            break;
        case ActToggleDock:
            if (actions_.setDockVisible) actions_.setDockVisible(!model_->dockVisible);
            break;
        case ActToggleDockFloating:
            if (actions_.setDockFloating) actions_.setDockFloating(!model_->dockFloating);
            break;
        case ActToggleHideTaskbar:
            if (actions_.setHideTaskbar) actions_.setHideTaskbar(!model_->dockHideTaskbar);
            break;
        case ActSetTaskbarHideMode:
            if (actions_.setTaskbarHideMode) actions_.setTaskbarHideMode(param == 0);
            break;
        case ActSetDesktopIcons:
            if (param >= 1 && param <= 2 && actions_.setDesktopIcons) actions_.setDesktopIcons(param);
            break;
        case ActToggleDesktopIcons:
            if (actions_.setDesktopIcons) {
                // 关闭 = 显示；开启 = 隐藏（默认完全隐藏，可在右侧改为双击隐藏）
                actions_.setDesktopIcons(model_->desktopIcons == L"show" ? 2 : 0);
            }
            break;
        case ActToggleDockTray:
            if (actions_.setDockTrayVisible) actions_.setDockTrayVisible(!model_->dockTray);
            break;
        case ActToggleIsland:
            if (actions_.setIslandVisible) actions_.setIslandVisible(!model_->islandVisible);
            break;
        case ActToggleSpectrumWidget:
            if (actions_.setSpectrumWidget) actions_.setSpectrumWidget(!model_->spectrumWidget);
            break;
        case ActSpectrumScaleStep: {
            SpectrumWidgetSettings st = model_->spectrum;
            const int next = std::clamp(st.scale + (param ? 10 : -10), kSpectrumScaleMin, kSpectrumScaleMax);
            if (next == st.scale) break;
            st.scale = next;
            if (actions_.setSpectrumWidgetStyle) actions_.setSpectrumWidgetStyle(st);
            break;
        }
        case ActSpectrumScaleReset: {
            SpectrumWidgetSettings st = model_->spectrum;
            if (st.scale == 100) break;
            st.scale = 100;
            if (actions_.setSpectrumWidgetStyle) actions_.setSpectrumWidgetStyle(st);
            break;
        }
        case ActOpacitySlider:
            // 透明度滑杆的点击/拖动在鼠标消息里按坐标实时处理
            break;
        case ActSurfaceStep: {
            const int item = param / 100;
            const int axis = (param / 10) % 10;
            const int dir = param % 10;  // 0 = 减一步 / 1 = 加一步
            if (item < 0 || item > kSurfaceItemSpectrum || axis > 1) break;
            SurfaceSettings st = GetSurfaceStyle(item);
            int& v = axis == 0 ? st.offsetX : st.offsetY;
            v = std::max(-kOffsetLimit, std::min(kOffsetLimit, v + (dir ? kOffsetStep : -kOffsetStep)));
            ApplySurfaceStyle(item, st);
            break;
        }
        case ActSurfaceReset: {
            if (param < 0 || param > kSurfaceItemSpectrum) break;
            SurfaceSettings st = GetSurfaceStyle(param);
            if (st.offsetX == 0 && st.offsetY == 0) break;
            st.offsetX = 0;
            st.offsetY = 0;
            ApplySurfaceStyle(param, st);
            break;
        }
        case ActToggleAutoStart: {
            const std::wstring exe = CurrentExePath();
            const bool want = !IsAutoStartEnabled(exe);
            const bool ok = SetAutoStartEnabled(want, exe);
            log::Line(L"AutoStart: %ls -> %ls", want ? L"enable" : L"disable", ok ? L"ok" : L"failed");
            Render();
            break;
        }
        case ActLogout:
            SubmitLogout();
            break;
        default:
            break;
    }
}

SurfaceSettings PanelWindow::GetSurfaceStyle(int item) const {
    if (!model_) return {};
    if (item == kSurfaceItemDock) return model_->dockSurface;
    if (item == kSurfaceItemIsland) return model_->islandSurface;
    return SurfaceSettings{model_->spectrum.opacity, model_->spectrum.offsetX, model_->spectrum.offsetY};
}

void PanelWindow::ApplySurfaceStyle(int item, const SurfaceSettings& st) {
    if (!model_) return;
    if (item == kSurfaceItemDock) {
        if (actions_.setDockSurface) actions_.setDockSurface(st);
    } else if (item == kSurfaceItemIsland) {
        if (actions_.setIslandSurface) actions_.setIslandSurface(st);
    } else if (item == kSurfaceItemSpectrum) {
        SpectrumWidgetSettings sw = model_->spectrum;
        sw.opacity = st.opacity;
        sw.offsetX = st.offsetX;
        sw.offsetY = st.offsetY;
        if (actions_.setSpectrumWidgetStyle) actions_.setSpectrumWidgetStyle(sw);
    }
}

void PanelWindow::ApplyOpacitySlider(int item, float lx) {
    if (!model_ || item < 0 || item > kSurfaceItemSpectrum || !sliderTrackValid_[item]) return;
    const D2D1_RECT_F& track = sliderTrack_[item];
    if (track.right <= track.left) return;
    const float frac = std::clamp((lx - track.left) / (track.right - track.left), 0.0f, 1.0f);
    const int pct = static_cast<int>(std::lround(frac * 100.0f));
    SurfaceSettings st = GetSurfaceStyle(item);
    if (st.opacity == pct) return;
    st.opacity = pct;
    ApplySurfaceStyle(item, st);
}

LRESULT CALLBACK PanelWindow::EditProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<PanelWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self && self->editOrigProc_) {
        if (msg == WM_KEYDOWN && wp == VK_RETURN) {
            self->SubmitSearch();  // 回车提交搜索
            return 0;
        }
        if (msg == WM_CHAR && (wp == L'\r' || wp == L'\n')) return 0;  // 吞掉单行 EDIT 的回车提示音
        if (msg == WM_KEYDOWN && wp == VK_ESCAPE) {
            self->Hide();
            return 0;
        }
        const LRESULT r = CallWindowProcW(self->editOrigProc_, hwnd, msg, wp, lp);
        // EDIT 是真实的输入窗口（负责键盘与输入法），但画面上的文字由面板自己绘制：内容变了就补一帧
        if (msg == WM_CHAR || msg == WM_KEYDOWN || msg == WM_SETTEXT || msg == WM_PASTE || msg == WM_CUT ||
            msg == WM_CLEAR) {
            if (self->visible_ && self->renderer_) self->Render();
        }
        return r;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK PanelWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    PanelWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<PanelWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<PanelWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->Dispatch(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT PanelWindow::Dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case kMsgWorker:
            OnWorkerResults();
            return 0;
        case WM_TIMER:
            if (wp == kTimerLogin) {
                OnLoginTimer();
                return 0;
            }
            if (wp == kTimerHero) {
                if (hwnd_ && IsIconic(hwnd_)) return 0;  // 最小化时暂停轮播
                AdvanceHero();
                return 0;
            }
            break;
        case WM_NCCALCSIZE:
            if (wp) return 0;  // 移除标准边框：客户区 = 整个窗口
            break;
        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
            const float s = DpiScale();
            mmi->ptMinTrackSize = POINT{static_cast<LONG>(std::lround(kMinUiW * s)),
                                        static_cast<LONG>(std::lround(kMinUiH * s))};
            return 0;
        }
        case WM_SIZING:
            userSized_ = true;  // 用户拖边缩放：保留该尺寸
            break;
        case WM_SYSCOMMAND:
            // 任务栏按钮点击 / Alt+Space 最小化 / Win+Down：同样收进托盘，不再缩成左下角黑条
            if ((wp & 0xFFF0) == SC_MINIMIZE) {
                Hide();
                log::Line(L"Panel: minimized to hidden tray");
                return 0;
            }
            break;
        case WM_SIZE: {
            const int cw = LOWORD(lp);
            const int ch = HIWORD(lp);
            if (wp == SIZE_MAXIMIZED) userSized_ = true;
            if (wp != SIZE_MINIMIZED && cw > 0 && ch > 0 && renderer_ &&
                (cw != lastClientW_ || ch != lastClientH_)) {
                lastClientW_ = cw;
                lastClientH_ = ch;
                const float s = DpiScale();
                uiW_ = std::max(kMinUiW, static_cast<float>(cw) / s);
                uiH_ = std::max(kMinUiH, static_cast<float>(ch) / s);
                if (RecreateSurface()) Render();
            }
            return 0;
        }
        case WM_CTLCOLOREDIT: {
            HDC hdc = reinterpret_cast<HDC>(wp);
            SetTextColor(hdc, RGB(0xf0, 0xf0, 0xf4));
            SetBkColor(hdc, RGB(0x18, 0x18, 0x1f));
            if (!editBrush_) editBrush_ = CreateSolidBrush(RGB(0x18, 0x18, 0x1f));
            return reinterpret_cast<LRESULT>(editBrush_);
        }
        case WM_MOUSEMOVE: {
            if (!trackingMouse_) {
                TRACKMOUSEEVENT tme{};
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                TrackMouseEvent(&tme);
                trackingMouse_ = true;
            }
            const float s = DpiScale();
            const float lx = static_cast<float>(GET_X_LPARAM(lp)) / s;
            const float ly = static_cast<float>(GET_Y_LPARAM(lp)) / s;
            if (sliderDragItem_ >= 0) {
                ApplyOpacitySlider(sliderDragItem_, lx);  // 拖动滑杆：实时跟随
                return 0;
            }
            Hot hot;
            const int found = HitTest(lx, ly, hot);
            if (found != hovered_) {
                hovered_ = found;
                Render();
            }
            return 0;
        }
        case WM_LBUTTONDOWN: {
            const float s = DpiScale();
            const float lx = static_cast<float>(GET_X_LPARAM(lp)) / s;
            const float ly = static_cast<float>(GET_Y_LPARAM(lp)) / s;
            Hot hot;
            if (HitTest(lx, ly, hot) >= 0 && hot.action == ActOpacitySlider) {
                sliderDragItem_ = hot.param;
                SetCapture(hwnd);
                ApplyOpacitySlider(sliderDragItem_, lx);
            }
            return 0;
        }
        case WM_CAPTURECHANGED:
            sliderDragItem_ = -1;
            return 0;
        case WM_MOUSELEAVE:
            trackingMouse_ = false;
            if (sliderDragItem_ < 0 && hovered_ != -1) {
                hovered_ = -1;
                Render();
            }
            return 0;
        case WM_LBUTTONUP: {
            const float s = DpiScale();
            const float lx = static_cast<float>(GET_X_LPARAM(lp)) / s;
            const float ly = static_cast<float>(GET_Y_LPARAM(lp)) / s;
            if (sliderDragItem_ >= 0) {
                ApplyOpacitySlider(sliderDragItem_, lx);
                sliderDragItem_ = -1;
                if (GetCapture() == hwnd) ReleaseCapture();
                return 0;
            }
            Hot hot;
            if (HitTest(lx, ly, hot) >= 0) Execute(hot.action, hot.param);
            return 0;
        }
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) {
                if (hovered_ >= 0) {
                    SetCursor(LoadCursorW(nullptr, IDC_HAND));
                    return TRUE;
                }
            }
            break;
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) {
                if (detailOpen_) {
                    CloseDetail();
                } else {
                    Hide();
                }
                return 0;
            }
            break;
        case WM_MOUSEACTIVATE:
            return MA_ACTIVATE;
        case WM_NCHITTEST: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd, &pt);
            const float s = DpiScale();
            const float lx = static_cast<float>(pt.x) / s;
            const float ly = static_cast<float>(pt.y) / s;
            RECT rcClient{};
            GetClientRect(hwnd, &rcClient);
            const float cw = static_cast<float>(rcClient.right) / s;
            const float chh = static_cast<float>(rcClient.bottom) / s;
            if (!IsZoomed(hwnd)) {
                // 边缘 6 逻辑 px 的缩放热区
                const float e = 6.0f;
                const bool left = lx < e;
                const bool right = lx > cw - e;
                const bool top = ly < e;
                const bool bottom = ly > chh - e;
                if (top && left) return HTTOPLEFT;
                if (top && right) return HTTOPRIGHT;
                if (bottom && left) return HTBOTTOMLEFT;
                if (bottom && right) return HTBOTTOMRIGHT;
                if (left) return HTLEFT;
                if (right) return HTRIGHT;
                if (top) return HTTOP;
                if (bottom) return HTBOTTOM;
            }
            Hot hot;
            if (HitTest(lx, ly, hot) >= 0) return HTCLIENT;  // 命中任何控件都不当标题栏
            if (ly >= 0.0f && ly < kTopBar) return HTCAPTION; // 顶栏空白区可拖动
            return HTCLIENT;
        }
        case WM_NCLBUTTONDBLCLK:
            if (wp == HTCAPTION) {
                // 双击标题栏：最大化 / 还原
                if (IsZoomed(hwnd)) {
                    ShowWindow(hwnd, SW_RESTORE);
                } else {
                    ShowWindow(hwnd, SW_MAXIMIZE);
                }
                return 0;
            }
            break;
        case WM_DPICHANGED:
            if (visible_ && renderer_) {
                ApplyDpiChange(HIWORD(wp) ? HIWORD(wp) : LOWORD(wp), reinterpret_cast<const RECT*>(lp));
            }
            return 0;
        case WM_DISPLAYCHANGE:
            HandleDisplayChange();
            return 0;
        case WM_CLOSE:
            Hide();
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------------------------------------------------------------------------
// 在线壁纸库：数据加载与后台线程
// ---------------------------------------------------------------------------

std::wstring PanelWindow::OnlineListIdentity() const {
    std::wstring id = searchActive_ ? L"o|1|" : L"o|0|";
    if (searchActive_) id += searchQuery_;
    id += L"|";
    id += std::to_wstring(sortIndex_);
    return id;
}

std::wstring PanelWindow::OnlineListKey(int page, int capacity) const {
    return OnlineListIdentity() + L"|" + std::to_wstring(page) + L"|" + std::to_wstring(capacity);
}

void PanelWindow::CacheCurrentList() {
    if (pageLoading_ || !libraryError_.empty() || page_.items.empty()) return;
    if (dataMode_ == 1) {
        homePage_ = page_;
        homeCached_ = true;
        homeHeroIndex_ = heroIndex_;
    } else if (dataMode_ == 2 && !pageKey_.empty()) {
        onlinePage_ = page_;
        onlineKey_ = pageKey_;
    }
}

void PanelWindow::RebuildCardSpritesFromThumbs() {
    const size_t n = page_.items.size();
    cardSprites_.assign(n, AtlasSprite{});
    for (size_t i = 0; i < n; ++i) {
        auto it = thumbs_.find(page_.items[i].id);
        if (it != thumbs_.end() && atlas_.Alive(it->second.sprite)) {
            it->second.lastUse = ++useClock_;
            cardSprites_[i] = it->second.sprite;
        }
    }
}

void PanelWindow::PushPageJob(int page, bool home, int capacity) {
    WorkerJob job;
    job.kind = JobKind::FetchPage;
    job.gen = pageGen_;
    job.url = BuildLibraryUrl(LibraryBaseUrl(), page, capacity, kSortIds[sortIndex_],
                              home ? std::wstring() : (searchActive_ ? searchQuery_ : std::wstring()), home);
    PushJob(std::move(job));
}

void PanelWindow::LoadPage(int page) {
    // 首页轮播只有一页（后台配置的 12 张）；在线壁纸按网格分页
    const bool home = (view_ == View::Home);
    if (home || page < 1) page = 1;
    const int capacity = DesiredPageCapacity();
    const int wantMode = home ? 1 : 2;
    const std::wstring identity = home ? L"home" : OnlineListIdentity();
    // 换列表（首页 ↔ 在线壁纸 / 换搜索词）先清掉上一份数据，避免用旧列表先画一帧再替换（闪屏）；
    // 同列表内翻页/刷新保留旧内容直到新数据到达。
    const bool listChanged = dataMode_ != wantMode || identity != listIdentity_;
    CacheCurrentList();
    listIdentity_ = identity;
    requestedPage_ = page;
    ++pageGen_;
    if (detailOpen_) {
        detailOpen_ = false;
        detailIndex_ = -1;
        detailId_ = 0;
        detailDl4k_.clear();
        detailNotice_.clear();
        detailNoticeErr_ = false;
        detailBusy_ = 0;
    }
    pageLoading_ = true;
    libraryError_.clear();
    statusText_.clear();
    statusError_ = false;
    heroIndex_ = 0;
    pageCapacity_ = capacity;
    dataMode_ = wantMode;
    pageKey_ = home ? L"home" : OnlineListKey(page, capacity);
    if (listChanged) {
        page_ = LibraryPage{};
        cardSprites_.clear();
    }

    // 丢弃尚未开始的旧缩略图/翻页请求（进行中的下载保留）
    {
        std::lock_guard lk(workerMutex_);
        jobs_.erase(std::remove_if(jobs_.begin(), jobs_.end(),
                                   [](const WorkerJob& j) {
                                       return j.kind != JobKind::DownloadFull && j.kind != JobKind::FetchHero &&
                                              j.kind != JobKind::ImportWallpaper;
                                   }),
                    jobs_.end());
    }

    PushPageJob(page, home, capacity);
    UpdateHeroTimer();
    Render();
}

void PanelWindow::PickCard(int index) {
    // 点击卡片：打开详情弹层（不直接下载/设为壁纸）
    if (pageLoading_ || !libraryError_.empty()) return;
    if (index < 0 || index >= static_cast<int>(page_.items.size())) return;
    const OnlineWallpaper& w = page_.items[static_cast<size_t>(index)];
    detailOpen_ = true;
    detailIndex_ = index;
    detailId_ = w.id;
    detailTitle_ = w.title;
    detailFullUrl_ = w.fullUrl;
    detailDl4k_ = w.dl4kUrl;
    detailW_ = w.width;
    detailH_ = w.height;
    detailBusy_ = 0;
    detailNotice_.clear();
    detailNoticeErr_ = false;
    statusText_.clear();
    statusError_ = false;
    Render();
}

void PanelWindow::CloseDetail() {
    detailOpen_ = false;
    detailIndex_ = -1;
    detailId_ = 0;
    detailDl4k_.clear();
    detailNotice_.clear();
    detailNoticeErr_ = false;
    detailBusy_ = 0;
    Render();
}

void PanelWindow::ApplyDetail() {
    if (!detailOpen_ || detailBusy_ != 0 || detailId_ == 0) return;
    const std::wstring label = detailTitle_.empty() ? (L"#" + std::to_wstring(detailId_)) : detailTitle_;
    // 原图已经下载过（预览/轮播预取）：直接应用，不用再下
    const auto it = heroPaths_.find(detailId_);
    if (it != heroPaths_.end() && FileNonEmpty(it->second)) {
        detailNotice_ = L"正在设置壁纸：" + label;
        detailNoticeErr_ = false;
        if (actions_.applyOnlineWallpaper) actions_.applyOnlineWallpaper(it->second, detailTitle_);
        Render();
        return;
    }
    if (downloadingId_ != 0) return;
    detailBusy_ = 1;
    downloadingIndex_ = -1;
    downloadingId_ = detailId_;
    detailNotice_ = L"正在下载原图并设为壁纸…";
    detailNoticeErr_ = false;
    WorkerJob job;
    job.kind = JobKind::DownloadFull;
    job.gen = pageGen_;
    job.index = -1;
    job.id = detailId_;
    job.title = detailTitle_;
    job.url = detailFullUrl_;
    PushJob(std::move(job));
    Render();
}

void PanelWindow::DownloadDetail() {
    if (!detailOpen_ || detailBusy_ != 0 || detailId_ == 0) return;
    if (detailDl4k_.empty()) {
        detailNotice_ = L"这张壁纸没有配置 4K 原图下载链接";
        detailNoticeErr_ = true;
        Render();
        return;
    }
    if (page_.quotaLeft == 0) {
        detailNotice_ = page_.quotaMsg.empty() ? L"今天的下载次数已用完，明天再来。" : page_.quotaMsg;
        detailNoticeErr_ = true;
        Render();
        return;
    }
    // 打开网站详情页「下载所有4K原图」用的同一条签名链接：由网站校验并扣今日次数，再 302 到真实 4K 地址
    ShellExecuteW(nullptr, L"open", detailDl4k_.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (page_.quotaLeft > 0) --page_.quotaLeft;
    detailNoticeErr_ = false;
    detailNotice_ = L"已打开 4K 原图下载链接";
    if (page_.quotaLeft >= 0) detailNotice_ += L"，今日剩余 " + std::to_wstring(page_.quotaLeft) + L" 次";
    log::Line(L"Library: open 4k link id=%lld left=%d", detailId_, page_.quotaLeft);
    Render();
}

void PanelWindow::ImportDetail() {
    if (!detailOpen_ || detailBusy_ != 0 || detailId_ == 0) return;
    if (model_ && model_->wallpaper.localList.size() >= kLocalWallpaperMax) {
        detailNotice_ = L"本地壁纸库已满，请先在「本地壁纸」里移除一些再导入";
        detailNoticeErr_ = true;
        Render();
        return;
    }
    if (page_.importLeft == 0) {
        detailNotice_ = page_.importMsg.empty() ? L"今天的导入次数已用完，明天再来。" : page_.importMsg;
        detailNoticeErr_ = true;
        Render();
        return;
    }
    detailBusy_ = 2;
    detailNotice_ = L"正在导入到本地壁纸库…";
    detailNoticeErr_ = false;
    log::Line(L"Library: import request id=%lld left=%d api=%d", detailId_, page_.importLeft,
              page_.importLeft >= 0 ? 1 : 0);
    WorkerJob job;
    job.kind = JobKind::ImportWallpaper;
    job.gen = pageGen_;
    job.index = detailIndex_;
    job.id = detailId_;
    job.title = detailTitle_;
    job.url = detailFullUrl_;
    job.useImportApi = page_.importLeft >= 0;
    PushJob(std::move(job));
    Render();
}

void PanelWindow::SubmitSearch() {
    if (!edit_) return;
    wchar_t buf[128]{};
    const int len = GetWindowTextW(edit_, buf, _countof(buf));
    const std::wstring q = TrimAscii(buf);
    log::Line(L"Panel: search submit len=%d raw='%ls'", len, buf);
    if (q.empty()) {
        if (searchActive_) ClearSearch();
        return;
    }
    searchActive_ = true;
    searchQuery_ = q;
    if (view_ != View::Online) {
        ShowView(View::Online);  // 首页/其他视图发起搜索：切到在线壁纸网格展示结果（切换会按关键词重取）
    } else {
        LoadPage(1);
    }
}

void PanelWindow::ClearSearch() {
    searchActive_ = false;
    searchQuery_.clear();
    if (edit_) SetWindowTextW(edit_, L"");
    LoadPage(1);
}

void PanelWindow::ApplyHero() {
    if (pageLoading_ || !libraryError_.empty()) return;
    const int n = static_cast<int>(page_.items.size());
    if (n == 0) return;
    const int idx = std::clamp(heroIndex_, 0, n - 1);
    const OnlineWallpaper& w = page_.items[static_cast<size_t>(idx)];
    // 原图已经下载过（轮播预取）：直接应用，不用再下
    const auto it = heroPaths_.find(w.id);
    if (it != heroPaths_.end() && FileNonEmpty(it->second)) {
        statusText_ = L"正在设置壁纸：" + (w.title.empty() ? (L"#" + std::to_wstring(w.id)) : w.title);
        statusError_ = false;
        if (actions_.applyOnlineWallpaper) actions_.applyOnlineWallpaper(it->second, w.title);
        Render();
        return;
    }
    if (downloadingId_ != 0) return;
    downloadingIndex_ = -1;
    downloadingId_ = w.id;
    statusText_ = L"正在下载：" + (w.title.empty() ? (L"#" + std::to_wstring(w.id)) : w.title);
    statusError_ = false;
    WorkerJob job;
    job.kind = JobKind::DownloadFull;
    job.gen = pageGen_;
    job.index = -1;
    job.id = w.id;
    job.title = w.title;
    job.url = w.fullUrl;
    PushJob(std::move(job));
    Render();
}

void PanelWindow::AdvanceHero() {
    const int n = static_cast<int>(page_.items.size());
    if (n < 2 || view_ != View::Home || !visible_ || pageLoading_) return;
    // 首页轮播张数 = 后台配置的张数（单页），到末尾回到第一张循环
    heroIndex_ = (heroIndex_ + 1) % n;
    Render();
}

void PanelWindow::UpdateHeroTimer() {
    if (!hwnd_) return;
    const bool want = visible_ && view_ == View::Home && !pageLoading_ && page_.items.size() > 1;
    KillTimer(hwnd_, kTimerHero);
    if (want) SetTimer(hwnd_, kTimerHero, 5000, nullptr);
}

void PanelWindow::StartWorker() {
    // 工作线程与面板同寿命（进程级）：第一次打开面板时启动，之后一直复用。
    // 这样隐藏面板永远不需要 join 一个可能正卡在网络读取上的线程（UI 线程绝不能等）。
    if (workerThread_.joinable()) return;
    {
        std::lock_guard lk(workerMutex_);
        workerStop_ = false;
        jobs_.clear();
        results_.clear();
    }
    workerThread_ = std::thread([this]() { WorkerMain(); });
}

void PanelWindow::SuspendWorker() {
    // 面板隐藏：作废当前页代次、丢掉尚未开始的任务；正在执行的那一个会自然结束，结果被丢弃。
    ++pageGen_;
    std::lock_guard lk(workerMutex_);
    jobs_.clear();
}

void PanelWindow::StopWorker() {
    // 只在析构（进程退出）时调用。
    {
        std::lock_guard lk(workerMutex_);
        workerStop_ = true;
        jobs_.clear();
    }
    workerCv_.notify_all();
    if (workerThread_.joinable()) workerThread_.join();
    std::lock_guard lk(workerMutex_);
    results_.clear();
}

void PanelWindow::PushJob(WorkerJob job) {
    {
        std::lock_guard lk(workerMutex_);
        if (workerStop_) return;
        jobs_.push_back(std::move(job));
    }
    workerCv_.notify_one();
}

void PanelWindow::WorkerMain() {
    const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    for (;;) {
        WorkerJob job;
        {
            std::unique_lock lk(workerMutex_);
            workerCv_.wait(lk, [this]() { return workerStop_ || !jobs_.empty(); });
            if (workerStop_) break;
            job = std::move(jobs_.front());
            jobs_.pop_front();
        }

        WorkerResult r;
        switch (job.kind) {
            case JobKind::FetchPage:
                r = FetchPageJob(job);
                break;
            case JobKind::FetchThumb:
                r = FetchThumbJob(job);
                break;
            case JobKind::DownloadFull:
                r = DownloadJob(job);
                break;
            case JobKind::FetchHero:
                r = FetchHeroJob(job);
                break;
            case JobKind::FetchLocalThumb:
                r = FetchLocalThumbJob(job);
                break;
            case JobKind::ImportWallpaper:
                r = ImportJob(job);
                break;
            case JobKind::StartLogin: {
                r.kind = job.kind;
                r.loginGen = job.gen;
                std::wstring err;
                if (!RequestDeviceLogin(AccountBaseUrl(), r.login, err)) {
                    r.error = err.empty() ? L"无法获取登录代码" : err;
                }
                break;
            }
            case JobKind::PollLogin: {
                r.kind = job.kind;
                r.loginGen = job.gen;
                DevicePollResult poll = RequestDevicePoll(AccountBaseUrl(), job.deviceCode);
                r.pollStatus = poll.status;
                r.token = std::move(poll.token);
                r.error = std::move(poll.error);
                break;
            }
            case JobKind::FetchMe: {
                r.kind = job.kind;
                r.loginGen = job.gen;
                std::wstring token = LoadAccountToken();
                if (token.empty()) {
                    r.invalidToken = true;
                    r.error = L"登录凭据不存在";
                } else {
                    std::wstring err;
                    if (!RequestMe(AccountBaseUrl(), token, r.account, err, &r.invalidToken)) r.error = err;
                }
                break;
            }
            case JobKind::RevokeLogin: {
                r.kind = job.kind;
                RequestRevoke(AccountBaseUrl(), job.token);
                break;
            }
        }
        bool post = false;
        {
            std::lock_guard lk(workerMutex_);
            if (workerStop_) break;
            results_.push_back(std::move(r));
            post = true;
        }
        if (post && hwnd_) PostMessageW(hwnd_, kMsgWorker, 0, 0);
    }
    if (SUCCEEDED(hrCom)) CoUninitialize();
}

PanelWindow::WorkerResult PanelWindow::FetchPageJob(const WorkerJob& job) const {
    WorkerResult r;
    r.kind = job.kind;
    r.gen = job.gen;
    // 已登录时带 Bearer 令牌：接口按登录用户返回今日下载次数（与网站登录后的口径一致）
    HttpOptions opts;
    opts.bearer = LoadAccountToken();
    const HttpResult http = HttpRequest(job.url, opts, kMaxPageBytes);
    if (!http.ok) {
        r.error = http.error.empty() ? L"网络请求失败" : http.error;
        return r;
    }
    if (http.status != 200) {
        r.error = L"服务器返回 HTTP " + std::to_wstring(http.status);
        return r;
    }
    std::wstring perr;
    if (!ParseLibraryPage(http.body, r.page, &perr)) {
        r.error = perr.empty() ? L"数据解析失败" : perr;
        return r;
    }
    return r;
}

PanelWindow::WorkerResult PanelWindow::FetchThumbJob(const WorkerJob& job) const {
    WorkerResult r;
    r.kind = job.kind;
    r.gen = job.gen;
    r.index = job.index;
    r.id = job.id;

    // 通用缩略图缓存：内存 LRU（工作线程共享）→ 磁盘（cache\thumbs）→ 网络下载
    const std::wstring key = AssetThumbKey(job.id);
    const uint64_t stamp = AssetTextStamp(job.url);
    const AssetDiskCache disk(AssetKind::Thumb, kThumbEdge);
    IconPixels px;
    const AssetHit hit = SharedAssetCache().Load(AssetKind::Thumb, key, kThumbEdge, stamp, px, &disk);
    if (hit == AssetHit::Miss) {
        const HttpResult http = HttpGet(job.url, kMaxThumbBytes);
        if (!http.ok) {
            r.error = http.error.empty() ? L"缩略图下载失败" : http.error;
            return r;
        }
        if (http.status != 200) {
            r.error = L"缩略图 HTTP " + std::to_wstring(http.status);
            return r;
        }
        DecodedImage decoded;
        if (!DecodeImageToBgra(http.body.data(), http.body.size(), decoded)) {
            r.error = L"缩略图解码失败";
            return r;
        }
        IconPixels raw;
        raw.width = static_cast<int>(decoded.width);
        raw.height = static_cast<int>(decoded.height);
        raw.bgra = std::move(decoded.bgra);
        px = DownscalePixels(raw, kThumbEdge);
        if (px.empty()) {
            r.error = L"缩略图解码失败";
            return r;
        }
        SharedAssetCache().Store(AssetKind::Thumb, key, kThumbEdge, stamp, px, &disk);
    }
    r.image = std::move(px);
    return r;
}

PanelWindow::WorkerResult PanelWindow::DownloadJob(const WorkerJob& job) const {
    WorkerResult r;
    r.kind = job.kind;
    r.gen = job.gen;
    r.index = job.index;
    r.id = job.id;
    r.title = job.title;

    const std::wstring dir = WallpaperCacheDir();
    if (dir.empty()) {
        r.error = L"无法创建壁纸缓存目录";
        return r;
    }

    // 扩展名取自原图地址（白名单之外按 .jpg 保存）
    std::wstring ext = L".jpg";
    std::wstring pathPart = job.url;
    const size_t cut = pathPart.find_first_of(L"?#");
    if (cut != std::wstring::npos) pathPart.resize(cut);
    const size_t dot = pathPart.find_last_of(L'.');
    const size_t slash = pathPart.find_last_of(L'/');
    if (dot != std::wstring::npos && slash != std::wstring::npos && dot > slash) {
        const std::wstring candidate = LowerAscii(pathPart.substr(dot));
        if (IsSupportedWallpaperFile(L"x" + candidate)) ext = candidate;
    }
    const std::wstring file = dir + L"\\online_" + std::to_wstring(job.id) + ext;

    if (!FileNonEmpty(file)) {
        const HttpResult http = HttpGet(job.url, kMaxDownloadBytes);
        if (!http.ok) {
            r.error = L"下载失败：" + (http.error.empty() ? L"网络错误" : http.error);
            return r;
        }
        if (http.status != 200) {
            r.error = L"下载失败：HTTP " + std::to_wstring(http.status);
            return r;
        }
        const std::wstring tmp = file + L".part";
        if (!WriteWholeFile(tmp, http.body)) {
            r.error = L"无法写入缓存文件";
            return r;
        }
        if (!MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            DeleteFileW(tmp.c_str());
            r.error = L"无法保存缓存文件";
            return r;
        }
        log::Line(L"Library: downloaded wallpaper %lld (%zu bytes) -> '%ls'", job.id, http.body.size(), file.c_str());
    }
    r.path = file;
    return r;
}

PanelWindow::WorkerResult PanelWindow::FetchHeroJob(const WorkerJob& job) const {
    // 原图下载与「设为壁纸」共用同一个缓存文件；下载完解码为轮播用的像素
    WorkerResult r = DownloadJob(job);
    if (!r.error.empty()) return r;
    std::string bytes;
    if (!ReadWholeFile(r.path, kMaxDownloadBytes, bytes)) {
        r.error = L"原图读取失败";
        return r;
    }
    DecodedImage decoded;
    if (!DecodeImageToBgra(bytes.data(), bytes.size(), decoded)) {
        r.error = L"原图解码失败";
        return r;
    }
    IconPixels raw;
    raw.width = static_cast<int>(decoded.width);
    raw.height = static_cast<int>(decoded.height);
    raw.bgra = std::move(decoded.bgra);
    IconPixels px = DownscalePixels(raw, kHeroEdge);
    if (px.empty()) {
        r.error = L"原图解码失败";
        return r;
    }
    r.image = std::move(px);
    return r;
}

PanelWindow::WorkerResult PanelWindow::ImportJob(const WorkerJob& job) const {
    WorkerResult r;
    r.kind = job.kind;
    r.gen = job.gen;
    r.index = job.index;
    r.id = job.id;
    r.title = job.title;

    std::wstring url = job.url;
    // 服务端带导入额度（列表接口给了 import_left）时：先 POST 扣一次次数并取原图地址
    if (job.useImportApi) {
        const std::string body = "{\"id\":" + std::to_string(job.id) + "}";
        const HttpResult http =
            HttpPostJson(BuildImportUrl(LibraryBaseUrl()), body, kMaxPageBytes, nullptr, LoadAccountToken());
        if (!http.ok) {
            r.error = L"导入失败：" + (http.error.empty() ? L"网络错误" : http.error);
            return r;
        }
        if (http.status != 200) {
            r.error = L"导入失败：HTTP " + std::to_wstring(http.status);
            return r;
        }
        ImportResult res;
        std::wstring perr;
        if (!ParseImportResult(http.body, res, &perr)) {
            r.error = perr.empty() ? L"导入失败：返回数据不正确" : perr;
            return r;
        }
        r.importLeft = res.left;
        r.importLimit = res.limit;
        if (!res.ok) {
            r.error = res.msg.empty() ? L"今天的导入次数已用完，明天再来。" : res.msg;
            return r;
        }
        if (!res.url.empty()) url = res.url;
    }

    // 下载原图到壁纸缓存（和设为壁纸/轮播共用同一份 online_<id> 文件）
    WorkerJob dl = job;
    dl.kind = JobKind::DownloadFull;
    dl.url = url;
    WorkerResult d = DownloadJob(dl);
    if (!d.error.empty()) {
        r.error = d.error;
        return r;
    }
    r.path = d.path;
    return r;
}

PanelWindow::WorkerResult PanelWindow::FetchLocalThumbJob(const WorkerJob& job) const {
    WorkerResult r;
    r.kind = job.kind;
    r.gen = job.gen;
    r.path = job.path;
    std::string bytes;
    if (!ReadWholeFile(job.path, kMaxDownloadBytes, bytes)) {
        r.error = L"图片读取失败";
        return r;
    }
    DecodedImage decoded;
    if (!DecodeImageToBgra(bytes.data(), bytes.size(), decoded)) {
        r.error = L"图片解码失败";
        return r;
    }
    IconPixels raw;
    raw.width = static_cast<int>(decoded.width);
    raw.height = static_cast<int>(decoded.height);
    raw.bgra = std::move(decoded.bgra);
    IconPixels px = DownscalePixels(raw, kThumbEdge);
    if (px.empty()) {
        r.error = L"图片解码失败";
        return r;
    }
    r.image = std::move(px);
    return r;
}

bool PanelWindow::InsertThumb(long long id, const IconPixels& px) {
    if (!renderer_ || px.empty()) return false;
    const std::wstring key = AssetThumbKey(id);
    AtlasSprite sprite;
    std::vector<std::wstring> evicted;
    if (!atlas_.Insert(*renderer_, key, px, &sprite, &evicted)) return false;
    for (const std::wstring& k : evicted) {
        // 整页被回收：对应缩略图从 LRU 表移除，卡片下次绘制时按需从像素缓存重建
        if (k.rfind(L"thumb:", 0) == 0) thumbs_.erase(_wtoi64(k.c_str() + 6));
    }
    ThumbEntry entry;
    entry.sprite = sprite;
    entry.lastUse = ++useClock_;
    thumbs_[id] = entry;
    while (thumbs_.size() > kMaxThumbEntries) {
        auto oldest = thumbs_.begin();
        for (auto it = thumbs_.begin(); it != thumbs_.end(); ++it) {
            if (it->second.lastUse < oldest->second.lastUse) oldest = it;
        }
        atlas_.Remove(AssetThumbKey(oldest->first));
        thumbs_.erase(oldest);
    }
    return true;
}

bool PanelWindow::InsertBig(const std::wstring& key, const IconPixels& px) {
    if (!renderer_ || px.empty()) return false;
    AtlasSprite sprite;
    std::vector<std::wstring> evicted;
    if (!bigAtlas_.Insert(*renderer_, key, px, &sprite, &evicted)) return false;
    for (const std::wstring& k : evicted) bigs_.erase(k);
    bigs_[key] = BigEntry{sprite, ++useClock_};
    while (bigs_.size() > static_cast<size_t>(kMaxBigEntries)) {
        auto oldest = bigs_.begin();
        for (auto it = bigs_.begin(); it != bigs_.end(); ++it) {
            if (it->second.lastUse < oldest->second.lastUse) oldest = it;
        }
        bigAtlas_.Remove(oldest->first);
        bigs_.erase(oldest);
    }
    return true;
}

bool PanelWindow::EnsureCardSprite(size_t index) {
    if (!renderer_ || index >= cardSprites_.size() || index >= page_.items.size()) return false;
    const OnlineWallpaper& item = page_.items[index];
    const std::wstring key = AssetThumbKey(item.id);
    AtlasSprite& sprite = cardSprites_[index];
    if (sprite.valid() && atlas_.Alive(sprite)) {
        atlas_.Touch(key);
        auto it = thumbs_.find(item.id);
        if (it != thumbs_.end()) it->second.lastUse = ++useClock_;
        return true;
    }
    sprite = AtlasSprite{};
    // 精灵失效（图集页被回收/窗口重建）：先查进程内存缓存（纯内存，不阻塞 UI 线程）
    IconPixels px;
    if (SharedAssetCache().Peek(AssetKind::Thumb, key, kThumbEdge, AssetTextStamp(item.thumbUrl), px)) {
        AtlasSprite fresh;
        if (atlas_.Insert(*renderer_, key, px, &fresh)) {
            sprite = fresh;
            thumbs_[item.id] = ThumbEntry{fresh, ++useClock_};
            return true;
        }
    }
    // 内存里也没有：交给工作线程从磁盘/网络取（同一 id 不重复排队）
    if (thumbPending_.insert(item.id).second) {
        WorkerJob job;
        job.kind = JobKind::FetchThumb;
        job.gen = pageGen_;
        job.index = static_cast<int>(index);
        job.id = item.id;
        job.url = item.thumbUrl;
        PushJob(std::move(job));
    }
    return false;
}

bool PanelWindow::InsertLocalThumb(const std::wstring& key, const IconPixels& px) {
    if (!renderer_ || px.empty()) return false;
    AtlasSprite sprite;
    std::vector<std::wstring> evicted;
    if (!atlas_.Insert(*renderer_, key, px, &sprite, &evicted)) return false;
    for (const std::wstring& k : evicted) {
        if (k.rfind(L"localthumb:", 0) == 0) localThumbs_.erase(k);
    }
    localThumbs_[key] = ThumbEntry{sprite, ++useClock_};
    while (localThumbs_.size() > kMaxLocalThumbs) {
        auto oldest = localThumbs_.begin();
        for (auto it = localThumbs_.begin(); it != localThumbs_.end(); ++it) {
            if (it->second.lastUse < oldest->second.lastUse) oldest = it;
        }
        atlas_.Remove(oldest->first);
        localThumbs_.erase(oldest);
    }
    return true;
}

bool PanelWindow::EnsureLocalSprite(const std::wstring& path) {
    if (!renderer_ || path.empty()) return false;
    const std::wstring lower = LowerAscii(path);
    const std::wstring key = L"localthumb:" + lower;
    const auto it = localThumbs_.find(key);
    if (it != localThumbs_.end() && atlas_.Alive(it->second.sprite)) {
        it->second.lastUse = ++useClock_;
        atlas_.Touch(key);
        return true;
    }
    if (it != localThumbs_.end()) localThumbs_.erase(it);
    if (localFailed_.count(lower)) return false;
    if (localPending_.insert(lower).second) {
        WorkerJob job;
        job.kind = JobKind::FetchLocalThumb;
        job.gen = pageGen_;
        job.path = path;
        PushJob(std::move(job));
    }
    return false;
}

void PanelWindow::OnWorkerResults() {
    if (!renderer_) {
        std::lock_guard lk(workerMutex_);
        results_.clear();
        return;
    }
    std::deque<WorkerResult> batch;
    {
        std::lock_guard lk(workerMutex_);
        batch.swap(results_);
    }
    if (batch.empty()) return;

    bool needRender = false;
    for (WorkerResult& r : batch) {
        switch (r.kind) {
            case JobKind::FetchPage: {
                if (r.gen != pageGen_) continue;  // 过期响应
                pageLoading_ = false;
                needRender = true;
                if (!r.error.empty()) {
                    if (page_.items.empty()) {
                        libraryError_ = r.error;
                        page_ = LibraryPage{};
                        cardSprites_.clear();
                    } else {
                        // 静默刷新失败（已有缓存内容在显示）：保留当前画面，不打断
                        log::Line(L"Library: silent refresh failed: %ls", r.error.c_str());
                    }
                    continue;
                }
                libraryError_.clear();
                // 保留轮播位：后台静默刷新返回同一份列表时不跳回第一张（避免闪一下）
                long long prevHeroId = 0;
                if (dataMode_ == 1 && !page_.items.empty()) {
                    const int cur = std::clamp(heroIndex_, 0, static_cast<int>(page_.items.size()) - 1);
                    prevHeroId = page_.items[static_cast<size_t>(cur)].id;
                }
                page_ = std::move(r.page);
                heroIndex_ = 0;
                if (prevHeroId != 0) {
                    for (size_t i = 0; i < page_.items.size(); ++i) {
                        if (page_.items[i].id == prevHeroId) {
                            heroIndex_ = static_cast<int>(i);
                            break;
                        }
                    }
                }
                const size_t n = page_.items.size();
                cardSprites_.clear();
                cardSprites_.resize(n);
                downloadingIndex_ = -1;
                // 命中缩略图 LRU 且精灵仍有效的直接用，其余排队拉缩略图（工作线程先查内存/磁盘缓存）
                for (size_t i = 0; i < n; ++i) {
                    const long long id = page_.items[i].id;
                    auto it = thumbs_.find(id);
                    if (it != thumbs_.end() && atlas_.Alive(it->second.sprite)) {
                        it->second.lastUse = ++useClock_;
                        cardSprites_[i] = it->second.sprite;
                    } else {
                        if (it != thumbs_.end()) thumbs_.erase(it);
                        if (thumbPending_.insert(id).second) {
                            WorkerJob job;
                            job.kind = JobKind::FetchThumb;
                            job.gen = pageGen_;
                            job.index = static_cast<int>(i);
                            job.id = id;
                            job.url = page_.items[i].thumbUrl;
                            PushJob(std::move(job));
                        }
                    }
                }
                // 回写各自列表缓存（下次切回来直接还原）
                if (dataMode_ == 1) {
                    homePage_ = page_;
                    homeCached_ = true;
                    homeHeroIndex_ = heroIndex_;
                } else if (dataMode_ == 2 && !pageKey_.empty()) {
                    onlinePage_ = page_;
                    onlineKey_ = pageKey_;
                }
                UpdateHeroTimer();
                break;
            }
            case JobKind::FetchThumb: {
                thumbPending_.erase(r.id);
                const bool current = r.gen == pageGen_ && r.index >= 0 &&
                                     r.index < static_cast<int>(page_.items.size()) &&
                                     page_.items[static_cast<size_t>(r.index)].id == r.id;
                if (!r.image.empty() && InsertThumb(r.id, r.image)) {
                    if (current && r.index < static_cast<int>(cardSprites_.size())) {
                        auto it = thumbs_.find(r.id);
                        if (it != thumbs_.end()) {
                            cardSprites_[static_cast<size_t>(r.index)] = it->second.sprite;
                        }
                    }
                }
                if (current) needRender = true;  // 失败也重绘一次（卡片保持占位）
                break;
            }
            case JobKind::DownloadFull: {
                if (r.id != downloadingId_) continue;  // 已被新的请求取代
                downloadingIndex_ = -1;
                downloadingId_ = 0;
                needRender = true;
                if (r.error.empty()) {
                    statusError_ = false;
                    statusText_ = L"正在设置壁纸：" + (r.title.empty() ? FileNameOf(r.path) : r.title);
                    if (actions_.applyOnlineWallpaper) actions_.applyOnlineWallpaper(r.path, r.title);
                } else {
                    statusError_ = true;
                    statusText_ = r.error;
                }
                if (detailOpen_ && detailBusy_ == 1 && r.id == detailId_) {
                    detailBusy_ = 0;
                    detailNoticeErr_ = !r.error.empty();
                    detailNotice_ = r.error.empty()
                                        ? (L"已设为壁纸" + (r.title.empty() ? std::wstring() : L"：" + r.title))
                                        : r.error;
                }
                break;
            }
            case JobKind::FetchHero: {
                heroPending_.erase(r.id);
                if (!r.image.empty() && !r.path.empty()) {
                    const std::wstring key = L"hero:" + std::to_wstring(r.id);
                    if (InsertBig(key, r.image)) heroPaths_[r.id] = r.path;
                }
                const bool current = r.gen == pageGen_ && !page_.items.empty() &&
                                     static_cast<size_t>(std::clamp(heroIndex_, 0,
                                                                    static_cast<int>(page_.items.size()) - 1)) <
                                         page_.items.size() &&
                                     page_.items[static_cast<size_t>(std::clamp(heroIndex_, 0, static_cast<int>(
                                                                                       page_.items.size()) - 1))]
                                         .id == r.id;
                if (current) needRender = true;
                if (detailOpen_ && r.id == detailId_) needRender = true;
                break;
            }
            case JobKind::ImportWallpaper: {
                needRender = true;
                if (r.importLeft >= 0) {
                    page_.importLeft = r.importLeft;
                    if (r.importLimit > 0) page_.importLimit = r.importLimit;
                }
                const bool inDetail = detailOpen_ && r.id == detailId_;
                if (r.error.empty() && !r.path.empty()) {
                    if (actions_.importOnlineWallpaper) actions_.importOnlineWallpaper(r.path, r.title);
                    if (inDetail) {
                        detailBusy_ = 0;
                        detailNoticeErr_ = false;
                        detailNotice_ = L"已导入到本地壁纸库";  // 剩余次数已在上方「导入剩余 N 次」里
                    }
                    statusError_ = false;
                    statusText_ = L"已导入到本地壁纸库" + (r.title.empty() ? std::wstring() : L"：" + r.title);
                    log::Line(L"Library: imported wallpaper %lld to local library (left=%d)", r.id, page_.importLeft);
                } else {
                    const std::wstring err = r.error.empty() ? L"导入失败" : r.error;
                    if (inDetail) {
                        detailBusy_ = 0;
                        detailNoticeErr_ = true;
                        detailNotice_ = err;
                    }
                    statusError_ = true;
                    statusText_ = err;
                    log::Line(L"Library: import wallpaper %lld failed: %ls", r.id, err.c_str());
                }
                break;
            }
            case JobKind::FetchLocalThumb: {
                const std::wstring lower = LowerAscii(r.path);
                localPending_.erase(lower);
                if (!r.image.empty() && InsertLocalThumb(L"localthumb:" + lower, r.image)) {
                    needRender = true;
                } else {
                    if (!r.error.empty()) localFailed_.insert(lower);
                    needRender = true;  // 失败也重绘一次，占位从「加载中」换成「无法预览」
                }
                break;
            }
            case JobKind::StartLogin:
            case JobKind::PollLogin:
            case JobKind::FetchMe:
            case JobKind::RevokeLogin:
                if (HandleLoginResult(r)) needRender = true;
                break;
        }
    }
    if (needRender) Render();
}

// ---------------------------------------------------------------------------
// 账号：设备码登录状态机（网络都在持久工作线程上，这里只做状态迁移与重绘）
// ---------------------------------------------------------------------------

void PanelWindow::StartLoginFlow() {
    if (!model_ || loginStage_ != LoginStage::Idle) return;
    loginStage_ = LoginStage::Requesting;
    ++loginGen_;
    loginPollInFlight_ = false;
    accountNotice_.clear();
    accountNoticeError_ = false;
    WorkerJob job;
    job.kind = JobKind::StartLogin;
    job.gen = loginGen_;
    PushJob(std::move(job));
    Render();
}

void PanelWindow::CancelLoginFlow(bool rememberNotice) {
    if (hwnd_) KillTimer(hwnd_, kTimerLogin);
    const bool wasActive = loginStage_ != LoginStage::Idle;
    loginStage_ = LoginStage::Idle;
    loginPollInFlight_ = false;
    ++loginGen_;
    if (rememberNotice && wasActive) {
        accountNotice_ = L"已取消登录";
        accountNoticeError_ = false;
    }
}

void PanelWindow::SubmitLogout() {
    CancelLoginFlow(false);
    const std::wstring token = LoadAccountToken();  // 读一次凭据（很快），用于通知站点吊销
    DeleteAccountToken();
    if (model_) model_->account = AccountSettings{};
    meInFlight_ = false;
    accountNotice_ = L"已退出登录";
    accountNoticeError_ = false;
    if (!token.empty()) {
        WorkerJob job;
        job.kind = JobKind::RevokeLogin;
        job.gen = loginGen_;
        job.token = token;
        PushJob(std::move(job));
    }
    if (actions_.accountChanged) actions_.accountChanged();
    Render();
}

void PanelWindow::RequestMeIfStale(bool force) {
    if (!model_ || !model_->account.linked || meInFlight_) return;
    const long long now = NowUnixSec();
    if (!force && model_->account.vipCheckedAt > 0 && now - model_->account.vipCheckedAt < 6 * 3600) return;
    meInFlight_ = true;
    WorkerJob job;
    job.kind = JobKind::FetchMe;
    job.gen = loginGen_;
    PushJob(std::move(job));
}

void PanelWindow::OnLoginTimer() {
    if (loginStage_ != LoginStage::Waiting) return;
    if (NowUnixSec() >= loginDeadline_) {
        CancelLoginFlow(false);
        accountNotice_ = L"登录已过期，请重新发起";
        accountNoticeError_ = true;
        Render();
        return;
    }
    if (!loginPollInFlight_) {
        loginPollInFlight_ = true;
        WorkerJob job;
        job.kind = JobKind::PollLogin;
        job.gen = loginGen_;
        job.deviceCode = deviceLogin_.deviceCode;
        PushJob(std::move(job));
    }
    Render();  // 刷新倒计时
}

bool PanelWindow::HandleLoginResult(const WorkerResult& r) {
    if (!model_) return false;
    switch (r.kind) {
        case JobKind::StartLogin: {
            if (r.loginGen != loginGen_ || loginStage_ != LoginStage::Requesting) return false;
            if (!r.error.empty()) {
                loginStage_ = LoginStage::Idle;
                accountNotice_ = r.error;
                accountNoticeError_ = true;
                return true;
            }
            deviceLogin_ = r.login;
            loginStage_ = LoginStage::Waiting;
            loginDeadline_ = NowUnixSec() + deviceLogin_.expiresInSec;
            loginPollInFlight_ = false;
            accountNotice_.clear();
            // 测试钩子：设置 XIANER_NO_BROWSER 时不拉起系统浏览器（自动化测试用）
            if (!deviceLogin_.browserUrl.empty() && GetEnvironmentVariableW(L"XIANER_NO_BROWSER", nullptr, 0) == 0) {
                ShellExecuteW(nullptr, L"open", deviceLogin_.browserUrl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
            if (hwnd_) SetTimer(hwnd_, kTimerLogin, static_cast<UINT>(deviceLogin_.intervalSec) * 1000u, nullptr);
            return true;
        }
        case JobKind::PollLogin: {
            if (r.loginGen != loginGen_ || loginStage_ != LoginStage::Waiting) return false;
            loginPollInFlight_ = false;
            if (r.pollStatus == DevicePollStatus::Pending) return false;  // 等下一次定时器
            if (r.pollStatus == DevicePollStatus::Approved) {
                CancelLoginFlow(false);  // 停表并作废旧代次，/me 用新代次
                if (!SaveAccountToken(r.token)) {
                    accountNotice_ = L"无法保存登录凭据";
                    accountNoticeError_ = true;
                    return true;
                }
                model_->account.linked = true;
                model_->account.name.clear();
                accountNotice_ = L"登录成功，正在获取账号信息…";
                accountNoticeError_ = false;
                if (actions_.accountChanged) actions_.accountChanged();
                RequestMeIfStale(true);
                return true;
            }
            CancelLoginFlow(false);
            if (r.pollStatus == DevicePollStatus::Expired) {
                accountNotice_ = L"登录已过期，请重新发起";
            } else if (r.pollStatus == DevicePollStatus::Denied) {
                accountNotice_ = L"授权被拒绝";
            } else {
                accountNotice_ = r.error.empty() ? L"登录服务暂时不可用，请稍后再试" : r.error;
            }
            accountNoticeError_ = true;
            return true;
        }
        case JobKind::FetchMe: {
            meInFlight_ = false;
            if (r.loginGen != loginGen_) return false;  // 已退出或已重新登录
            if (r.error.empty() && r.account.userId > 0) {
                model_->account.name = r.account.name;
                model_->account.vipLevel = r.account.vipLevel;
                model_->account.vipExpire = r.account.vipExpire;
                model_->account.vipCheckedAt = NowUnixSec();
                accountNotice_.clear();
                accountNoticeError_ = false;
                if (actions_.accountChanged) actions_.accountChanged();
                return true;
            }
            if (r.invalidToken) {
                DeleteAccountToken();
                model_->account = AccountSettings{};
                accountNotice_ = L"登录已过期，请重新登录";
                accountNoticeError_ = true;
                if (actions_.accountChanged) actions_.accountChanged();
                return true;
            }
            accountNotice_ = r.error.empty() ? L"暂时无法验证账号信息" : r.error;
            accountNoticeError_ = true;
            return true;
        }
        case JobKind::RevokeLogin:
            return false;
        default:
            return false;
    }
}

}  // namespace xs
