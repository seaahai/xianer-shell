#include "shell/island_window.h"

#include <d2d1_1helper.h>
#include <objbase.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

#include "platform/log.h"

namespace xs {
namespace {

constexpr wchar_t kIslandClass[] = L"XianerShell.Island";

// 逻辑像素（96 DPI）
constexpr float kSliverW = 168.0f;
constexpr float kSliverH = 36.0f;
constexpr float kCapsuleW = 360.0f;
constexpr float kCapsuleH = 56.0f;
constexpr float kExpandedW = 440.0f;
constexpr float kExpandedH = 172.0f;
constexpr float kTopMargin = 10.0f;

constexpr UINT kMsgMedia = WM_APP + 501;
constexpr UINT kMsgSpectrum = WM_APP + 502;
constexpr UINT_PTR kTimerClock = 1;
constexpr UINT_PTR kTimerCollapse = 2;

const float kBtnY = 88.0f;      // 展开态媒体按钮圆心（逻辑 y）
const float kBtnR = 17.0f;      // 按钮圆半径
const float kBtnHitR = 21.0f;   // 命中半径（略大一点好点）

float BtnX(float W, int which) {
    switch (which) {
        case 0:
            return W - 146.0f;
        case 1:
            return W - 98.0f;
        default:
            return W - 50.0f;
    }
}

D2D1_COLOR_F Rgba(float r, float g, float b, float a) { return D2D1::ColorF(r, g, b, a); }

}  // namespace

const wchar_t* IslandWindow::StateName(State s) {
    switch (s) {
        case State::Sliver:
            return L"sliver";
        case State::Capsule:
            return L"capsule";
        case State::Expanded:
            return L"expanded";
    }
    return L"?";
}

IslandWindow::IslandWindow(HINSTANCE hinst) : hinst_(hinst) {}

IslandWindow::~IslandWindow() {
    if (hwnd_) {
        if (clockTimer_) KillTimer(hwnd_, clockTimer_);
        if (collapseTimer_) KillTimer(hwnd_, collapseTimer_);
    }
    clockTimer_ = 0;
    collapseTimer_ = 0;
    media_.Stop();
    spectrum_.Stop();
    ReleaseRenderer();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (hinst_) UnregisterClassW(kIslandClass, hinst_);
}

float IslandWindow::DpiScale() const { return UiScaleForDpi(dpi_); }

void IslandWindow::ResolveMonitor(bool logChange) {
    bool found = false;
    MonitorInfo m = FindMonitor(monitorDevice_, &found);
    if (!found && !monitorDevice_.empty()) {
        log::Line(L"Island: monitor '%ls' not available, falling back to primary '%ls'", monitorDevice_.c_str(),
                  m.device.c_str());
    }
    monitor_ = std::move(m);
    const UINT newDpi = monitor_.dpiX ? monitor_.dpiX : 96;
    if (logChange || newDpi != dpi_) {
        log::Line(L"Island: monitor '%ls' %dx%d @ %u DPI (scale %.2f)", monitor_.device.c_str(),
                  RectWidth(monitor_.bounds), RectHeight(monitor_.bounds), newDpi, UiScaleForDpi(newDpi));
    }
    dpi_ = newDpi;
}

bool IslandWindow::MonitorRect(RECT* out) const {
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (monitor_.handle && GetMonitorInfoW(monitor_.handle, &mi)) {
        *out = mi.rcMonitor;
        return true;
    }
    if (monitor_.handle) *out = monitor_.bounds;
    else *out = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    return false;
}

float IslandWindow::LogicalWidth(State s) const {
    switch (s) {
        case State::Sliver:
            return kSliverW;
        case State::Capsule:
            return kCapsuleW;
        case State::Expanded:
            return kExpandedW;
    }
    return kSliverW;
}

float IslandWindow::LogicalHeight(State s) const {
    switch (s) {
        case State::Sliver:
            return kSliverH;
        case State::Capsule:
            return kCapsuleH;
        case State::Expanded:
            return kExpandedH;
    }
    return kSliverH;
}

bool IslandWindow::Create() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &IslandWindow::WndProc;
    wc.hInstance = hinst_;
    wc.lpszClassName = kIslandClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!RegisterClassExW(&wc)) {
        log::Line(L"Island: RegisterClassEx failed: %lu", GetLastError());
        return false;
    }
    const DWORD exStyle = WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    hwnd_ = CreateWindowExW(exStyle, kIslandClass, L"Xianer Island", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, hinst_,
                            this);
    if (!hwnd_) {
        log::Line(L"Island: CreateWindowEx failed: %lu", GetLastError());
        return false;
    }
    ResolveMonitor(true);
    return true;
}

