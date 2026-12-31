#include "shell/launchpad_window.h"

#include <objbase.h>
#include <shellapi.h>
#include <windowsx.h>

#include <d2d1_1helper.h>

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <utility>

#include "platform/log.h"

namespace xs {
namespace {

constexpr wchar_t kClass[] = L"XianerShell.Launchpad";
constexpr float kWidth = 1240.0f;
constexpr float kHeight = 800.0f;
constexpr int kCols = 7;
constexpr int kRows = 4;
constexpr int kPerPage = kCols * kRows;
constexpr float kCellW = 156.0f;
constexpr float kCellH = 150.0f;
constexpr float kGridX = 74.0f;   // (1240 - 7*156) / 2
constexpr float kGridY = 100.0f;
constexpr float kIconBox = 96.0f;
constexpr float kIconArt = 64.0f;
constexpr float kTileHoverH = 132.0f;
constexpr int kIconPixels = 72;
constexpr UINT kMsgIconReady = WM_APP + 400;
constexpr ULONGLONG kAppsCacheMs = 30000;

D2D1_COLOR_F Rgba(float r, float g, float b, float a) { return D2D1::ColorF(r, g, b, a); }
D2D1_COLOR_F White(float a) { return D2D1::ColorF(1.0f, 1.0f, 1.0f, a); }

ULONGLONG NowTick() { return GetTickCount64(); }

std::wstring Lower(std::wstring s) {
    for (auto& c : s) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    return s;
}

}  // namespace

LaunchpadWindow::LaunchpadWindow(HINSTANCE hinst) : hinst_(hinst) {}

LaunchpadWindow::~LaunchpadWindow() {
    StopWorker();
    ReleaseRenderer();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (hinst_) UnregisterClassW(kClass, hinst_);
}

float LaunchpadWindow::DpiScale() const {
    UINT dpi = hwnd_ ? GetDpiForWindow(hwnd_) : 0;
    if (dpi == 0) dpi = 96;
    return static_cast<float>(dpi) / 96.0f;
}

bool LaunchpadWindow::EnsureWindow() {
    if (hwnd_) return true;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &LaunchpadWindow::WndProc;
    wc.hInstance = hinst_;
    wc.lpszClassName = kClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        log::Line(L"Launchpad: RegisterClassEx failed: %lu", GetLastError());
        return false;
    }
    const DWORD exStyle = WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOPMOST | WS_EX_TOOLWINDOW;
    hwnd_ = CreateWindowExW(exStyle, kClass, L"Xianer Launchpad", WS_POPUP, 0, 0, 100, 100, nullptr, nullptr,
                            hinst_, this);
    if (!hwnd_) log::Line(L"Launchpad: CreateWindowEx failed: %lu", GetLastError());
    return hwnd_ != nullptr;
}

bool LaunchpadWindow::EnsureRenderer() {
    if (renderer_ && surface_.valid()) return true;
    ReleaseRenderer();
    auto renderer = std::make_unique<Renderer>();
    if (!renderer->Init(hwnd_)) {
        log::Line(L"Launchpad: renderer init failed");
        return false;
    }
    if (!text_.Init()) {
        log::Line(L"Launchpad: DirectWrite init failed");
        return false;
    }
    renderer_ = std::move(renderer);
    if (!RecreateSurface()) {
        ReleaseRenderer();
        return false;
    }
    return true;
}

bool LaunchpadWindow::RecreateSurface() {
    if (!renderer_ || !hwnd_) return false;
    surface_.Destroy();
    const float s = DpiScale();
    const UINT w = static_cast<UINT>(std::lround(kWidth * s));
    const UINT h = static_cast<UINT>(std::lround(kHeight * s));
    if (!surface_.Create(*renderer_, w, h)) {
        log::Line(L"Launchpad: surface create failed (%ux%u)", w, h);
        return false;
    }
    return true;
}

void LaunchpadWindow::ReleaseRenderer() {
    icons_.clear();
    surface_.Destroy();
    renderer_.reset();
}

