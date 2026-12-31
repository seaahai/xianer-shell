#include "shell/dock_window.h"

#include <d2d1_1helper.h>
#include <objbase.h>
#include <shellapi.h>
#include <windowsx.h>

#include <cmath>
#include <cstdlib>
#include <utility>

#include "platform/log.h"

namespace xs {
namespace {

constexpr wchar_t kDockClass[] = L"XianerShell.Dock";

// 逻辑像素（96 DPI）下的布局参数
constexpr float kTile = 56.0f;           // 图标块边长
constexpr float kGap = 12.0f;            // 图标块间距
constexpr float kPadX = 24.0f;           // 胶囊左右内边距
constexpr float kBarHeight = 84.0f;      // 胶囊高度
constexpr float kHeadroom = 36.0f;       // 胶囊上方的预留空间（放大时向上伸出）
constexpr float kBottomMargin = 24.0f;   // 窗口底边距工作区底部

// 悬停波浪：以指针为中心逐级衰减的缩放倍数
constexpr float kWaveCenter = 1.30f;
constexpr float kWaveNeighbor = 1.12f;
constexpr float kWaveNext = 1.04f;

// 图标块按最大放大倍数光栅化，悬停时只做合成器缩放，不再重绘
constexpr float kRenderScale = 1.3f;
constexpr float kIconFill = 0.72f;  // 图标在方块内的占比

constexpr UINT_PTR kAnimTimerId = 1;
constexpr UINT kAnimIntervalMs = 16;
constexpr UINT kMsgIconReady = WM_APP + 100;

// 指数平滑的时间常数（秒）：60fps 下约 4 帧收敛 60%
constexpr float kSmoothTau = 0.045f;

// 支持 shell: / ms- 这类由 ShellExecute 解释的目标；其余按文件路径检查是否存在
bool TargetExists(const std::wstring& target) {
    if (target.empty()) return false;
    if (target.rfind(L"shell:", 0) == 0 || target.rfind(L"ms-", 0) == 0) return true;
    return GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES;
}

}  // namespace

DockWindow::DockWindow(HINSTANCE hinst, std::vector<DockItem> items)
    : hinst_(hinst), configuredItems_(std::move(items)) {}

DockWindow::~DockWindow() {
    StopIconLoader();
    if (animTimer_ && hwnd_) KillTimer(hwnd_, animTimer_);
    animTimer_ = 0;

    // 先拆视觉，再释放渲染器
    for (auto& it : items_) it.surface.Destroy();
    background_.Destroy();
    renderer_.reset();

    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (hinst_) UnregisterClassW(kDockClass, hinst_);
}

float DockWindow::DpiScale() const {
    UINT dpi = hwnd_ ? GetDpiForWindow(hwnd_) : 0;
    if (dpi == 0) dpi = 96;
    return static_cast<float>(dpi) / 96.0f;
}

float DockWindow::LogicalWidth() const {
    const float n = static_cast<float>(items_.size());
    if (n < 1.0f) return kPadX * 2.0f + kTile;
    return kPadX * 2.0f + n * kTile + (n - 1.0f) * kGap;
}

float DockWindow::LogicalHeight() const { return kBarHeight + kHeadroom; }

bool DockWindow::Create() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &DockWindow::WndProc;
    wc.hInstance = hinst_;
    wc.lpszClassName = kDockClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!RegisterClassExW(&wc)) {
        log::Line(L"Dock: RegisterClassEx failed: %lu", GetLastError());
        return false;
    }

    const DWORD exStyle = WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    hwnd_ = CreateWindowExW(exStyle, kDockClass, L"Xianer Dock", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                            hinst_, this);
    if (!hwnd_) {
        log::Line(L"Dock: CreateWindowEx failed: %lu", GetLastError());
        return false;
    }

    renderer_ = std::make_unique<Renderer>();
    if (!renderer_->Init(hwnd_)) {
        log::Line(L"Dock: renderer init failed");
        renderer_.reset();
        return false;
    }

    BuildItems();
    Layout();
    StartIconLoader();
    return true;
}

