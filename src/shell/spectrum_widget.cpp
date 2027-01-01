#include "shell/spectrum_widget.h"

#include <d2d1_1helper.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "platform/log.h"

namespace xs {
namespace {

constexpr wchar_t kWidgetClass[] = L"XianerShell.SpectrumWidget";
constexpr float kW = 320.0f;
constexpr float kH = 96.0f;
constexpr float kTopMargin = 10.0f;
constexpr float kIslandSliverH = 36.0f;
constexpr float kBelowIslandGap = 12.0f;  // 灵动岛（高度 36 + 顶距 10）下方再留 12
constexpr UINT kMsgSpectrum = WM_APP + 551;

D2D1_COLOR_F Rgba(float r, float g, float b, float a) { return D2D1::ColorF(r, g, b, a); }

}  // namespace

SpectrumWidget::SpectrumWidget(HINSTANCE hinst) : hinst_(hinst) {}

SpectrumWidget::~SpectrumWidget() {
    spectrum_.Stop();
    ReleaseRenderer();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (hinst_) UnregisterClassW(kWidgetClass, hinst_);
}

float SpectrumWidget::DpiScale() const { return UiScaleForDpi(dpi_); }

void SpectrumWidget::ResolveMonitor(bool logChange) {
    bool found = false;
    MonitorInfo m = FindMonitor(monitorDevice_, &found);
    if (!found && !monitorDevice_.empty()) {
        log::Line(L"Spectrum: monitor '%ls' not available, falling back to primary '%ls'", monitorDevice_.c_str(),
                  m.device.c_str());
    }
    monitor_ = std::move(m);
    const UINT newDpi = monitor_.dpiX ? monitor_.dpiX : 96;
    if (logChange || newDpi != dpi_) {
        log::Line(L"Spectrum: monitor '%ls' %dx%d @ %u DPI", monitor_.device.c_str(),
                  RectWidth(monitor_.bounds), RectHeight(monitor_.bounds), newDpi);
    }
    dpi_ = newDpi;
}

bool SpectrumWidget::Create() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &SpectrumWidget::WndProc;
    wc.hInstance = hinst_;
    wc.lpszClassName = kWidgetClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!RegisterClassExW(&wc)) {
        log::Line(L"Spectrum: RegisterClassEx failed: %lu", GetLastError());
        return false;
    }
    const DWORD exStyle =
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT;
    hwnd_ = CreateWindowExW(exStyle, kWidgetClass, L"Xianer Spectrum", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                            hinst_, this);
    if (!hwnd_) {
        log::Line(L"Spectrum: CreateWindowEx failed: %lu", GetLastError());
        return false;
    }
    ResolveMonitor(true);
    return true;
}

void SpectrumWidget::SetMonitor(const std::wstring& device) {
    if (monitorDevice_ == device) return;
    monitorDevice_ = device;
    if (!hwnd_) return;
    ResolveMonitor(true);
    if (visible_ && renderer_) {
        ApplyGeometry();
        Render();
    }
}

bool SpectrumWidget::EnsureRenderer() {
    if (!renderer_) {
        renderer_ = std::make_unique<Renderer>();
        if (!renderer_->Init(hwnd_)) {
            log::Line(L"Spectrum: renderer init failed");
            renderer_.reset();
            return false;
        }
    }
    return true;
}

void SpectrumWidget::ReleaseRenderer() {
    surface_.Destroy();
    renderer_.reset();
}