void LaunchpadWindow::PlaceWindow() {
    if (!hwnd_) return;
    const float s = DpiScale();
    const int w = static_cast<int>(std::lround(kWidth * s));
    const int h = static_cast<int>(std::lround(kHeight * s));
    RECT wa{};
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0)) {
        wa = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    }
    const int waW = static_cast<int>(wa.right - wa.left);
    const int waH = static_cast<int>(wa.bottom - wa.top);
    const int x = static_cast<int>(wa.left) + std::max(0, (waW - w) / 2);
    const int y = static_cast<int>(wa.top) + std::max(0, (waH - h) / 2);
    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE);
}

// ---------------------------------------------------------------------------
// 应用列表与分页
// ---------------------------------------------------------------------------

void LaunchpadWindow::EnsureApps() {
    const ULONGLONG now = NowTick();
    if (!apps_.empty() && appsScannedAt_ != 0 && now - appsScannedAt_ < kAppsCacheMs) return;
    apps_ = ScanStartMenuApps();
    appsScannedAt_ = now;
    log::Line(L"Launchpad: scanned %zu start menu apps", apps_.size());
}

void LaunchpadWindow::ApplyFilter() {
    order_.clear();
    const std::wstring q = Lower(query_);
    order_.reserve(apps_.size());
    for (int i = 0; i < static_cast<int>(apps_.size()); ++i) {
        if (q.empty() || Lower(apps_[static_cast<size_t>(i)].name).find(q) != std::wstring::npos) {
            order_.push_back(i);
        }
    }
    const int pages = PageCount();
    if (page_ >= pages) page_ = pages - 1;
    if (page_ < 0) page_ = 0;
}

int LaunchpadWindow::PageCount() const {
    if (order_.empty()) return 1;
    return (static_cast<int>(order_.size()) + kPerPage - 1) / kPerPage;
}

void LaunchpadWindow::SetPage(int page) {
    const int pages = PageCount();
    if (page < 0) page = pages - 1;
    if (page >= pages) page = 0;
    if (page == page_) return;
    page_ = page;
    hovered_ = -1;
    EnsurePageIcons();
    Render();
}

void LaunchpadWindow::EnsurePageIcons() {
    if (!renderer_ || !visible_) return;
    const int begin = page_ * kPerPage;
    const int end = std::min<int>(begin + kPerPage, static_cast<int>(order_.size()));
    for (int pos = begin; pos < end; ++pos) {
        const int appIndex = order_[static_cast<size_t>(pos)];
        if (icons_.find(appIndex) != icons_.end()) continue;
        if (!requested_.insert(appIndex).second) continue;
        IconJob job;
        job.generation = iconGen_;
        job.index = appIndex;
        job.path = apps_[static_cast<size_t>(appIndex)].path;
        {
            std::lock_guard lk(iconMutex_);
            jobs_.push_back(std::move(job));
        }
        iconCv_.notify_one();
    }
}

void LaunchpadWindow::HandleQueryChar(wchar_t ch) {
    if (ch < 0x20 || ch == 0x7F) return;
    if (query_.size() >= 32) return;
    query_.push_back(ch);
    page_ = 0;
    hovered_ = -1;
    ApplyFilter();
    EnsurePageIcons();
    Render();
}

void LaunchpadWindow::HandleQueryBackspace() {
    if (query_.empty()) return;
    if (query_.size() >= 2) {
        const wchar_t last = query_.back();
        const wchar_t prev = query_[query_.size() - 2];
        if (last >= 0xDC00 && last <= 0xDFFF && prev >= 0xD800 && prev <= 0xDBFF) query_.pop_back();
    }
    query_.pop_back();
    page_ = 0;
    hovered_ = -1;
    ApplyFilter();
    EnsurePageIcons();
    Render();
}

