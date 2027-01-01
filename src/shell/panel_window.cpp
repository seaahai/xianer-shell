#include "shell/panel_window.h"

#include <windows.h>
#include <windowsx.h>

#include <shellapi.h>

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
#include "services/http.h"

namespace xs {
namespace {

constexpr wchar_t kPanelClass[] = L"XianerShell.Panel";
constexpr float kWidth = 780.0f;
constexpr float kHeight = 700.0f;
constexpr int kMaxVisibleDockItems = 5;
constexpr int kCols = 4;
constexpr int kRows = 3;
constexpr int kMaxCards = kCols * kRows;
constexpr size_t kMaxThumbEntries = 18;
constexpr int kThumbEdge = 512;  // 缩略图长边上限（卡片最大显示宽度约 500px，足够锐利且显著省显存）
constexpr UINT kMsgWorker = WM_APP + 300;

constexpr UINT_PTR kTimerLogin = 1;

constexpr size_t kMaxPageBytes = 512 * 1024;
constexpr size_t kMaxThumbBytes = 4 * 1024 * 1024;
constexpr size_t kMaxDownloadBytes = 48 * 1024 * 1024;

const wchar_t* const kSortIds[] = {L"yesterday", L"newest", L"favs"};
const wchar_t* const kSortLabels[] = {L"热门", L"最新", L"收藏"};

D2D1_COLOR_F Rgba(float r, float g, float b, float a) { return D2D1::ColorF(r, g, b, a); }
D2D1_COLOR_F White(float a) { return D2D1::ColorF(1.0f, 1.0f, 1.0f, a); }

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

}  // namespace

PanelWindow::PanelWindow(HINSTANCE hinst, Settings* model, PanelActions actions)
    : hinst_(hinst), model_(model), actions_(std::move(actions)) {}

PanelWindow::~PanelWindow() {
    StopWorker();
    ReleaseRenderer();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (hinst_) UnregisterClassW(kPanelClass, hinst_);
}

float PanelWindow::DpiScale() const { return scale_ > 0.0f ? scale_ : 1.0f; }

void PanelWindow::UpdateScaleFor(const MonitorInfo& m) {
    monitor_ = m.handle;
    dpi_ = m.dpiX ? m.dpiX : 96;
    scale_ = UiFitScale(dpi_, RectWidth(m.work), RectHeight(m.work), kWidth, kHeight);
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
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        log::Line(L"Panel: RegisterClassEx failed: %lu", GetLastError());
        return false;
    }
    const DWORD exStyle = WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOPMOST | WS_EX_TOOLWINDOW;
    hwnd_ = CreateWindowExW(exStyle, kPanelClass, L"Xianer Panel", WS_POPUP, 0, 0, 100, 100, nullptr, nullptr,
                            hinst_, this);
    if (!hwnd_) log::Line(L"Panel: CreateWindowEx failed: %lu", GetLastError());
    return hwnd_ != nullptr;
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
    const UINT w = static_cast<UINT>(std::lround(kWidth * s));
    const UINT h = static_cast<UINT>(std::lround(kHeight * s));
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
    atlas_.Release();
    cardClip_.Reset();
    surface_.Destroy();
    renderer_.reset();
}

void PanelWindow::PlaceWindow() {
    if (!hwnd_) return;
    const float s = DpiScale();
    const int w = static_cast<int>(std::lround(kWidth * s));
    const int h = static_cast<int>(std::lround(kHeight * s));
    const RECT rc = CenterRectIn(WorkArea(), w, h);
    SetWindowPos(hwnd_, HWND_TOPMOST, rc.left, rc.top, w, h, SWP_NOACTIVATE);
}

void PanelWindow::ApplyDpiChange(UINT newDpi, const RECT* suggested) {
    // WM_DPICHANGED 的 wParam 给出新 DPI，lParam 给出系统建议的矩形（位于新显示器上）。
    // 面板可拖动：保留建议位置并收拢进新显示器工作区；尺寸按新缩放重算。
    MonitorInfo target = suggested ? MonitorForRect(*suggested) : MonitorForWindow(hwnd_);
    const UINT oldDpi = dpi_;
    monitor_ = target.handle;
    dpi_ = newDpi ? newDpi : target.dpiX;
    if (!dpi_) dpi_ = 96;
    const RECT work = WorkArea();
    scale_ = UiFitScale(dpi_, RectWidth(work), RectHeight(work), kWidth, kHeight);
    const int w = static_cast<int>(std::lround(kWidth * scale_));
    const int h = static_cast<int>(std::lround(kHeight * scale_));
    RECT want;
    if (suggested) {
        RECT rc{suggested->left, suggested->top, suggested->left + w, suggested->top + h};
        want = ClampRectIn(rc, work);
    } else {
        want = CenterRectIn(work, w, h);
    }
    SetWindowPos(hwnd_, HWND_TOPMOST, want.left, want.top, w, h, SWP_NOACTIVATE);
    if (RecreateSurface()) Render();
    log::Line(L"Panel: dpi %u -> %u on '%ls' (%dx%d, scale %.2f)", oldDpi, dpi_, target.device.c_str(), w, h, scale_);
}