void IslandWindow::SetMonitor(const std::wstring& device) {
    if (monitorDevice_ == device) return;
    monitorDevice_ = device;
    if (!hwnd_) return;
    ResolveMonitor(true);
    if (visible_ && renderer_) {
        ApplyGeometry();
        Render();
    }
}

bool IslandWindow::EnsureRenderer() {
    if (!renderer_) {
        renderer_ = std::make_unique<Renderer>();
        if (!renderer_->Init(hwnd_)) {
            log::Line(L"Island: renderer init failed");
            renderer_.reset();
            return false;
        }
    }
    if (!textReady_) textReady_ = text_.Init();
    return true;
}

void IslandWindow::ReleaseRenderer() {
    surface_.Destroy();
    renderer_.reset();
}

void IslandWindow::SetSurfaceStyle(const SurfaceSettings& style) {
    if (style.opacity == style_.opacity && style.offsetX == style_.offsetX && style.offsetY == style_.offsetY) {
        return;
    }
    style_ = style;
    if (!hwnd_ || !renderer_) return;
    ApplyGeometry();
    if (visible_) Render();
    log::Line(L"Island: surface '%ls' offset %d,%d", style_.opacity.c_str(), style_.offsetX, style_.offsetY);
}

void IslandWindow::ApplyGeometry() {
    if (!hwnd_ || !renderer_) return;
    const float s = DpiScale();
    const UINT pw = static_cast<UINT>(std::lround(LogicalWidth(state_) * s));
    const UINT ph = static_cast<UINT>(std::lround(LogicalHeight(state_) * s));
    RECT area{};
    MonitorRect(&area);
    int x = area.left + (RectWidth(area) - static_cast<int>(pw)) / 2;
    if (static_cast<int>(pw) > RectWidth(area)) x = area.left;
    int y = area.top + static_cast<int>(std::lround(kTopMargin * s));
    // 桌面美化里的位置调整：逻辑像素偏移，并始终收拢在所在显示器内
    x += static_cast<int>(std::lround(style_.offsetX * s));
    y += static_cast<int>(std::lround(style_.offsetY * s));
    // 安全收拢：窗口始终留在目标显示器内（超高/超宽时贴左上角）
    x = std::max<int>(area.left, std::min<int>(x, area.right - static_cast<int>(pw)));
    y = std::max<int>(area.top, std::min<int>(y, area.bottom - static_cast<int>(ph)));
    if (static_cast<int>(pw) >= RectWidth(area)) x = area.left;
    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, static_cast<int>(pw), static_cast<int>(ph), SWP_NOACTIVATE);

    if (!surface_.valid() || surface_.width() != pw || surface_.height() != ph) {
        surface_.Destroy();
        if (!surface_.Create(*renderer_, pw, ph)) {
            log::Line(L"Island: surface create failed (%ux%u)", pw, ph);
        }
    }
}

void IslandWindow::Show() {
    if (!hwnd_) return;
    if (visible_) return;
    if (!EnsureRenderer()) return;
    visible_ = true;
    trackingMouse_ = false;
    state_ = State::Sliver;
    mediaState_ = MediaState{};
    std::memset(bands_, 0, sizeof(bands_));
    std::memset(drawnBands_, 0, sizeof(drawnBands_));
    ApplyGeometry();
    if (clockTimer_) KillTimer(hwnd_, clockTimer_);
    clockTimer_ = SetTimer(hwnd_, kTimerClock, 1000, nullptr);
    media_.Start(hwnd_, kMsgMedia);
    spectrum_.Start(hwnd_, kMsgSpectrum);
    lastHour_ = lastMinute_ = lastDay_ = -1;
    UpdateClockAndStats(true);
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    Render();
    log::Line(L"Island: shown");
}