void DockWindow::BuildItems() {
    // 设置里没有固定项时回落到内置默认列表
    const std::vector<DockItem> defaults = configuredItems_.empty() ? DefaultDockItems() : configuredItems_;

    items_.clear();
    items_.reserve(defaults.size());
    for (const auto& spec : defaults) {
        if (!TargetExists(spec.target)) {
            log::Line(L"Dock: skip missing app '%ls'", spec.target.c_str());
            continue;
        }
        Item it;
        it.name = spec.name.empty() ? spec.target : spec.name;
        it.path = spec.target;
        items_.push_back(std::move(it));
    }
    if (items_.empty()) {
        log::Line(L"Dock: no configured item available, falling back to explorer.exe");
        Item it;
        it.name = L"文件资源管理器";
        it.path = L"C:\\Windows\\explorer.exe";
        items_.push_back(std::move(it));
    }
}

void DockWindow::Layout() {
    if (!hwnd_ || !renderer_) return;

    const float s = DpiScale();
    const UINT winW = static_cast<UINT>(std::lround(LogicalWidth() * s));
    const UINT winH = static_cast<UINT>(std::lround(LogicalHeight() * s));

    RECT wa{};
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0)) {
        wa = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    }
    const int margin = static_cast<int>(std::lround(kBottomMargin * s));
    const int x = wa.left + ((wa.right - wa.left) - static_cast<int>(winW)) / 2;
    const int y = wa.bottom - static_cast<int>(winH) - margin;
    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, static_cast<int>(winW), static_cast<int>(winH), SWP_NOACTIVATE);

    background_.Destroy();
    if (background_.Create(*renderer_, winW, winH)) {
        RenderBackground();
    } else {
        log::Line(L"Dock: background surface create failed (%ux%u)", winW, winH);
    }

    const UINT tilePx = static_cast<UINT>(std::lround(kTile * s * kRenderScale));
    for (size_t i = 0; i < items_.size(); ++i) {
        Item& it = items_[i];
        it.surface.Destroy();
        if (!it.surface.Create(*renderer_, tilePx, tilePx)) {
            log::Line(L"Dock: item %zu surface create failed (%ux%u)", i, tilePx, tilePx);
            continue;
        }
        RenderItemTile(i);
    }
    ApplyTransforms();
}

bool DockWindow::RenderBackground() {
    if (!background_.BeginDraw()) return false;
    ID2D1DeviceContext* dc = background_.dc();

    const float W = static_cast<float>(background_.width());
    const float H = static_cast<float>(background_.height());
    const float s = DpiScale();
    const float barH = kBarHeight * s;
    const float top = H - barH;
    const float stroke = std::max(1.0f, s);
    const float radius = (barH - stroke) * 0.5f;

    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f), brush.Put()))) return false;

    const D2D1_ROUNDED_RECT body = D2D1::RoundedRect(
        D2D1::RectF(stroke * 0.5f, top + stroke * 0.5f, W - stroke * 0.5f, H - stroke * 0.5f), radius, radius);
    brush->SetColor(D2D1::ColorF(0.08f, 0.09f, 0.12f, 0.66f));
    dc->FillRoundedRectangle(&body, brush.Get());
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f));
    dc->DrawRoundedRectangle(&body, brush.Get(), stroke);

    return background_.EndDraw();
}

bool DockWindow::RenderItemTile(size_t index) {
    if (index >= items_.size()) return false;
    Item& it = items_[index];
    if (!it.surface.BeginDraw()) return false;
    ID2D1DeviceContext* dc = it.surface.dc();

    const float C = static_cast<float>(it.surface.width());
    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f), brush.Put()))) return false;

    // 半透明圆角底块
    const float inset = C * 0.02f;
    const float radius = C * 0.27f;
    const D2D1_ROUNDED_RECT tile =
        D2D1::RoundedRect(D2D1::RectF(inset, inset, C - inset, C - inset), radius, radius);
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f));
    dc->FillRoundedRectangle(&tile, brush.Get());
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.20f));
    dc->DrawRoundedRectangle(&tile, brush.Get(), std::max(1.0f, C * 0.012f));

    if (it.iconBitmap) {
        const float box = C * kIconFill;
        const float off = (C - box) * 0.5f;
        dc->DrawBitmap(it.iconBitmap.Get(), D2D1::RectF(off, off, off + box, off + box), 1.0f,
                       D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, nullptr);
    }
    return it.surface.EndDraw();
}