void PanelWindow::HandleDisplayChange() {
    if (!visible_ || !renderer_ || !hwnd_) return;
    const MonitorInfo target = MonitorForWindow(hwnd_);
    monitor_ = target.handle;
    dpi_ = target.dpiX ? target.dpiX : 96;
    const RECT work = WorkArea();
    scale_ = UiFitScale(dpi_, RectWidth(work), RectHeight(work), kWidth, kHeight);
    const int w = static_cast<int>(std::lround(kWidth * scale_));
    const int h = static_cast<int>(std::lround(kHeight * scale_));
    RECT cur{};
    GetWindowRect(hwnd_, &cur);
    const RECT want = ClampRectIn(RECT{cur.left, cur.top, cur.left + w, cur.top + h}, work);
    SetWindowPos(hwnd_, HWND_TOPMOST, want.left, want.top, w, h, SWP_NOACTIVATE);
    const bool resized = !surface_.valid() || surface_.width() != static_cast<UINT>(w) ||
                         surface_.height() != static_cast<UINT>(h);
    if (!resized || RecreateSurface()) Render();
    log::Line(L"Panel: display change on '%ls' (%dx%d, scale %.2f)", target.device.c_str(), w, h, scale_);
}

void PanelWindow::ShowSettings() { ShowView(View::Settings); }

void PanelWindow::ShowLibrary() { ShowView(View::Library); }

void PanelWindow::ShowView(View view) {
    view_ = view;
    if (!EnsureWindow()) return;
    // 在鼠标所在显示器上打开（多显示器下符合「在哪块屏幕点就在哪块屏幕弹」的直觉）
    POINT cursor{};
    if (!GetCursorPos(&cursor)) cursor = POINT{0, 0};
    const MonitorInfo active = MonitorForPoint(cursor);
    const HMONITOR oldMonitor = monitor_;
    const float oldScale = scale_;
    UpdateScaleFor(active);
    const bool monitorChanged = active.handle != oldMonitor || scale_ != oldScale;
    PlaceWindow();
    if (!EnsureRenderer()) return;
    const UINT ew = static_cast<UINT>(std::lround(kWidth * scale_));
    const UINT eh = static_cast<UINT>(std::lround(kHeight * scale_));
    if (surface_.width() != ew || surface_.height() != eh) {
        if (!RecreateSurface()) return;
    }
    if (!visible_ || monitorChanged) {
        log::Line(L"Panel: open on '%ls' (%ux%u, dpi %u, scale %.2f)", active.device.c_str(), ew, eh, dpi_, scale_);
    }
    if (!visible_) {
        ShowWindow(hwnd_, SW_SHOW);
        visible_ = true;
    }
    SetForegroundWindow(hwnd_);
    SetFocus(hwnd_);
    if (view_ == View::Library) {
        StartWorker();
        LoadPage(1);
    } else {
        StartWorker();
        RequestMeIfStale(false);
        Render();
    }
}

void PanelWindow::Refresh() {
    if (visible_ && renderer_) Render();
}