void IslandWindow::Hide() {
    if (!hwnd_ || !visible_) return;
    if (clockTimer_) KillTimer(hwnd_, clockTimer_);
    clockTimer_ = 0;
    if (collapseTimer_) KillTimer(hwnd_, collapseTimer_);
    collapseTimer_ = 0;
    media_.Stop();
    spectrum_.Stop();
    ShowWindow(hwnd_, SW_HIDE);
    visible_ = false;
    trackingMouse_ = false;
    state_ = State::Sliver;
    ReleaseRenderer();
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
    log::Line(L"Island: hidden");
}

void IslandWindow::Toggle() {
    if (visible_) {
        Hide();
    } else {
        Show();
    }
}

void IslandWindow::StartCollapse(UINT ms) {
    if (!hwnd_) return;
    if (collapseTimer_) KillTimer(hwnd_, collapseTimer_);
    collapseTimer_ = SetTimer(hwnd_, kTimerCollapse, ms, nullptr);
}

void IslandWindow::CancelCollapse() {
    if (collapseTimer_ && hwnd_) KillTimer(hwnd_, collapseTimer_);
    collapseTimer_ = 0;
}

void IslandWindow::SetState(State next) {
    if (state_ == next) return;
    const State prev = state_;
    state_ = next;
    if (!visible_ || !renderer_) return;
    ApplyGeometry();
    if (next == State::Expanded) {
        spectrum_.TakeBands(bands_, kSpectrumBands);
        std::memcpy(drawnBands_, bands_, sizeof(bands_));
    }
    log::Line(L"Island: state %ls -> %ls (%gx%g logical)", StateName(prev), StateName(next),
              static_cast<double>(LogicalWidth(next)), static_cast<double>(LogicalHeight(next)));
    Render();
}

void IslandWindow::UpdateClockAndStats(bool force) {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    bool changed = false;
    if (force || st.wHour != lastHour_ || st.wMinute != lastMinute_ || st.wDay != lastDay_) {
        lastHour_ = st.wHour;
        lastMinute_ = st.wMinute;
        lastDay_ = st.wDay;
        clockText_ = IslandFormatClock(st);
        dateText_ = IslandFormatDate(st);
        changed = true;
    }
    if (state_ == State::Expanded) {
        stats_ = sysmon_.Sample();
        const std::wstring cpu = IslandFormatStatsLine(stats_);
        const std::wstring net = L"↓ " + FormatNetRate(stats_.netRecvBytesPerSec) + L"  ↑ " +
                                 FormatNetRate(stats_.netSendBytesPerSec);
        const std::wstring disk = IslandFormatDiskLine(stats_);
        if (cpu != cpuText_ || net != netText_ || disk != diskText_) {
            cpuText_ = cpu;
            netText_ = net;
            diskText_ = disk;
            changed = true;
        }
    }
    if (changed && visible_) Render();
}

bool IslandWindow::HitMediaButton(float lx, float ly, int* which) const {
    if (state_ != State::Expanded || !mediaState_.present) return false;
    const float W = LogicalWidth(State::Expanded);
    for (int i = 0; i < 3; ++i) {
        const float dx = lx - BtnX(W, i);
        const float dy = ly - kBtnY;
        if (dx * dx + dy * dy <= kBtnHitR * kBtnHitR) {
            if (which) *which = i;
            return true;
        }
    }
    return false;
}

