#include "shell/spectrum_widget.h"

#include <d2d1_1helper.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "platform/log.h"

namespace xs {
namespace {

constexpr wchar_t kWidgetClass[] = L"XianerShell.SpectrumWidget";
// 与旧版桌面频谱（D:\xianer-desktop SpectrumForm.cs / WidgetKinds.Size）一致的画布与格纹参数
constexpr float kW = 560.0f;   // 100% 尺寸逻辑宽
constexpr float kH = 185.0f;   // 100% 尺寸逻辑高
constexpr int kBars = kSpectrumBands;  // 86 根 LED 柱
constexpr float kBarGap = 1.0f;        // 柱间距（逻辑像素）
constexpr float kBaseFromBottom = 41.0f;  // 柱区底边：下方留 5px 间隙 + 倒影 + 4px 底边
constexpr float kSegPitch = 8.0f;      // LED 段距（暗缝间隔）
constexpr float kTopCap = 3.0f;        // 柱顶亮条高度
constexpr float kQuietBar = 3.0f;      // 静音时每根柱只剩的细条高度
constexpr int kReflAlpha = 58;         // 倒影起始透明度（越远越淡）
constexpr float kTopMargin = 10.0f;
constexpr float kIslandSliverH = 36.0f;
constexpr float kBelowIslandGap = 12.0f;  // 灵动岛（高度 36 + 顶距 10）下方再留 12
constexpr float kDefaultTop = kTopMargin + kIslandSliverH + kBelowIslandGap;
constexpr float kCornerZone = 22.0f;  // 右下角缩放热区边长（逻辑像素）
constexpr UINT kMsgSpectrum = WM_APP + 551;

D2D1_COLOR_F Rgba(float r, float g, float b, float a) { return D2D1::ColorF(r, g, b, a); }

// HSL -> RGB（h 0..360 度，s/l 0..1；与旧版 SpectrumForm.Hsl 同一套公式）
D2D1_COLOR_F Hsl(float h, float s, float l, float a) {
    h = std::fmod(h, 360.0f);
    if (h < 0.0f) h += 360.0f;
    h /= 360.0f;
    const float c = (1.0f - std::fabs(2.0f * l - 1.0f)) * s;
    const float hp = h * 6.0f;
    const float x = c * (1.0f - std::fabs(std::fmod(hp, 2.0f) - 1.0f));
    float r = 0.0f, g = 0.0f, b = 0.0f;
    switch (static_cast<int>(hp)) {
        case 0: r = c; g = x; break;
        case 1: r = x; g = c; break;
        case 2: g = c; b = x; break;
        case 3: g = x; b = c; break;
        case 4: r = x; b = c; break;
        default: r = c; b = x; break;
    }
    const float m = l - c * 0.5f;
    return D2D1::ColorF(std::clamp(r + m, 0.0f, 1.0f), std::clamp(g + m, 0.0f, 1.0f), std::clamp(b + m, 0.0f, 1.0f),
                        a);
}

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

float SpectrumWidget::Zoom() const {
    return static_cast<float>(std::clamp(style_.scale, kSpectrumScaleMin, kSpectrumScaleMax)) / 100.0f;
}

float SpectrumWidget::LogicalWidth() const { return kW * Zoom(); }

float SpectrumWidget::LogicalHeight() const { return kH * Zoom(); }

RECT SpectrumWidget::MonitorRect() const {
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
    return area;
}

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
    // 不再是鼠标穿透（要能拖动/缩放/右键）；不激活、不抢焦点、不进任务栏
    const DWORD exStyle = WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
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
        SyncOffsetsFromWindow();
        Render();
    }
}