void LaunchpadWindow::Launch(int itemIndex) {
    if (itemIndex < 0 || itemIndex >= static_cast<int>(apps_.size())) return;
    const AppEntry& app = apps_[static_cast<size_t>(itemIndex)];
    const HINSTANCE r = ShellExecuteW(nullptr, L"open", app.path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    log::Line(L"Launchpad: launch '%ls' -> %lld", app.path.c_str(), static_cast<long long>(reinterpret_cast<INT_PTR>(r)));
    Hide();
}

// ---------------------------------------------------------------------------
// 图标线程
// ---------------------------------------------------------------------------

void LaunchpadWindow::StartWorker() {
    if (workerThread_.joinable()) return;
    {
        std::lock_guard lk(iconMutex_);
        workerStop_ = false;
    }
    workerThread_ = std::thread([this]() { WorkerMain(); });
}

void LaunchpadWindow::StopWorker() {
    {
        std::lock_guard lk(iconMutex_);
        workerStop_ = true;
        jobs_.clear();
    }
    iconCv_.notify_all();
    if (workerThread_.joinable()) workerThread_.join();
    std::lock_guard lk(iconMutex_);
    ready_.clear();
}

void LaunchpadWindow::WorkerMain() {
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    for (;;) {
        IconJob job;
        {
            std::unique_lock lk(iconMutex_);
            iconCv_.wait(lk, [this]() { return workerStop_ || !jobs_.empty(); });
            if (workerStop_) break;
            job = std::move(jobs_.front());
            jobs_.pop_front();
        }
        IconPixels px;
        auto cached = iconCache_.find(job.path);
        if (cached != iconCache_.end()) {
            px = cached->second;
        } else {
            ExtractShellIcon(job.path, kIconPixels, px);
            if (!px.empty()) iconCache_[job.path] = px;  // 进程内缓存，重开启动台不再提取
        }
        IconReady readyItem;
        readyItem.generation = job.generation;
        readyItem.index = job.index;
        readyItem.path = std::move(job.path);
        readyItem.px = std::move(px);
        bool post = false;
        {
            std::lock_guard lk(iconMutex_);
            if (workerStop_) break;
            ready_.push_back(std::move(readyItem));
            post = true;
        }
        if (post && hwnd_) PostMessageW(hwnd_, kMsgIconReady, 0, 0);
    }
    if (SUCCEEDED(hr)) CoUninitialize();
}

void LaunchpadWindow::OnIconReady() {
    std::deque<IconReady> batch;
    {
        std::lock_guard lk(iconMutex_);
        batch.swap(ready_);
    }
    if (!renderer_) return;
    bool needRender = false;
    for (IconReady& r : batch) {
        if (r.generation != iconGen_) continue;  // 窗口已关闭/重开，旧结果丢弃
        if (r.px.empty()) continue;
        const D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
        ComPtr<ID2D1Bitmap> bmp;
        const HRESULT hr = renderer_->dc()->CreateBitmap(
            D2D1::SizeU(static_cast<UINT>(r.px.width), static_cast<UINT>(r.px.height)), r.px.bgra.data(),
            static_cast<UINT32>(r.px.width) * 4, &props, bmp.Put());
        if (FAILED(hr)) continue;
        icons_[r.index] = std::move(bmp);
        needRender = true;
    }
    if (needRender) Render();
}

// ---------------------------------------------------------------------------
// 显示 / 隐藏
// ---------------------------------------------------------------------------

void LaunchpadWindow::Show() {
    if (!EnsureWindow()) return;
    PlaceWindow();
    if (!EnsureRenderer()) return;
    StartWorker();
    if (!visible_) {
        ShowWindow(hwnd_, SW_SHOW);
        visible_ = true;
    }
    SetForegroundWindow(hwnd_);
    SetFocus(hwnd_);

    query_.clear();
    page_ = 0;
    hovered_ = -1;
    ++iconGen_;
    requested_.clear();
    {
        std::lock_guard lk(iconMutex_);
        jobs_.clear();
        ready_.clear();
    }
    EnsureApps();
    ApplyFilter();
    Render();
    EnsurePageIcons();
}

void LaunchpadWindow::Hide() {
    if (!hwnd_) return;
    const bool wasVisible = visible_;
    ++iconGen_;
    requested_.clear();
    {
        std::lock_guard lk(iconMutex_);
        jobs_.clear();
    }
    ReleaseRenderer();
    ShowWindow(hwnd_, SW_HIDE);
    visible_ = false;
    hovered_ = -1;
    trackingMouse_ = false;
    if (wasVisible) {
        SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
        log::Line(L"Launchpad: hidden");
    }
}

void LaunchpadWindow::Toggle() {
    if (visible_) {
        Hide();
    } else {
        Show();
    }
}

// ---------------------------------------------------------------------------
// 绘制
// ---------------------------------------------------------------------------

void LaunchpadWindow::FillRound(ID2D1DeviceContext* dc, const D2D1_RECT_F& rect, float radius,
                                const D2D1_COLOR_F& color) {
    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(dc->CreateSolidColorBrush(color, brush.Put()))) return;
    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(rect, radius, radius);
    dc->FillRoundedRectangle(&rr, brush.Get());
}