void IslandWindow::DrawMediaButtons(ID2D1DeviceContext* dc, float W, float H, float s, ID2D1SolidColorBrush* brush) {
    (void)H;
    (void)s;
    if (!renderer_ || !dc || !brush) return;

    auto fillTriangle = [&](float cx, float cy, float hw, float hh, bool pointRight) {
        ComPtr<ID2D1PathGeometry> geo;
        if (FAILED(renderer_->d2dFactory()->CreatePathGeometry(geo.Put())) || !geo) return;
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(geo->Open(sink.Put())) || !sink) return;
        if (pointRight) {
            sink->BeginFigure(D2D1::Point2F(cx - hw, cy - hh), D2D1_FIGURE_BEGIN_FILLED);
            sink->AddLine(D2D1::Point2F(cx + hw, cy));
            sink->AddLine(D2D1::Point2F(cx - hw, cy + hh));
        } else {
            sink->BeginFigure(D2D1::Point2F(cx + hw, cy - hh), D2D1_FIGURE_BEGIN_FILLED);
            sink->AddLine(D2D1::Point2F(cx - hw, cy));
            sink->AddLine(D2D1::Point2F(cx + hw, cy + hh));
        }
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        sink->Close();
        dc->FillGeometry(geo.Get(), brush);
    };

    for (int i = 0; i < 3; ++i) {
        const float cx = BtnX(W, i);
        const float cy = kBtnY;
        brush->SetColor(Rgba(1.0f, 1.0f, 1.0f, 0.10f));
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), kBtnR, kBtnR), brush);
        brush->SetColor(Rgba(1.0f, 1.0f, 1.0f, 0.22f));
        dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), kBtnR, kBtnR), brush, 1.0f);

        brush->SetColor(Rgba(1.0f, 1.0f, 1.0f, 0.92f));
        if (i == 0) {
            // 上一首：左三角 + 左侧竖条
            fillTriangle(cx + 2.0f, cy, 5.5f, 6.0f, false);
            dc->FillRectangle(D2D1::RectF(cx - 8.5f, cy - 6.0f, cx - 6.2f, cy + 6.0f), brush);
        } else if (i == 2) {
            fillTriangle(cx - 2.0f, cy, 5.5f, 6.0f, true);
            dc->FillRectangle(D2D1::RectF(cx + 6.2f, cy - 6.0f, cx + 8.5f, cy + 6.0f), brush);
        } else if (mediaState_.playing) {
            // 暂停：两条竖条
            dc->FillRectangle(D2D1::RectF(cx - 5.0f, cy - 6.0f, cx - 1.6f, cy + 6.0f), brush);
            dc->FillRectangle(D2D1::RectF(cx + 1.6f, cy - 6.0f, cx + 5.0f, cy + 6.0f), brush);
        } else {
            // 播放：右三角
            fillTriangle(cx + 1.2f, cy, 5.8f, 6.5f, true);
        }
    }
}