void SpectrumWidget::SetStyle(const SpectrumWidgetSettings& style) {
    SpectrumWidgetSettings next = style;
    next.opacity = std::clamp(next.opacity, 0, 100);
    next.scale = std::clamp(next.scale, kSpectrumScaleMin, kSpectrumScaleMax);
    next.offsetX = std::clamp(next.offsetX, -4000, 4000);
    next.offsetY = std::clamp(next.offsetY, -4000, 4000);
    if (next.opacity == style_.opacity && next.offsetX == style_.offsetX && next.offsetY == style_.offsetY &&
        next.scale == style_.scale) {
        return;
    }
    style_ = next;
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
    const int wl = std::max(1, static_cast<int>(std::lround(LogicalWidth())));
    const int hl = std::max(1, static_cast<int>(std::lround(LogicalHeight())));
    const UINT pw = static_cast<UINT>(std::lround(wl * s));
    const UINT ph = static_cast<UINT>(std::lround(hl * s));
    const RECT area = MonitorRect();
    const int areaW = RectWidth(area);
    const int areaH = RectHeight(area);
    int x = area.left + (areaW - static_cast<int>(pw)) / 2 + static_cast<int>(std::lround(style_.offsetX * s));
    int y = area.top + static_cast<int>(std::lround(kDefaultTop * s)) +
            static_cast<int>(std::lround(style_.offsetY * s));
    if (static_cast<int>(pw) >= areaW) {
        x = area.left;
    } else {
        x = std::max<int>(area.left, std::min<int>(x, area.right - static_cast<int>(pw)));
    }
    if (static_cast<int>(ph) >= areaH) {
        y = area.top;
    } else {
        y = std::max<int>(area.top, std::min<int>(y, area.bottom - static_cast<int>(ph)));
    }
    // 普通层叠顺序（非置顶）：显示在桌面之上、随后被其它窗口盖住；不激活
    SetWindowPos(hwnd_, HWND_TOP, x, y, static_cast<int>(pw), static_cast<int>(ph),
                 SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    if (!surface_.valid() || surface_.width() != pw || surface_.height() != ph) {
        surface_.Destroy();
        if (!surface_.Create(*renderer_, pw, ph)) {
            log::Line(L"Spectrum: surface create failed (%ux%u)", pw, ph);
        }
    }
}

// 拖动/缩放后把窗口实际位置换算回逻辑偏移（贴边被夹住时保持与窗口一致）
void SpectrumWidget::SyncOffsetsFromWindow() {
    if (!hwnd_) return;
    RECT wr{};
    if (!GetWindowRect(hwnd_, &wr)) return;
    const RECT area = MonitorRect();
    const float s = DpiScale();
    const float defX = (RectWidth(area) - static_cast<float>(wr.right - wr.left)) * 0.5f;
    style_.offsetX = static_cast<int>(std::lround((wr.left - area.left - defX) / s));
    style_.offsetY =
        static_cast<int>(std::lround((wr.top - area.top) / s - kDefaultTop));
}

void SpectrumWidget::NotifyStyleChanged(const wchar_t* what) {
    log::Line(L"Spectrum: %ls -> scale %d%% opacity %d offset %d,%d", what, style_.scale, style_.opacity,
              style_.offsetX, style_.offsetY);
    if (styleChanged_) styleChanged_(style_);
}

// 缩放（滚轮 / 右键菜单）：以组件中心为锚点，保证居中缩放不跳动
void SpectrumWidget::AdjustScale(int deltaPercent) {
    const int next = std::clamp(style_.scale + deltaPercent, kSpectrumScaleMin, kSpectrumScaleMax);
    if (next == style_.scale) return;
    const float oldH = LogicalHeight();
    style_.scale = next;
    const float newH = LogicalHeight();
    style_.offsetY = static_cast<int>(std::lround(static_cast<float>(style_.offsetY) + (oldH - newH) * 0.5f));
    ApplyGeometry();
    SyncOffsetsFromWindow();
    if (visible_ && renderer_) Render();
    NotifyStyleChanged(L"wheel zoom");
}

bool SpectrumWidget::InCornerResizeZone(POINT clientPt) const {
    const float s = DpiScale();
    const float lx = static_cast<float>(clientPt.x) / s;
    const float ly = static_cast<float>(clientPt.y) / s;
    const float zone = kCornerZone * Zoom();
    return lx >= LogicalWidth() - zone && ly >= LogicalHeight() - zone;
}

void SpectrumWidget::Show() {
    if (!hwnd_ || visible_) return;
    if (!EnsureRenderer()) return;
    visible_ = true;
    std::memset(cur_, 0, sizeof(cur_));
    ApplyGeometry();
    spectrum_.Start(hwnd_, kMsgSpectrum);
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    Render();
    log::Line(L"Spectrum: shown (%dx%d logical, scale %d%%, opacity %d, offset %d,%d)",
              static_cast<int>(std::lround(LogicalWidth())), static_cast<int>(std::lround(LogicalHeight())),
              style_.scale, style_.opacity, style_.offsetX, style_.offsetY);
}

void SpectrumWidget::Hide() {
    if (!hwnd_ || !visible_) return;
    spectrum_.Stop();
    if (GetCapture() == hwnd_) ReleaseCapture();
    dragging_ = false;
    resizing_ = false;
    ShowWindow(hwnd_, SW_HIDE);
    visible_ = false;
    ReleaseRenderer();
    log::Line(L"Spectrum: hidden");
}

void SpectrumWidget::DrawSpectrum(ID2D1DeviceContext* dc, float W, float H) {
    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(dc->CreateSolidColorBrush(Rgba(1.0f, 1.0f, 1.0f, 1.0f), brush.Put()))) return;

    // 背景（默认 opacity = 0：完全透明，只有频谱与倒影，像参考图那样直接叠在壁纸上）
    const float bgFactor = SurfaceOpacityFactor(style_.opacity);
    if (bgFactor > 0.0f) {
        const float radius = std::min(22.0f, H * 0.18f);
        const D2D1_ROUNDED_RECT body = D2D1::RoundedRect(D2D1::RectF(0.5f, 0.5f, W - 0.5f, H - 0.5f), radius, radius);
        brush->SetColor(Rgba(0.035f, 0.040f, 0.060f, bgFactor));
        dc->FillRoundedRectangle(&body, brush.Get());
        brush->SetColor(Rgba(1.0f, 1.0f, 1.0f, 0.10f * bgFactor));
        dc->DrawRoundedRectangle(&body, brush.Get(), 1.0f);
    }

    // 旧版桌面频谱的排版：86 根柱，柱宽 5.5px 左右、间距 1px；柱区底边距画布底 41px；
    // 柱体连续不切分，每 8px 画一条 1.2px 暗缝形成 LED 格纹，柱顶 3px 全亮高光；
    // 底边下方 5px 起是 4 段逐段变淡的倒影；静音时每根柱只留 3px 细条（一条虚线）。
    const float bw = (W - kBarGap * static_cast<float>(kBars - 1)) / static_cast<float>(kBars);
    const float baseY = H - kBaseFromBottom;
    const float maxH = baseY - 10.0f;
    const float reflMax = std::max(8.0f, H - baseY - 9.0f);
    const int reflSegs = std::max(1, static_cast<int>(std::ceil(reflMax / kSegPitch)));

    // 全是轴对齐矩形：关闭抗锯齿让边缘保持像素级利落（与旧版 GDI+ SmoothingMode.None 一致）
    dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
    for (int i = 0; i < kBars; ++i) {
        const float v = std::clamp(cur_[i], 0.0f, 1.0f);
        const float x = static_cast<float>(i) * (bw + kBarGap);
        // 彩虹：粉(320°) → 紫 → 蓝 → 青 → 绿 → 黄 → 橙(35°)；柱体 alpha 225、柱顶 alpha 255、倒影 58 起递减
        const D2D1_COLOR_F hue = Hsl(320.0f - 285.0f * static_cast<float>(i) / static_cast<float>(kBars - 1), 0.93f,
                                     0.56f, 1.0f);

        if (v < 0.006f) {
            // 静音 / 极低信号：每根柱只剩 3px 细条，86 根连起来是一条虚线，下方 5px 起有对应倒影细条
            brush->SetColor(Rgba(hue.r, hue.g, hue.b, 225.0f / 255.0f));
            dc->FillRectangle(D2D1::RectF(x, baseY - kQuietBar, x + bw, baseY), brush.Get());
            brush->SetColor(Rgba(hue.r, hue.g, hue.b, static_cast<float>(kReflAlpha) / 255.0f));
            dc->FillRectangle(D2D1::RectF(x, baseY + 5.0f, x + bw, baseY + 5.0f + kQuietBar), brush.Get());
            continue;
        }

        // 连续柱体：高度随能量连续变化，格子只是表面装饰纹理
        const float bh = v * maxH;
        brush->SetColor(Rgba(hue.r, hue.g, hue.b, 225.0f / 255.0f));
        dc->FillRectangle(D2D1::RectF(x, baseY - bh, x + bw, baseY), brush.Get());
        // 柱顶高光（全亮 3px）
        brush->SetColor(Rgba(hue.r, hue.g, hue.b, 1.0f));
        dc->FillRectangle(D2D1::RectF(x, baseY - bh, x + bw, baseY - bh + std::min(kTopCap, bh)), brush.Get());
        // 横向暗缝：每 8px 一条，切出 LED 格纹但不切分高度
        brush->SetColor(Rgba(6.0f / 255.0f, 6.0f / 255.0f, 10.0f / 255.0f, 150.0f / 255.0f));
        for (float gy = baseY - kSegPitch; gy > baseY - bh + 1.0f; gy -= kSegPitch) {
            dc->FillRectangle(D2D1::RectF(x, gy, x + bw, gy + 1.2f), brush.Get());
        }
        // 倒影：往下镜像，按段（8px）逐段变淡
        const float rh = std::min(bh, reflMax);
        for (int s = 0; s < reflSegs; ++s) {
            const float y0 = static_cast<float>(s) * kSegPitch;
            if (y0 >= rh) break;
            const float sh = std::min(kSegPitch, rh - y0);
            const float fade = 1.0f - static_cast<float>(s) / static_cast<float>(reflSegs);
            brush->SetColor(Rgba(hue.r, hue.g, hue.b, (static_cast<float>(kReflAlpha) * fade) / 255.0f));
            dc->FillRectangle(D2D1::RectF(x, baseY + 5.0f + y0, x + bw, baseY + 5.0f + y0 + sh), brush.Get());
        }
    }
    dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
}