void DockWindow::ApplyTransforms() {
    if (!renderer_ || items_.empty()) return;

    const float s = DpiScale();
    const float H = LogicalHeight() * s;
    const float barH = kBarHeight * s;
    const float barTop = H - barH;
    const float tileW = kTile * s;
    const float tileTop = barTop + (barH - tileW) * 0.5f;
    const float anchorY = tileTop + tileW;  // 底边对齐图标槽底部，放大时向上生长

    for (size_t i = 0; i < items_.size(); ++i) {
        Item& it = items_[i];
        if (!it.surface.valid()) continue;
        const float C = static_cast<float>(it.surface.width());
        const float D = tileW * it.scale;
        const float k = D / C;
        const float centerX = (kPadX + static_cast<float>(i) * (kTile + kGap) + kTile * 0.5f) * s;
        const D2D1_MATRIX_3X2_F m = {k, 0.0f, 0.0f, k, centerX - D * 0.5f, anchorY - D};
        it.surface.visual()->SetTransform(m);
    }
    renderer_->Commit();
}

void DockWindow::UpdateHover(int clientX, int clientY) {
    int idx = -1;
    const int n = static_cast<int>(items_.size());
    if (n > 0) {
        const float s = DpiScale();
        const float lx = static_cast<float>(clientX) / s;
        const float ly = static_cast<float>(clientY) / s;
        if (ly >= kHeadroom - 8.0f && ly <= LogicalHeight() + 2.0f) {
            const float step = kTile + kGap;
            const float firstCenter = kPadX + kTile * 0.5f;
            int nearest = static_cast<int>(std::lround((lx - firstCenter) / step));
            if (nearest < 0) nearest = 0;
            if (nearest > n - 1) nearest = n - 1;
            idx = nearest;
        }
    }
    SetHover(idx);
}

void DockWindow::SetHover(int index) {
    if (index == hovered_) return;
    hovered_ = index;

    for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
        float t = 1.0f;
        if (hovered_ >= 0) {
            const int d = std::abs(i - hovered_);
            if (d == 0) {
                t = kWaveCenter;
            } else if (d == 1) {
                t = kWaveNeighbor;
            } else if (d == 2) {
                t = kWaveNext;
            }
        }
        items_[static_cast<size_t>(i)].target = t;
    }
    StartAnimation();
}

void DockWindow::StartAnimation() {
    if (!hwnd_) return;
    if (animTimer_ != 0) return;
    lastTick_ = GetTickCount64();
    animTimer_ = SetTimer(hwnd_, kAnimTimerId, kAnimIntervalMs, nullptr);
    if (animTimer_ == 0) {
        // SetTimer 失败时直接跳到目标，保证界面状态正确
        for (auto& it : items_) it.scale = it.target;
        ApplyTransforms();
    }
}

void DockWindow::StopAnimation() {
    if (animTimer_ && hwnd_) KillTimer(hwnd_, kAnimTimerId);
    animTimer_ = 0;
    lastTick_ = 0;
}

void DockWindow::StepAnimation() {
    const ULONGLONG now = GetTickCount64();
    float dt = lastTick_ ? static_cast<float>(now - lastTick_) / 1000.0f : 0.016f;
    lastTick_ = now;
    if (dt < 0.001f) dt = 0.001f;
    if (dt > 0.05f) dt = 0.05f;
    const float alpha = 1.0f - std::exp(-dt / kSmoothTau);

    bool moving = false;
    for (auto& it : items_) {
        const float diff = it.target - it.scale;
        if (std::fabs(diff) < 0.0008f) {
            it.scale = it.target;
        } else {
            it.scale += diff * alpha;
            moving = true;
        }
    }
    ApplyTransforms();
    if (!moving) StopAnimation();
}

void DockWindow::LaunchItem(size_t index) {
    if (index >= items_.size()) return;
    const std::wstring& path = items_[index].path;
    const HINSTANCE r = ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    log::Line(L"Dock: launch '%ls' -> %lld", path.c_str(), static_cast<long long>(reinterpret_cast<INT_PTR>(r)));
}