void IslandWindow::Render() {
    if (!renderer_ || !surface_.valid() || !textReady_) return;
    if (!surface_.BeginDraw()) return;
    ID2D1DeviceContext* dc = surface_.dc();
    const float s = DpiScale();
    const float W = LogicalWidth(state_);
    const float H = LogicalHeight(state_);
    dc->SetTransform(D2D1::Matrix3x2F::Scale(s, s));

    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(dc->CreateSolidColorBrush(Rgba(1.0f, 1.0f, 1.0f, 1.0f), brush.Put()))) {
        surface_.EndDraw();
        return;
    }

    // 胶囊背景（透明度由桌面美化逐项设置：完全透明时不画背景，只留内容）
    const float bgFactor = SurfaceOpacityFactor(style_.opacity);
    if (bgFactor > 0.0f) {
        const float radius = (H - 1.0f) * 0.5f;
        const D2D1_ROUNDED_RECT body =
            D2D1::RoundedRect(D2D1::RectF(0.5f, 0.5f, W - 0.5f, H - 0.5f), radius, radius);
        brush->SetColor(Rgba(0.07f, 0.08f, 0.11f, 0.82f * bgFactor));
        dc->FillRoundedRectangle(&body, brush.Get());
        brush->SetColor(Rgba(1.0f, 1.0f, 1.0f, 0.16f * bgFactor));
        dc->DrawRoundedRectangle(&body, brush.Get(), 1.0f);
    }

    auto text = [&](const std::wstring& str, float size, int weight, const D2D1_RECT_F& rect, const D2D1_COLOR_F& color,
                    DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING) {
        IDWriteTextFormat* fmt = text_.Format(size, weight, align);
        text_.Draw(dc, str, rect, fmt, color);
    };

    if (state_ == State::Sliver) {
        if (mediaState_.present) {
            brush->SetColor(mediaState_.playing ? Rgba(0.32f, 0.86f, 0.50f, 0.95f) : Rgba(1.0f, 1.0f, 1.0f, 0.45f));
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(24.0f, H * 0.5f), 3.2f, 3.2f), brush.Get());
        }
        text(clockText_, 15.0f, 600, D2D1::RectF(0.0f, 0.0f, W, H), Rgba(0.96f, 0.97f, 1.0f, 0.96f),
             DWRITE_TEXT_ALIGNMENT_CENTER);
    } else if (state_ == State::Capsule) {
        text(clockText_, 21.0f, 600, D2D1::RectF(18.0f, 3.0f, 150.0f, 33.0f), Rgba(0.96f, 0.97f, 1.0f, 0.96f));
        text(dateText_, 10.5f, 400, D2D1::RectF(18.0f, 31.0f, 160.0f, 50.0f), Rgba(1.0f, 1.0f, 1.0f, 0.68f));
        if (mediaState_.present) {
            brush->SetColor(mediaState_.playing ? Rgba(0.32f, 0.86f, 0.50f, 0.95f) : Rgba(1.0f, 1.0f, 1.0f, 0.45f));
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(158.0f, 28.0f), 3.2f, 3.2f), brush.Get());
            text(mediaState_.title, 13.5f, 600, D2D1::RectF(170.0f, 7.0f, W - 18.0f, 28.0f),
                 Rgba(0.96f, 0.97f, 1.0f, 0.95f));
            text(mediaState_.artist.empty() ? mediaState_.app : mediaState_.artist, 10.5f, 400,
                 D2D1::RectF(170.0f, 28.0f, W - 18.0f, 47.0f), Rgba(1.0f, 1.0f, 1.0f, 0.66f));
        }
    } else {
        // Expanded
        text(clockText_, 26.0f, 600, D2D1::RectF(20.0f, 10.0f, 180.0f, 48.0f), Rgba(0.96f, 0.97f, 1.0f, 0.97f));
        text(dateText_, 11.0f, 400, D2D1::RectF(20.0f, 47.0f, 190.0f, 66.0f), Rgba(1.0f, 1.0f, 1.0f, 0.70f));
        text(cpuText_, 11.5f, 500, D2D1::RectF(W - 250.0f, 10.0f, W - 20.0f, 27.0f), Rgba(1.0f, 1.0f, 1.0f, 0.90f),
             DWRITE_TEXT_ALIGNMENT_TRAILING);
        text(netText_, 10.0f, 400, D2D1::RectF(W - 250.0f, 27.0f, W - 20.0f, 43.0f), Rgba(1.0f, 1.0f, 1.0f, 0.62f),
             DWRITE_TEXT_ALIGNMENT_TRAILING);
        text(diskText_, 10.0f, 400, D2D1::RectF(W - 250.0f, 43.0f, W - 20.0f, 59.0f), Rgba(1.0f, 1.0f, 1.0f, 0.62f),
             DWRITE_TEXT_ALIGNMENT_TRAILING);

        if (mediaState_.present) {
            text(mediaState_.title, 14.5f, 600, D2D1::RectF(20.0f, 68.0f, W - 172.0f, 90.0f),
                 Rgba(0.97f, 0.98f, 1.0f, 0.96f));
            text(mediaState_.artist.empty() ? mediaState_.app : mediaState_.artist, 11.0f, 400,
                 D2D1::RectF(20.0f, 90.0f, W - 172.0f, 109.0f), Rgba(1.0f, 1.0f, 1.0f, 0.66f));
            DrawMediaButtons(dc, W, H, s, brush.Get());
        } else {
            text(L"没有正在播放的媒体", 12.0f, 400, D2D1::RectF(20.0f, 74.0f, W - 20.0f, 100.0f),
                 Rgba(1.0f, 1.0f, 1.0f, 0.45f));
        }

        // 频谱：底部 20 根圆角柱
        brush->SetColor(Rgba(1.0f, 1.0f, 1.0f, 0.08f));
        dc->DrawLine(D2D1::Point2F(20.0f, 115.0f), D2D1::Point2F(W - 20.0f, 115.0f), brush.Get(), 1.0f);
        const float x0 = 20.0f;
        const float x1 = W - 20.0f;
        const float barTop = 121.0f;
        const float barBottom = 160.0f;
        const float maxH = barBottom - barTop;
        const float gap = 4.0f;
        const float barW = ((x1 - x0) - gap * (kSpectrumBands - 1)) / static_cast<float>(kSpectrumBands);
        for (int b = 0; b < kSpectrumBands; ++b) {
            const float v = std::clamp(bands_[b], 0.0f, 1.0f);
            const float bh = std::max(2.0f, v * maxH);
            const float bx = x0 + static_cast<float>(b) * (barW + gap);
            const float t = static_cast<float>(b) / static_cast<float>(kSpectrumBands - 1);
            brush->SetColor(Rgba(0.45f + 0.35f * t, 0.82f - 0.10f * t, 1.0f,
                                 v > 0.01f ? 0.55f + 0.35f * v : 0.22f));
            const D2D1_ROUNDED_RECT bar =
                D2D1::RoundedRect(D2D1::RectF(bx, barBottom - bh, bx + barW, barBottom), barW * 0.5f, barW * 0.5f);
            dc->FillRoundedRectangle(&bar, brush.Get());
        }
    }

    dc->SetTransform(D2D1::Matrix3x2F::Identity());
    if (!surface_.EndDraw()) return;
    renderer_->Commit();
}