void SpectrumWidget::ApplyGeometry() {
    if (!hwnd_ || !renderer_) return;
    const float s = DpiScale();
    const UINT pw = static_cast<UINT>(std::lround(kW * s));
    const UINT ph = static_cast<UINT>(std::lround(kH * s));
    RECT area{};
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (monitor_.handle && GetMonitorInfoW(monitor_.handle, &mi)) {
        area = mi.rcMonitor;
    } else if (monitor_.handle) {
        area = monitor_.bounds;
    } else {
        area = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    }
    int x = area.left + (RectWidth(area) - static_cast<int>(pw)) / 2;
    int y = area.top + static_cast<int>(std::lround((kTopMargin + kIslandSliverH + kBelowIslandGap) * s));
    if (static_cast<int>(pw) >= RectWidth(area)) x = area.left;
    x = std::max<int>(area.left, std::min<int>(x, area.right - static_cast<int>(pw)));
    y = std::max<int>(area.top, std::min<int>(y, area.bottom - static_cast<int>(ph)));
    // 普通层叠顺序（非置顶）：显示在桌面之上、随后被其它窗口盖住；不激活、鼠标穿透
    SetWindowPos(hwnd_, HWND_TOP, x, y, static_cast<int>(pw), static_cast<int>(ph),
                 SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    if (!surface_.valid() || surface_.width() != pw || surface_.height() != ph) {
        surface_.Destroy();
        if (!surface_.Create(*renderer_, pw, ph)) {
            log::Line(L"Spectrum: surface create failed (%ux%u)", pw, ph);
        }
    }
}

void SpectrumWidget::Show() {
    if (!hwnd_ || visible_) return;
    if (!EnsureRenderer()) return;
    visible_ = true;
    std::memset(bands_, 0, sizeof(bands_));
    std::memset(drawnBands_, 0, sizeof(drawnBands_));
    ApplyGeometry();
    spectrum_.Start(hwnd_, kMsgSpectrum);
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    Render();
    log::Line(L"Spectrum: shown");
}

void SpectrumWidget::Hide() {
    if (!hwnd_ || !visible_) return;
    spectrum_.Stop();
    ShowWindow(hwnd_, SW_HIDE);
    visible_ = false;
    ReleaseRenderer();
    log::Line(L"Spectrum: hidden");
}

void SpectrumWidget::Render() {
    if (!renderer_ || !surface_.valid()) return;
    if (!surface_.BeginDraw()) return;
    ID2D1DeviceContext* dc = surface_.dc();
    const float s = DpiScale();
    const float W = kW;
    const float H = kH;
    dc->SetTransform(D2D1::Matrix3x2F::Scale(s, s));

    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(dc->CreateSolidColorBrush(Rgba(1.0f, 1.0f, 1.0f, 1.0f), brush.Put()))) {
        surface_.EndDraw();
        return;
    }

    // 深色圆角面板
    const float radius = 20.0f;
    const D2D1_ROUNDED_RECT body = D2D1::RoundedRect(D2D1::RectF(0.5f, 0.5f, W - 0.5f, H - 0.5f), radius, radius);
    brush->SetColor(Rgba(0.04f, 0.045f, 0.06f, 0.86f));
    dc->FillRoundedRectangle(&body, brush.Get());
    brush->SetColor(Rgba(1.0f, 1.0f, 1.0f, 0.14f));
    dc->DrawRoundedRectangle(&body, brush.Get(), 1.0f);

    // 20 根圆角频谱柱
    const float x0 = 20.0f;
    const float x1 = W - 20.0f;
    const float barTop = 18.0f;
    const float barBottom = H - 18.0f;
    const float maxH = barBottom - barTop;
    const float gap = 4.0f;
    const float barW = ((x1 - x0) - gap * (kSpectrumBands - 1)) / static_cast<float>(kSpectrumBands);
    for (int b = 0; b < kSpectrumBands; ++b) {
        const float v = std::clamp(bands_[b], 0.0f, 1.0f);
        const float bh = std::max(3.0f, v * maxH);
        const float bx = x0 + static_cast<float>(b) * (barW + gap);
        const float t = static_cast<float>(b) / static_cast<float>(kSpectrumBands - 1);
        brush->SetColor(Rgba(0.45f + 0.35f * t, 0.82f - 0.10f * t, 1.0f, v > 0.01f ? 0.55f + 0.35f * v : 0.22f));
        const D2D1_ROUNDED_RECT bar =
            D2D1::RoundedRect(D2D1::RectF(bx, barBottom - bh, bx + barW, barBottom), barW * 0.5f, barW * 0.5f);
        dc->FillRoundedRectangle(&bar, brush.Get());
    }

    dc->SetTransform(D2D1::Matrix3x2F::Identity());
    if (!surface_.EndDraw()) return;
    renderer_->Commit();
}

LRESULT CALLBACK SpectrumWidget::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    SpectrumWidget* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<SpectrumWidget*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<SpectrumWidget*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->Dispatch(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT SpectrumWidget::Dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case kMsgSpectrum: {
            if (!visible_ || !renderer_) return 0;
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
        case WM_DPICHANGED: {
            const UINT newDpi = HIWORD(wp) ? HIWORD(wp) : LOWORD(wp);
            if (newDpi && newDpi != dpi_) {
                dpi_ = newDpi;
                log::Line(L"Spectrum: dpi -> %u (scale %.2f)", dpi_, DpiScale());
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
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_NCHITTEST:
            return HTTRANSPARENT;
        case WM_CLOSE:
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace xs