void DockWindow::StartIconLoader() {
    if (iconThread_.joinable() || items_.empty()) return;

    pendingIcons_.clear();
    pendingIcons_.resize(items_.size());
    iconStop_ = false;

    const int iconPx = std::max(
        16, static_cast<int>(std::lround(kTile * DpiScale() * kRenderScale * kIconFill)));

    iconThread_ = std::thread([this, iconPx]() {
        const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        for (size_t i = 0; i < items_.size(); ++i) {
            if (iconStop_.load()) break;
            IconPixels px;
            if (!ExtractShellIcon(items_[i].path, iconPx, px)) continue;
            {
                std::lock_guard lk(iconMutex_);
                pendingIcons_[i] = std::move(px);
            }
            PostMessageW(hwnd_, kMsgIconReady, static_cast<WPARAM>(i), 0);
        }
        if (SUCCEEDED(hrCom)) CoUninitialize();
    });
}

void DockWindow::StopIconLoader() {
    iconStop_ = true;
    if (iconThread_.joinable()) iconThread_.join();
    pendingIcons_.clear();
}

void DockWindow::OnIconReady(size_t index) {
    IconPixels px;
    {
        std::lock_guard lk(iconMutex_);
        if (index >= pendingIcons_.size()) return;
        px = std::move(pendingIcons_[index]);
        pendingIcons_[index].Clear();
    }
    if (px.empty() || index >= items_.size() || !renderer_) return;

    const D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
    ComPtr<ID2D1Bitmap> bmp;
    const HRESULT hr = renderer_->dc()->CreateBitmap(
        D2D1::SizeU(static_cast<UINT>(px.width), static_cast<UINT>(px.height)), px.bgra.data(),
        static_cast<UINT32>(px.width) * 4, &props, bmp.Put());
    if (FAILED(hr)) {
        log::Line(L"Dock: CreateBitmap failed (0x%08X)", hr);
        return;
    }

    Item& it = items_[index];
    it.iconBitmap = std::move(bmp);
    it.iconLoaded = true;
    if (!RenderItemTile(index)) log::Line(L"Dock: tile render failed for item %zu", index);
    log::Line(L"Dock: icon ready '%ls' (%dx%d)", it.name.c_str(), px.width, px.height);
}

void DockWindow::Show() {
    if (!hwnd_) return;
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    visible_ = true;
}

void DockWindow::Hide() {
    if (!hwnd_) return;
    StopAnimation();
    if (hovered_ != -1) SetHover(-1);
    ShowWindow(hwnd_, SW_HIDE);
    visible_ = false;
}

void DockWindow::Toggle() {
    if (visible_) {
        Hide();
    } else {
        Show();
    }
}

void DockWindow::SetItems(std::vector<DockItem> items) {
    if (!hwnd_ || !renderer_) return;
    // 重新走一遍：停图标线程 → 清旧表面 → 重建列表与布局 → 重新提取图标
    StopIconLoader();
    StopAnimation();
    hovered_ = -1;
    for (auto& it : items_) it.surface.Destroy();
    items_.clear();
    configuredItems_ = std::move(items);
    BuildItems();
    Layout();
    StartIconLoader();
}

LRESULT CALLBACK DockWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    DockWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<DockWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<DockWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->Dispatch(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT DockWindow::Dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT: {
            // 内容由 composition 提交，这里只负责验证重绘区域
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case kMsgIconReady:
            OnIconReady(static_cast<size_t>(wp));
            return 0;
        case WM_TIMER:
            if (wp == kAnimTimerId) {
                StepAnimation();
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
            UpdateHover(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            return 0;
        }
        case WM_MOUSELEAVE:
            trackingMouse_ = false;
            UpdateHover(-1, -1);
            return 0;
        case WM_LBUTTONUP:
            if (hovered_ >= 0 && hovered_ < static_cast<int>(items_.size())) {
                LaunchItem(static_cast<size_t>(hovered_));
            }
            return 0;
        case WM_NCHITTEST: {
            // 只有胶囊区域（以及图标放大后伸出的区域）接收鼠标，其余穿透到桌面
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd, &pt);
            const float s = DpiScale();
            const float lx = static_cast<float>(pt.x) / s;
            const float ly = static_cast<float>(pt.y) / s;
            if (lx >= 0.0f && lx <= LogicalWidth() && ly >= kHeadroom - 8.0f && ly <= LogicalHeight()) {
                return HTCLIENT;
            }
            return HTTRANSPARENT;
        }
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_DPICHANGED:
            Layout();
            return 0;
        case WM_DISPLAYCHANGE:
            Layout();
            return 0;
        case WM_SETTINGCHANGE:
            if (wp == SPI_SETWORKAREA) {
                Layout();
                return 0;
            }
            break;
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