void PanelWindow::Hide() {
    const bool wasVisible = visible_;
    CancelLoginFlow(false);
    SuspendWorker();
    ReleaseRenderer();
    if (hwnd_) ShowWindow(hwnd_, SW_HIDE);
    visible_ = false;
    hovered_ = -1;
    trackingMouse_ = false;
    pageLoading_ = false;
    downloadingIndex_ = -1;
    downloadingId_ = 0;
    statusText_.clear();
    if (wasVisible) {
        // 面板是临时界面：隐藏时把刚用过的页面还给系统（工作集），常驻内存回到 Dock 基线。
        // 只影响物理页驻留，提交内存不变；下次打开重新换入，代价远小于常驻占用。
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

std::vector<DockItem> PanelWindow::ResolvedItems() const {
    return model_->dockItems.empty() ? DefaultDockItems() : model_->dockItems;
}

void PanelWindow::Render() {
    if (!renderer_ || !surface_.valid() || !model_) return;
    if (!surface_.BeginDraw()) return;
    ID2D1DeviceContext* dc = surface_.dc();
    const float s = DpiScale();
    dc->SetDpi(96.0f * s, 96.0f * s);

    hots_.clear();
    FillRound(dc, D2D1::RectF(0.5f, 0.5f, kWidth - 0.5f, kHeight - 0.5f), 14.0f, Rgba(0.066f, 0.075f, 0.102f, 0.985f));
    StrokeRound(dc, D2D1::RectF(0.5f, 0.5f, kWidth - 0.5f, kHeight - 0.5f), 14.0f, White(0.10f), 1.0f);

    if (view_ == View::Settings) {
        RenderSettings(dc);
    } else {
        RenderLibrary(dc);
    }
    RenderCloseButton(dc);
    surface_.EndDraw();
    renderer_->Commit();  // 新加的视觉与尺寸变化必须提交后才上屏
}

void PanelWindow::RenderCloseButton(ID2D1DeviceContext* dc) {
    const D2D1_RECT_F btn = D2D1::RectF(kWidth - 64.0f, 12.0f, kWidth - 28.0f, 48.0f);
    const int h = AddHot(btn, ActClose, 0, true);
    FillRound(dc, btn, 8.0f, h == hovered_ ? White(0.14f) : White(0.07f));
    Label(dc, L"×", btn, 18.0f, 400, White(0.86f), DWRITE_TEXT_ALIGNMENT_CENTER);
}

void PanelWindow::RenderHeader(ID2D1DeviceContext* dc, const std::wstring& title, const std::wstring& suffix) {
    if (view_ == View::Library) {
        const D2D1_RECT_F back = D2D1::RectF(24.0f, 12.0f, 104.0f, 44.0f);
        const int h = AddHot(back, ActBackSettings, 0, true);
        FillRound(dc, back, 8.0f, h == hovered_ ? White(0.14f) : White(0.07f));
        Label(dc, L"← 返回", back, 13.0f, 500, White(0.92f), DWRITE_TEXT_ALIGNMENT_CENTER);
        Label(dc, title, D2D1::RectF(118.0f, 0.0f, 340.0f, 56.0f), 20.0f, 600, White(0.96f),
              DWRITE_TEXT_ALIGNMENT_LEADING);
        Label(dc, suffix, D2D1::RectF(214.0f, 0.0f, 560.0f, 56.0f), 12.0f, 400, Rgba(0.55f, 0.61f, 0.74f, 1.0f),
              DWRITE_TEXT_ALIGNMENT_LEADING);
    } else {
        Label(dc, title, D2D1::RectF(28.0f, 0.0f, 360.0f, 56.0f), 20.0f, 600, White(0.96f),
              DWRITE_TEXT_ALIGNMENT_LEADING);
    }
}

void PanelWindow::RenderSettings(ID2D1DeviceContext* dc) {
    RenderHeader(dc, L"设置", L"");

    const D2D1_COLOR_F dim = Rgba(0.56f, 0.62f, 0.74f, 1.0f);
    const D2D1_COLOR_F text = Rgba(0.92f, 0.94f, 0.98f, 1.0f);
    const D2D1_COLOR_F muted = Rgba(0.60f, 0.65f, 0.75f, 1.0f);
    const D2D1_COLOR_F accent = Rgba(0.30f, 0.54f, 0.98f, 1.0f);
    const D2D1_COLOR_F hoverBg = White(0.13f);
    const D2D1_COLOR_F idleBg = White(0.07f);

    float y = 72.0f;
    Label(dc, L"DOCK", D2D1::RectF(28.0f, y, 300.0f, y + 18.0f), 12.0f, 600, dim, DWRITE_TEXT_ALIGNMENT_LEADING);

    // 「隐藏系统任务栏」（Dock 代替任务栏）：开关放在 DOCK 分组标题行右侧，不占独立行
    {
        Label(dc, L"隐藏系统任务栏", D2D1::RectF(520.0f, y - 2.0f, 690.0f, y + 20.0f), 12.0f, 400, muted,
              DWRITE_TEXT_ALIGNMENT_LEADING);
        const bool on = model_->dockHideTaskbar;
        const D2D1_RECT_F track = D2D1::RectF(700.0f, y - 4.0f, 752.0f, y + 18.0f);
        const D2D1_RECT_F hot = D2D1::RectF(510.0f, y - 6.0f, 756.0f, y + 22.0f);
        const int h = AddHot(hot, ActToggleHideTaskbar, 0, true);
        FillRound(dc, track, 11.0f, on ? accent : White(0.18f));
        ComPtr<ID2D1SolidColorBrush> knob;
        if (SUCCEEDED(dc->CreateSolidColorBrush(White(on ? 1.0f : 0.85f), knob.Put()))) {
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(on ? 739.0f : 713.0f, y + 7.0f), 7.5f, 7.5f), knob.Get());
        }
        (void)h;
    }
    y += 22.0f;

    // 显示 Dock
    {
        const D2D1_RECT_F row = D2D1::RectF(24.0f, y, 756.0f, y + 50.0f);
        const int h = AddHot(row, ActToggleDock, 0, true);
        if (h == hovered_) FillRound(dc, row, 10.0f, White(0.05f));
        Label(dc, L"显示 Dock", D2D1::RectF(40.0f, y, 320.0f, y + 50.0f), 15.0f, 500, text,
              DWRITE_TEXT_ALIGNMENT_LEADING);
        const bool on = model_->dockVisible;
        const D2D1_RECT_F track = D2D1::RectF(706.0f, y + 12.0f, 752.0f, y + 38.0f);
        FillRound(dc, track, 13.0f, on ? accent : White(0.18f));
        ComPtr<ID2D1SolidColorBrush> knob;
        if (SUCCEEDED(dc->CreateSolidColorBrush(White(on ? 1.0f : 0.85f), knob.Put()))) {
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(on ? 739.0f : 719.0f, y + 25.0f), 8.5f, 8.5f), knob.Get());
        }
        y += 58.0f;
    }

    // 固定项
    const bool usingDefaults = model_->dockItems.empty();
    const std::vector<DockItem> items = ResolvedItems();
    Label(dc, L"固定项", D2D1::RectF(28.0f, y, 300.0f, y + 18.0f), 12.0f, 600, dim, DWRITE_TEXT_ALIGNMENT_LEADING);
    if (usingDefaults) {
        Label(dc, L"当前为内置默认项", D2D1::RectF(400.0f, y, 752.0f, y + 18.0f), 11.0f, 400, muted,
              DWRITE_TEXT_ALIGNMENT_TRAILING);
    }
    y += 24.0f;
    const int visibleCount = std::min<int>(static_cast<int>(items.size()), kMaxVisibleDockItems);
    for (int i = 0; i < visibleCount; ++i) {
        const D2D1_RECT_F row = D2D1::RectF(24.0f, y, 756.0f, y + 38.0f);
        if (i % 2 == 0) FillRound(dc, row, 8.0f, White(0.025f));
        Label(dc, items[static_cast<size_t>(i)].name, D2D1::RectF(40.0f, y, 280.0f, y + 38.0f), 14.0f, 500, text,
              DWRITE_TEXT_ALIGNMENT_LEADING);
        Label(dc, items[static_cast<size_t>(i)].target, D2D1::RectF(290.0f, y, 656.0f, y + 38.0f), 12.0f, 400, muted,
              DWRITE_TEXT_ALIGNMENT_LEADING);
        const D2D1_RECT_F btn = D2D1::RectF(672.0f, y + 4.0f, 740.0f, y + 34.0f);
        const int h = AddHot(btn, ActRemoveItem, i, true);
        FillRound(dc, btn, 8.0f, h == hovered_ ? hoverBg : idleBg);
        Label(dc, L"移除", btn, 13.0f, 500, Rgba(0.95f, 0.78f, 0.78f, 1.0f), DWRITE_TEXT_ALIGNMENT_CENTER);
        y += 42.0f;
    }
    if (static_cast<int>(items.size()) > visibleCount) {
        wchar_t buf[96]{};
        _snwprintf_s(buf, _countof(buf), _TRUNCATE, L"另有 %d 项未显示，可在 settings.json 中调整",
                     static_cast<int>(items.size()) - visibleCount);
        Label(dc, buf, D2D1::RectF(40.0f, y, 752.0f, y + 20.0f), 11.0f, 400, muted, DWRITE_TEXT_ALIGNMENT_LEADING);
        y += 24.0f;
    }
    {
        const D2D1_RECT_F btn = D2D1::RectF(40.0f, y + 2.0f, 190.0f, y + 36.0f);
        const int h = AddHot(btn, ActAddItem, 0, true);
        FillRound(dc, btn, 8.0f, h == hovered_ ? hoverBg : idleBg);
        Label(dc, L"+ 添加应用…", btn, 13.0f, 500, text, DWRITE_TEXT_ALIGNMENT_CENTER);
        y += 56.0f;
    }

    // 壁纸
    Label(dc, L"壁纸", D2D1::RectF(28.0f, y, 300.0f, y + 18.0f), 12.0f, 600, dim, DWRITE_TEXT_ALIGNMENT_LEADING);
    y += 24.0f;
    {
        const WallpaperSettings& wp = model_->wallpaper;
        std::wstring cur = L"未设置";
        if (wp.source == L"local" && !wp.path.empty()) {
            cur = L"本地 · " + FileNameOf(wp.path);
        } else if (wp.source == L"online" && !wp.path.empty()) {
            cur = L"在线 · " + FileNameOf(wp.path);
        }
        if (cur != L"未设置") cur += L" · ";
        if (cur != L"未设置") cur += WallpaperFitLabel(WallpaperFitFromString(wp.fit));
        Label(dc, L"当前壁纸", D2D1::RectF(28.0f, y, 120.0f, y + 36.0f), 14.0f, 500, text,
              DWRITE_TEXT_ALIGNMENT_LEADING);
        Label(dc, cur, D2D1::RectF(130.0f, y, 752.0f, y + 36.0f), 12.0f, 400, muted, DWRITE_TEXT_ALIGNMENT_LEADING);
        y += 44.0f;
    }
    {
        const D2D1_RECT_F b1 = D2D1::RectF(28.0f, y, 188.0f, y + 36.0f);
        const int h1 = AddHot(b1, ActPickLocal, 0, true);
        FillRound(dc, b1, 9.0f, h1 == hovered_ ? Rgba(0.36f, 0.60f, 1.0f, 1.0f) : accent);
        Label(dc, L"选择本地图片…", b1, 13.0f, 500, White(0.98f), DWRITE_TEXT_ALIGNMENT_CENTER);

        const D2D1_RECT_F b2 = D2D1::RectF(200.0f, y, 356.0f, y + 36.0f);
        const int h2 = AddHot(b2, ActOpenLibrary, 0, true);
        FillRound(dc, b2, 9.0f, h2 == hovered_ ? hoverBg : idleBg);
        Label(dc, L"浏览在线壁纸 →", b2, 13.0f, 500, text, DWRITE_TEXT_ALIGNMENT_CENTER);
        y += 52.0f;
    }
    {
        Label(dc, L"填充方式", D2D1::RectF(28.0f, y, 120.0f, y + 34.0f), 14.0f, 500, text,
              DWRITE_TEXT_ALIGNMENT_LEADING);
        const WallpaperFit current = WallpaperFitFromString(model_->wallpaper.fit);
        for (int i = 0; i < WallpaperFitCount(); ++i) {
            const float x = 128.0f + static_cast<float>(i) * 84.0f;
            const D2D1_RECT_F seg = D2D1::RectF(x, y, x + 76.0f, y + 34.0f);
            const int h = AddHot(seg, ActSetFit, i, true);
            const WallpaperFit fit = WallpaperFitAt(i);
            const bool sel = fit == current;
            FillRound(dc, seg, 8.0f, sel ? accent : (h == hovered_ ? hoverBg : idleBg));
            Label(dc, WallpaperFitLabel(fit), seg, 13.0f, sel ? 600 : 400, sel ? White(0.98f) : text,
                  DWRITE_TEXT_ALIGNMENT_CENTER);
        }
        y += 50.0f;
    }

    RenderAccountBar(dc, 620.0f);

    Label(dc, L"设置实时保存到 %LOCALAPPDATA%\\XianerShell\\settings.json", D2D1::RectF(28.0f, kHeight - 40.0f, 752.0f, kHeight - 18.0f),
          11.0f, 400, Rgba(0.45f, 0.50f, 0.60f, 1.0f), DWRITE_TEXT_ALIGNMENT_LEADING);
}