LRESULT CALLBACK IslandWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    IslandWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<IslandWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<IslandWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->Dispatch(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT IslandWindow::Dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case kMsgMedia:
            mediaState_ = media_.TakeState();
            if (visible_ && renderer_) Render();
            return 0;
        case kMsgSpectrum: {
            if (!visible_ || !renderer_ || state_ != State::Expanded) return 0;
            float next[kSpectrumBands]{};
            spectrum_.TakeBands(next, kSpectrumBands);
            bool changed = false;
            for (int i = 0; i < kSpectrumBands; ++i) {
                if (std::fabs(next[i] - drawnBands_[i]) > 0.004f) {
                    changed = true;
                    break;
                }
            }
            if (!changed) return 0;
            std::memcpy(bands_, next, sizeof(bands_));
            std::memcpy(drawnBands_, next, sizeof(drawnBands_));
            Render();
            return 0;
        }
        case WM_TIMER:
            if (wp == kTimerClock) {
                UpdateClockAndStats(false);
                return 0;
            }
            if (wp == kTimerCollapse) {
                collapseTimer_ = 0;
                KillTimer(hwnd, kTimerCollapse);
                if (state_ == State::Capsule || state_ == State::Expanded) SetState(State::Sliver);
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
            CancelCollapse();
            if (state_ == State::Sliver) SetState(State::Capsule);
            return 0;
        }
        case WM_MOUSELEAVE:
            trackingMouse_ = false;
            if (state_ == State::Capsule) {
                StartCollapse(700);
            } else if (state_ == State::Expanded) {
                StartCollapse(5000);
            }
            return 0;
        case WM_LBUTTONUP: {
            const float s = DpiScale();
            const float lx = static_cast<float>(GET_X_LPARAM(lp)) / s;
            const float ly = static_cast<float>(GET_Y_LPARAM(lp)) / s;
            if (state_ == State::Expanded) {
                int which = -1;
                if (HitMediaButton(lx, ly, &which)) {
                    MediaCommand cmd = MediaCommand::PlayPause;
                    if (which == 0) cmd = MediaCommand::Previous;
                    if (which == 2) cmd = MediaCommand::Next;
                    log::Line(L"Island: media button %d", which);
                    media_.Command(cmd);
                } else {
                    SetState(State::Sliver);
                }
                return 0;
            }
            CancelCollapse();
            SetState(State::Expanded);
            UpdateClockAndStats(true);
            return 0;
        }
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_NCHITTEST: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd, &pt);
            const float s = DpiScale();
            const float lx = static_cast<float>(pt.x) / s;
            const float ly = static_cast<float>(pt.y) / s;
            const float W = LogicalWidth(state_);
            const float H = LogicalHeight(state_);
            const float r = H * 0.5f;
            bool inside = lx >= 0.0f && lx <= W && ly >= 0.0f && ly <= H;
            if (inside && (lx < r || lx > W - r)) {
                const float cx = lx < r ? r : W - r;
                const float dx = lx - cx;
                const float dy = ly - H * 0.5f;
                if (dx * dx + dy * dy > r * r) inside = false;
            }
            return inside ? HTCLIENT : HTTRANSPARENT;
        }
        case WM_DPICHANGED: {
            const UINT newDpi = HIWORD(wp) ? HIWORD(wp) : LOWORD(wp);
            if (newDpi && newDpi != dpi_) {
                dpi_ = newDpi;
                log::Line(L"Island: dpi -> %u (scale %.2f)", dpi_, DpiScale());
            }
            if (visible_ && renderer_) {
                ApplyGeometry();
                Render();
            }
            return 0;
        }
        case WM_DISPLAYCHANGE:
            ResolveMonitor(true);
            if (visible_ && renderer_) {
                ApplyGeometry();
                Render();
            }
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_CLOSE:
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace xs