void LaunchpadWindow::StrokeRound(ID2D1DeviceContext* dc, const D2D1_RECT_F& rect, float radius,
                                  const D2D1_COLOR_F& color, float width) {
    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(dc->CreateSolidColorBrush(color, brush.Put()))) return;
    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(rect, radius, radius);
    dc->DrawRoundedRectangle(&rr, brush.Get(), width);
}

void LaunchpadWindow::Label(ID2D1DeviceContext* dc, const std::wstring& text, const D2D1_RECT_F& rect, float size,
                            int weight, const D2D1_COLOR_F& color, DWRITE_TEXT_ALIGNMENT align) {
    IDWriteTextFormat* fmt = text_.Format(size, weight, align, false);
    text_.Draw(dc, text, rect, fmt, color);
}

int LaunchpadWindow::AddHot(const D2D1_RECT_F& rect, int kind, int index) {
    hots_.push_back(Hot{rect, kind, index});
    return static_cast<int>(hots_.size()) - 1;
}

int LaunchpadWindow::HitTest(float lx, float ly) const {
    for (size_t i = 0; i < hots_.size(); ++i) {
        const Hot& h = hots_[i];
        if (lx >= h.rect.left && lx <= h.rect.right && ly >= h.rect.top && ly <= h.rect.bottom) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void LaunchpadWindow::Render() {
    if (!renderer_ || !surface_.valid()) return;
    if (!surface_.BeginDraw()) return;
    ID2D1DeviceContext* dc = surface_.dc();
    const float s = DpiScale();
    dc->SetDpi(96.0f * s, 96.0f * s);

    hots_.clear();
    FillRound(dc, D2D1::RectF(0.5f, 0.5f, kWidth - 0.5f, kHeight - 0.5f), 18.0f, Rgba(0.055f, 0.063f, 0.086f, 0.985f));
    StrokeRound(dc, D2D1::RectF(0.5f, 0.5f, kWidth - 0.5f, kHeight - 0.5f), 18.0f, White(0.10f), 1.0f);

    const D2D1_COLOR_F text = Rgba(0.92f, 0.94f, 0.98f, 1.0f);
    const D2D1_COLOR_F muted = Rgba(0.60f, 0.65f, 0.75f, 1.0f);
    const D2D1_COLOR_F accent = Rgba(0.30f, 0.54f, 0.98f, 1.0f);

    // 标题
    Label(dc, L"启动台", D2D1::RectF(48.0f, 20.0f, 320.0f, 64.0f), 22.0f, 600, text, DWRITE_TEXT_ALIGNMENT_LEADING);
    Label(dc, std::to_wstring(apps_.size()) + L" 个应用", D2D1::RectF(170.0f, 28.0f, 330.0f, 60.0f), 12.0f, 400,
          muted, DWRITE_TEXT_ALIGNMENT_LEADING);

    // 搜索框
    const D2D1_RECT_F searchBox = D2D1::RectF(330.0f, 22.0f, 900.0f, 64.0f);
    FillRound(dc, searchBox, 12.0f, White(0.06f));
    StrokeRound(dc, searchBox, 12.0f, query_.empty() ? White(0.10f) : Rgba(0.36f, 0.60f, 1.0f, 0.85f), 1.0f);
    if (query_.empty()) {
        Label(dc, L"直接输入文字搜索应用…", D2D1::RectF(350.0f, 22.0f, 880.0f, 64.0f), 15.0f, 400, muted,
              DWRITE_TEXT_ALIGNMENT_LEADING);
    } else {
        Label(dc, query_, D2D1::RectF(350.0f, 22.0f, 880.0f, 64.0f), 15.0f, 500, text, DWRITE_TEXT_ALIGNMENT_LEADING);
    }

    // 关闭按钮
    const D2D1_RECT_F close = D2D1::RectF(kWidth - 64.0f, 20.0f, kWidth - 28.0f, 56.0f);
    const int hClose = AddHot(close, HotClose, 0);
    FillRound(dc, close, 8.0f, hClose == hovered_ ? White(0.14f) : White(0.07f));
    Label(dc, L"×", close, 18.0f, 400, White(0.86f), DWRITE_TEXT_ALIGNMENT_CENTER);

    // 内容
    if (apps_.empty()) {
        Label(dc, L"没有在开始菜单里找到应用快捷方式", D2D1::RectF(0.0f, 320.0f, kWidth, 380.0f), 16.0f, 500, muted,
              DWRITE_TEXT_ALIGNMENT_CENTER);
    } else if (order_.empty()) {
        Label(dc, L"没有匹配“" + query_ + L"”的应用", D2D1::RectF(0.0f, 320.0f, kWidth, 380.0f), 16.0f, 500, muted,
              DWRITE_TEXT_ALIGNMENT_CENTER);
    } else {
        const int begin = page_ * kPerPage;
        const int end = std::min<int>(begin + kPerPage, static_cast<int>(order_.size()));
        for (int pos = begin; pos < end; ++pos) {
            const int slot = pos - begin;
            const int col = slot % kCols;
            const int row = slot / kCols;
            const float x = kGridX + static_cast<float>(col) * kCellW;
            const float y = kGridY + static_cast<float>(row) * kCellH;
            const D2D1_RECT_F tile = D2D1::RectF(x, y, x + kCellW, y + kTileHoverH);
            const int h = AddHot(tile, HotLaunch, order_[static_cast<size_t>(pos)]);
            const bool hov = h == hovered_;
            if (hov) FillRound(dc, tile, 16.0f, White(0.06f));

            const D2D1_RECT_F box = D2D1::RectF(x + (kCellW - kIconBox) * 0.5f, y + 6.0f,
                                               x + (kCellW + kIconBox) * 0.5f, y + 6.0f + kIconBox);
            FillRound(dc, box, 20.0f, hov ? White(0.13f) : White(0.07f));

            const int appIndex = order_[static_cast<size_t>(pos)];
            auto it = icons_.find(appIndex);
            if (it != icons_.end() && it->second) {
                const float ix = x + (kCellW - kIconArt) * 0.5f;
                const float iy = y + 6.0f + (kIconBox - kIconArt) * 0.5f;
                dc->DrawBitmap(it->second.Get(), D2D1::RectF(ix, iy, ix + kIconArt, iy + kIconArt), 1.0f,
                               D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            }
            const std::wstring& name = apps_[static_cast<size_t>(appIndex)].name;
            Label(dc, name, D2D1::RectF(x + 6.0f, y + 106.0f, x + kCellW - 6.0f, y + 130.0f), 12.0f, 400,
                  hov ? White(0.96f) : Rgba(0.82f, 0.86f, 0.93f, 1.0f), DWRITE_TEXT_ALIGNMENT_CENTER);
        }
    }

    // 分页圆点
    const int pages = PageCount();
    if (pages > 1) {
        const float cy = 724.0f;
        const float startX = kWidth * 0.5f - static_cast<float>(pages - 1) * 11.0f;
        for (int i = 0; i < pages; ++i) {
            const float cx = startX + static_cast<float>(i) * 22.0f;
            const D2D1_RECT_F dot = D2D1::RectF(cx - 10.0f, cy - 10.0f, cx + 10.0f, cy + 10.0f);
            const int h = AddHot(dot, HotPage, i);
            const bool active = i == page_;
            ComPtr<ID2D1SolidColorBrush> brush;
            const D2D1_COLOR_F color = active ? accent : (h == hovered_ ? White(0.55f) : White(0.22f));
            if (SUCCEEDED(dc->CreateSolidColorBrush(color, brush.Put()))) {
                dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 5.0f, 5.0f), brush.Get());
            }
        }
    }

    Label(dc, L"输入文字搜索 · ← → 或滚轮翻页 · 回车启动第一个结果 · Esc 关闭",
          D2D1::RectF(0.0f, 752.0f, kWidth, 778.0f), 12.0f, 400, Rgba(0.45f, 0.50f, 0.60f, 1.0f),
          DWRITE_TEXT_ALIGNMENT_CENTER);

    surface_.EndDraw();
    renderer_->Commit();
}

// ---------------------------------------------------------------------------
// 窗口过程
// ---------------------------------------------------------------------------

LRESULT CALLBACK LaunchpadWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    LaunchpadWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<LaunchpadWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<LaunchpadWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->Dispatch(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT LaunchpadWindow::Dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case kMsgIconReady:
            OnIconReady();
            return 0;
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
            const int found = HitTest(static_cast<float>(GET_X_LPARAM(lp)) / s, static_cast<float>(GET_Y_LPARAM(lp)) / s);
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
            const int idx = HitTest(static_cast<float>(GET_X_LPARAM(lp)) / s, static_cast<float>(GET_Y_LPARAM(lp)) / s);
            if (idx >= 0 && idx < static_cast<int>(hots_.size())) {
                const Hot hot = hots_[static_cast<size_t>(idx)];
                hovered_ = -1;
                if (hot.kind == HotLaunch) {
                    Launch(hot.index);
                } else if (hot.kind == HotPage) {
                    SetPage(hot.index);
                } else if (hot.kind == HotClose) {
                    Hide();
                }
            }
            return 0;
        }
        case WM_MOUSEWHEEL: {
            const short delta = GET_WHEEL_DELTA_WPARAM(wp);
            if (delta > 0) {
                SetPage(page_ - 1);
            } else if (delta < 0) {
                SetPage(page_ + 1);
            }
            return 0;
        }
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT && hovered_ >= 0) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
            break;
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) {
                if (!query_.empty()) {
                    query_.clear();
                    page_ = 0;
                    hovered_ = -1;
                    ApplyFilter();
                    EnsurePageIcons();
                    Render();
                } else {
                    Hide();
                }
                return 0;
            }
            if (wp == VK_LEFT) {
                SetPage(page_ - 1);
                return 0;
            }
            if (wp == VK_RIGHT) {
                SetPage(page_ + 1);
                return 0;
            }
            if (wp == VK_BACK) {
                HandleQueryBackspace();
                return 0;
            }
            if (wp == VK_RETURN) {
                if (!order_.empty()) Launch(order_.front());
                return 0;
            }
            if (wp == VK_NEXT) {
                SetPage(page_ + 1);
                return 0;
            }
            if (wp == VK_PRIOR) {
                SetPage(page_ - 1);
                return 0;
            }
            break;
        case WM_CHAR:
            HandleQueryChar(static_cast<wchar_t>(wp));
            return 0;
        case WM_MOUSEACTIVATE:
            return MA_ACTIVATE;
        case WM_DPICHANGED:
        case WM_DISPLAYCHANGE:
            if (visible_ && renderer_) {
                PlaceWindow();
                if (RecreateSurface()) {
                    icons_.clear();
                    requested_.clear();
                    Render();
                    EnsurePageIcons();
                }
            }
            return 0;
        case WM_CLOSE:
            Hide();
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace xs