void PanelWindow::RenderAccountBar(ID2D1DeviceContext* dc, float y) {
    if (!model_) return;
    const AccountSettings& acc = model_->account;
    const D2D1_COLOR_F text = Rgba(0.92f, 0.94f, 0.98f, 1.0f);
    const D2D1_COLOR_F muted = Rgba(0.60f, 0.65f, 0.75f, 1.0f);
    const D2D1_COLOR_F accent = Rgba(0.30f, 0.54f, 0.98f, 1.0f);
    const D2D1_COLOR_F hoverBg = White(0.13f);
    const D2D1_COLOR_F idleBg = White(0.07f);
    const D2D1_RECT_F row = D2D1::RectF(24.0f, y, 756.0f, y + 36.0f);
    FillRound(dc, row, 9.0f, White(0.04f));

    std::wstring label;
    D2D1_COLOR_F labelColor = text;
    int action = ActNone;
    std::wstring button;
    float buttonLeft = 668.0f;

    if (loginStage_ == LoginStage::Waiting) {
        const long long remain = std::max<long long>(0, loginDeadline_ - NowUnixSec());
        label = L"在浏览器中输入代码 " + deviceLogin_.userCode + L" 完成登录（" +
                std::to_wstring((remain + 59) / 60) + L" 分钟内有效）";
        labelColor = Rgba(0.78f, 0.86f, 1.0f, 1.0f);
        action = ActCancelLogin;
        button = L"取消";
    } else if (loginStage_ == LoginStage::Requesting) {
        label = L"正在获取登录代码…";
        labelColor = muted;
        action = ActCancelLogin;
        button = L"取消";
    } else if (acc.linked) {
        if (!accountNotice_.empty()) {
            label = accountNotice_;
            labelColor = accountNoticeError_ ? Rgba(1.0f, 0.62f, 0.62f, 1.0f) : muted;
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
        label = accountNotice_.empty() ? L"账号：未登录，登录后可同步会员权益" : accountNotice_;
        labelColor = accountNoticeError_ && !accountNotice_.empty() ? Rgba(1.0f, 0.62f, 0.62f, 1.0f) : muted;
        action = ActLogin;
        button = L"登录 xianer.vip";
        buttonLeft = 624.0f;
    }

    Label(dc, label, D2D1::RectF(40.0f, y, buttonLeft - 12.0f, y + 36.0f), 13.0f, 500, labelColor,
          DWRITE_TEXT_ALIGNMENT_LEADING);
    const D2D1_RECT_F btn = D2D1::RectF(buttonLeft, y + 4.0f, 744.0f, y + 32.0f);
    const int h = AddHot(btn, action, 0, action != ActNone);
    const bool primary = action == ActLogin;
    FillRound(dc, btn, 8.0f, primary ? (h == hovered_ ? Rgba(0.36f, 0.60f, 1.0f, 1.0f) : accent)
                                     : (h == hovered_ ? hoverBg : idleBg));
    Label(dc, button, btn, 12.0f, 500, primary ? White(0.98f) : text, DWRITE_TEXT_ALIGNMENT_CENTER);
}

void PanelWindow::RenderLibrary(ID2D1DeviceContext* dc) {
    RenderHeader(dc, L"在线壁纸", L"· xianer.vip");

    const D2D1_COLOR_F text = Rgba(0.92f, 0.94f, 0.98f, 1.0f);
    const D2D1_COLOR_F muted = Rgba(0.60f, 0.65f, 0.75f, 1.0f);
    const D2D1_COLOR_F accent = Rgba(0.30f, 0.54f, 0.98f, 1.0f);
    const D2D1_COLOR_F hoverBg = White(0.13f);
    const D2D1_COLOR_F idleBg = White(0.07f);

    // 排序标签
    for (int i = 0; i < 3; ++i) {
        const D2D1_RECT_F tab = D2D1::RectF(28.0f + static_cast<float>(i) * 92.0f, 72.0f,
                                            28.0f + static_cast<float>(i) * 92.0f + 84.0f, 104.0f);
        const int h = AddHot(tab, ActSetSort, i, true);
        const bool sel = i == sortIndex_;
        FillRound(dc, tab, 8.0f, sel ? accent : (h == hovered_ ? hoverBg : idleBg));
        Label(dc, kSortLabels[i], tab, 13.0f, sel ? 600 : 400, sel ? White(0.98f) : text, DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    const float gx = 28.0f;
    const float gy = 118.0f;
    const float cw = 170.0f;
    const float ch = 124.0f;
    const float gapX = 14.0f;
    const float gapY = 16.0f;
    const float imgH = 96.0f;

    if (pageLoading_ && page_.items.empty()) {
        Label(dc, L"正在加载壁纸…", D2D1::RectF(gx, gy, kWidth - gx, gy + 220.0f), 14.0f, 400, muted,
              DWRITE_TEXT_ALIGNMENT_CENTER);
    } else if (!libraryError_.empty()) {
        Label(dc, libraryError_, D2D1::RectF(gx, gy + 60.0f, kWidth - gx, gy + 120.0f), 14.0f, 500,
              Rgba(1.0f, 0.58f, 0.58f, 1.0f), DWRITE_TEXT_ALIGNMENT_CENTER);
        const D2D1_RECT_F retry =
            D2D1::RectF(kWidth * 0.5f - 52.0f, gy + 140.0f, kWidth * 0.5f + 52.0f, gy + 174.0f);
        const int h = AddHot(retry, ActReload, 0, true);
        FillRound(dc, retry, 8.0f, h == hovered_ ? hoverBg : idleBg);
        Label(dc, L"重试", retry, 13.0f, 500, text, DWRITE_TEXT_ALIGNMENT_CENTER);
    } else if (page_.items.empty()) {
        Label(dc, L"这个分类下暂时没有静态壁纸", D2D1::RectF(gx, gy + 80.0f, kWidth - gx, gy + 140.0f), 14.0f, 400, muted,
              DWRITE_TEXT_ALIGNMENT_CENTER);
    } else {
        const int n = std::min<int>(static_cast<int>(page_.items.size()), kMaxCards);
        for (int i = 0; i < n; ++i) {
            const int col = i % kCols;
            const int row = i / kCols;
            const float x = gx + static_cast<float>(col) * (cw + gapX);
            const float y = gy + static_cast<float>(row) * (ch + gapY);
            const D2D1_RECT_F card = D2D1::RectF(x, y, x + cw, y + ch);
            const D2D1_RECT_F img = D2D1::RectF(x, y, x + cw, y + imgH);
            const int h = AddHot(card, ActPickCard, i, !pageLoading_ && downloadingId_ == 0);
            const bool active = i == downloadingIndex_;

            FillRound(dc, card, 10.0f, active ? White(0.10f) : (h == hovered_ ? White(0.09f) : White(0.05f)));
            if (i < static_cast<int>(cardSprites_.size()) && EnsureCardSprite(static_cast<size_t>(i))) {
                const AtlasSprite& sp = cardSprites_[static_cast<size_t>(i)];
                const float bw = static_cast<float>(sp.w);
                const float bh = static_cast<float>(sp.h);
                float srcW = bw;
                float srcH = bw * imgH / cw;
                if (srcH > bh) {
                    srcH = bh;
                    srcW = bh * cw / imgH;
                }
                // 裁剪矩形是精灵内部的像素坐标，由图集换算到页纹理上的源矩形
                const D2D1_RECT_F src = D2D1::RectF((bw - srcW) * 0.5f, (bh - srcH) * 0.5f, (bw + srcW) * 0.5f,
                                                     (bh + srcH) * 0.5f);
                // 缩略图按卡片圆角裁切，避免直角图片顶破圆角卡片
                if (!cardClip_) {
                    if (ID2D1Factory1* factory = renderer_->d2dFactory()) {
                        factory->CreateRoundedRectangleGeometry(
                            D2D1::RoundedRect(D2D1::RectF(0.0f, 0.0f, cw, ch), 10.0f, 10.0f), cardClip_.Put());
                    }
                }
                if (cardClip_) {
                    const D2D1_LAYER_PARAMETERS1 layer = D2D1::LayerParameters1(
                        D2D1::InfiniteRect(), cardClip_.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                        D2D1::Matrix3x2F::Translation(x, y));
                    dc->PushLayer(layer, nullptr);
                    atlas_.Draw(dc, sp, img, 1.0f, &src);
                    dc->PopLayer();
                } else {
                    atlas_.Draw(dc, sp, img, 1.0f, &src);
                }
            } else {
                Label(dc, L"加载中…", img, 11.0f, 400, muted, DWRITE_TEXT_ALIGNMENT_CENTER);
            }
            const OnlineWallpaper& w = page_.items[static_cast<size_t>(i)];
            const std::wstring title = w.title.empty() ? (L"#" + std::to_wstring(w.id)) : w.title;
            Label(dc, title, D2D1::RectF(x + 6.0f, y + imgH + 2.0f, x + cw - 6.0f, y + ch - 2.0f), 11.0f, 400, muted,
                  DWRITE_TEXT_ALIGNMENT_LEADING);
            if (active || h == hovered_) StrokeRound(dc, card, 10.0f, accent, 1.5f);
        }
    }

    // 分页
    const bool canPrev = page_.page > 1 && !pageLoading_;
    const bool canNext = page_.page < page_.pages && !pageLoading_;
    {
        const D2D1_RECT_F prev = D2D1::RectF(28.0f, 548.0f, 118.0f, 580.0f);
        const int h = AddHot(prev, ActPrevPage, 0, canPrev);
        FillRound(dc, prev, 8.0f, (h == hovered_ && canPrev) ? hoverBg : idleBg);
        Label(dc, L"上一页", prev, 13.0f, 400, canPrev ? text : White(0.28f), DWRITE_TEXT_ALIGNMENT_CENTER);

        wchar_t buf[96]{};
        _snwprintf_s(buf, _countof(buf), _TRUNCATE, L"第 %d / %d 页 · 共 %d 张", page_.page, page_.pages, page_.total);
        Label(dc, buf, D2D1::RectF(140.0f, 548.0f, 640.0f, 580.0f), 12.0f, 400, muted, DWRITE_TEXT_ALIGNMENT_CENTER);

        const D2D1_RECT_F next = D2D1::RectF(662.0f, 548.0f, 752.0f, 580.0f);
        const int h2 = AddHot(next, ActNextPage, 0, canNext);
        FillRound(dc, next, 8.0f, (h2 == hovered_ && canNext) ? hoverBg : idleBg);
        Label(dc, L"下一页", next, 13.0f, 400, canNext ? text : White(0.28f), DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    // 状态行
    {
        std::wstring st = statusText_;
        bool err = statusError_;
        if (st.empty() && pageLoading_) {
            st = L"正在加载…";
            err = false;
        }
        if (st.empty()) st = L"点击缩略图即可下载原图并设为桌面壁纸";
        const D2D1_COLOR_F color = statusText_.empty() ? muted : (err ? Rgba(1.0f, 0.62f, 0.62f, 1.0f) : Rgba(0.62f, 0.82f, 0.68f, 1.0f));
        Label(dc, st, D2D1::RectF(28.0f, 592.0f, 752.0f, 616.0f), 12.0f, 400, color, DWRITE_TEXT_ALIGNMENT_LEADING);
    }
    Label(dc, L"壁纸来自 xianer.vip，下载后缓存在本机，不会改动原图", D2D1::RectF(28.0f, kHeight - 40.0f, 752.0f, kHeight - 18.0f),
          11.0f, 400, Rgba(0.45f, 0.50f, 0.60f, 1.0f), DWRITE_TEXT_ALIGNMENT_LEADING);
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
        case ActToggleDock:
            if (actions_.setDockVisible) actions_.setDockVisible(!model_->dockVisible);
            break;
        case ActToggleHideTaskbar:
            if (actions_.setHideTaskbar) actions_.setHideTaskbar(!model_->dockHideTaskbar);
            break;
        case ActRemoveItem: {
            std::vector<DockItem> items = ResolvedItems();
            if (param >= 0 && param < static_cast<int>(items.size())) {
                items.erase(items.begin() + param);
                if (actions_.setDockItems) actions_.setDockItems(std::move(items));
            }
            break;
        }
        case ActAddItem:
            if (actions_.addDockApp) actions_.addDockApp();
            break;
        case ActPickLocal:
            if (actions_.pickLocalWallpaper) actions_.pickLocalWallpaper();
            break;
        case ActSetFit:
            if (param >= 0 && param < WallpaperFitCount() && actions_.setWallpaperFit) {
                actions_.setWallpaperFit(WallpaperFitAt(param));
            }
            break;
        case ActOpenLibrary:
            view_ = View::Library;
            StartWorker();
            LoadPage(1);
            break;
        case ActBackSettings:
            view_ = View::Settings;
            Render();
            break;
        case ActSetSort:
            if (param >= 0 && param < 3 && param != sortIndex_) {
                sortIndex_ = param;
                LoadPage(1);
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
        case ActLogin:
            StartLoginFlow();
            break;
        case ActCancelLogin:
            CancelLoginFlow(true);
            break;
        case ActLogout:
            SubmitLogout();
            break;
        default:
            break;
    }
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
            break;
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
            Hot hot;
            const int found = HitTest(lx, ly, hot);
            if (found != hovered_) {
                hovered_ = found;
                Render();
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            trackingMouse_ = false;
            if (hovered_ != -1) {
                hovered_ = -1;
                Render();
            }
            return 0;
        case WM_LBUTTONUP: {
            const float s = DpiScale();
            const float lx = static_cast<float>(GET_X_LPARAM(lp)) / s;
            const float ly = static_cast<float>(GET_Y_LPARAM(lp)) / s;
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
                Hide();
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
            if (ly >= 0.0f && ly < 56.0f) {
                if (lx >= kWidth - 68.0f) return HTCLIENT;                 // 关闭按钮
                if (view_ == View::Library && lx < 110.0f) return HTCLIENT;  // 返回按钮
                return HTCAPTION;
            }
            return HTCLIENT;
        }
        case WM_NCLBUTTONDBLCLK:
            if (wp == HTCAPTION) return 0;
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

void PanelWindow::LoadPage(int page) {
    if (page < 1) page = 1;
    requestedPage_ = page;
    ++pageGen_;
    pageLoading_ = true;
    libraryError_.clear();
    statusText_.clear();
    statusError_ = false;

    // 丢弃尚未开始的旧缩略图/翻页请求（进行中的下载保留）
    {
        std::lock_guard lk(workerMutex_);
        jobs_.erase(std::remove_if(jobs_.begin(), jobs_.end(),
                                   [](const WorkerJob& j) { return j.kind != JobKind::DownloadFull; }),
                    jobs_.end());
    }

    WorkerJob job;
    job.kind = JobKind::FetchPage;
    job.gen = pageGen_;
    job.url = BuildLibraryUrl(LibraryBaseUrl(), page, kMaxCards, kSortIds[sortIndex_]);
    PushJob(std::move(job));
    Render();
}

void PanelWindow::PickCard(int index) {
    if (pageLoading_ || !libraryError_.empty()) return;
    if (downloadingId_ != 0) return;
    if (index < 0 || index >= static_cast<int>(page_.items.size())) return;

    const OnlineWallpaper& w = page_.items[static_cast<size_t>(index)];
    downloadingIndex_ = index;
    downloadingId_ = w.id;
    statusText_ = L"正在下载：" + (w.title.empty() ? (L"#" + std::to_wstring(w.id)) : w.title);
    statusError_ = false;

    WorkerJob job;
    job.kind = JobKind::DownloadFull;
    job.gen = pageGen_;
    job.index = index;
    job.id = w.id;
    job.title = w.title;
    job.url = w.fullUrl;
    PushJob(std::move(job));
    Render();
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
    const HttpResult http = HttpGet(job.url, kMaxPageBytes);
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
    // 像素长边超过 kThumbEdge 时缩放后缓存，既减少图集占用也够卡片清晰显示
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
                    libraryError_ = r.error;
                    page_ = LibraryPage{};
                    cardSprites_.clear();
                    continue;
                }
                libraryError_.clear();
                page_ = std::move(r.page);
                const size_t n = std::min<size_t>(page_.items.size(), kMaxCards);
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