void SpectrumWidget::Render() {
    if (!renderer_ || !surface_.valid()) return;
    if (!surface_.BeginDraw()) return;
    ID2D1DeviceContext* dc = surface_.dc();
    const float s = DpiScale();
    const float W = LogicalWidth();
    const float H = LogicalHeight();
    dc->SetTransform(D2D1::Matrix3x2F::Scale(s, s));
    DrawSpectrum(dc, W, H);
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
            // AudioSpectrum 内部已做 dB 平滑 + 快起 + 重力下落；这里再加一层很轻的显示跟随平滑
            // （上升 0.92 保住鼓点冲击感、下落 0.82 干脆），抹平音频帧与渲染帧之间的相位差（同旧版）。
            bool changed = false;
            for (int i = 0; i < kSpectrumBands; ++i) {
                const float v = std::clamp(next[i], 0.0f, 1.0f);
                const float k = v > cur_[i] ? 0.92f : 0.82f;
                const float nv = cur_[i] + (v - cur_[i]) * k;
                if (std::fabs(nv - cur_[i]) > 0.0006f) changed = true;
                cur_[i] = nv;
            }
            if (!changed) return 0;
            Render();
            return 0;
        }
        case WM_LBUTTONDOWN: {
            if (!visible_) return 0;
            POINT pt{};
            GetCursorPos(&pt);
            dragStartCursor_ = pt;
            dragStartStyle_ = style_;
            const POINT cp{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            resizing_ = InCornerResizeZone(cp);
            dragging_ = !resizing_;
            SetCapture(hwnd);
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (!dragging_ && !resizing_) return 0;
            POINT pt{};
            if (!GetCursorPos(&pt)) return 0;
            const float s = DpiScale();
            const int dx = pt.x - dragStartCursor_.x;
            const int dy = pt.y - dragStartCursor_.y;
            if (dragging_) {
                style_.offsetX = dragStartStyle_.offsetX + static_cast<int>(std::lround(dx / s));
                style_.offsetY = dragStartStyle_.offsetY + static_cast<int>(std::lround(dy / s));
                ApplyGeometry();
                SyncOffsetsFromWindow();
            } else if (resizing_) {
                const int startScale = std::clamp(dragStartStyle_.scale, kSpectrumScaleMin, kSpectrumScaleMax);
                const float startZ = static_cast<float>(startScale) / 100.0f;
                const float startWL = kW * startZ;
                const float startHL = kH * startZ;
                const float zW = (startWL + static_cast<float>(dx) / s) / kW;
                const float zH = (startHL + static_cast<float>(dy) / s) / kH;
                const int next = std::clamp(static_cast<int>(std::lround(0.5f * (zW + zH) * 100.0f)),
                                            kSpectrumScaleMin, kSpectrumScaleMax);
                if (next != style_.scale) {
                    const float newWL = kW * static_cast<float>(next) / 100.0f;
                    style_.scale = next;
                    // 保持左上角不动：默认位置水平居中，宽度变化的一半用横向偏移抵消
                    style_.offsetX =
                        dragStartStyle_.offsetX + static_cast<int>(std::lround((newWL - startWL) * 0.5f));
                    ApplyGeometry();
                    SyncOffsetsFromWindow();
                    Render();
                }
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            const bool active = dragging_ || resizing_;
            const bool wasResize = resizing_;
            dragging_ = false;
            resizing_ = false;
            if (GetCapture() == hwnd) ReleaseCapture();
            if (active) {
                SyncOffsetsFromWindow();
                NotifyStyleChanged(wasResize ? L"corner resize" : L"drag move");
            }
            return 0;
        }
        case WM_CAPTURECHANGED:
            dragging_ = false;
            resizing_ = false;
            return 0;
        case WM_MOUSEWHEEL: {
            const short delta = GET_WHEEL_DELTA_WPARAM(wp);
            if (!delta) return 0;
            const int steps = delta > 0 ? std::max(1, delta / WHEEL_DELTA) : -std::max(1, (-delta) / WHEEL_DELTA);
            AdjustScale(steps * 10);
            return 0;
        }
        case WM_RBUTTONUP: {
            const bool wasActive = dragging_ || resizing_;
            dragging_ = false;
            resizing_ = false;
            if (GetCapture() == hwnd) ReleaseCapture();
            if (wasActive) NotifyStyleChanged(L"cancel drag");
            if (contextMenu_) {
                POINT pt{};
                GetCursorPos(&pt);
                contextMenu_(pt);
            }
            return 0;
        }
        case WM_SETCURSOR: {
            if (LOWORD(lp) == HTCLIENT) {
                POINT pt{};
                GetCursorPos(&pt);
                ScreenToClient(hwnd, &pt);
                SetCursor(LoadCursorW(nullptr, InCornerResizeZone(pt) ? IDC_SIZENWSE : IDC_SIZEALL));
                return TRUE;
            }
            break;
        }
        case WM_DPICHANGED: {
            const UINT newDpi = HIWORD(wp) ? HIWORD(wp) : LOWORD(wp);
            if (newDpi && newDpi != dpi_) {
                dpi_ = newDpi;
                log::Line(L"Spectrum: dpi -> %u (scale %.2f)", dpi_, DpiScale());
            }
            if (visible_ && renderer_) {
                ApplyGeometry();
                SyncOffsetsFromWindow();
                Render();
            }
            return 0;
        }
        case WM_DISPLAYCHANGE:
            ResolveMonitor(true);
            if (visible_ && renderer_) {
                ApplyGeometry();
                SyncOffsetsFromWindow();
                Render();
            }
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_CLOSE:
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace xs
