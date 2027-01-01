#include "shell/dock_window.h"

#include <d2d1_1helper.h>
#include <objbase.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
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
constexpr float kSepWidth = 25.0f;       // 固定区与镜像区之间：12 + 1px 分隔线 + 12
constexpr float kSepLine = 1.0f;         // 分隔线宽度（逻辑像素）
constexpr float kShowDesktopW = 10.0f;   // 「显示桌面」窄条宽度（逻辑像素，等同系统任务栏 peek 区）
constexpr float kBarHeight = 84.0f;      // 胶囊高度
constexpr float kHeadroom = 36.0f;       // 胶囊上方的预留空间（放大时向上伸出）
constexpr float kBottomMargin = 24.0f;   // 窗口底边距工作区底部

// 悬停波浪：以指针为中心逐级衰减的缩放倍数
constexpr float kWaveCenter = 1.30f;
constexpr float kWaveNeighbor = 1.12f;
constexpr float kWaveNext = 1.04f;

// 图标块按最大放大倍数光栅化，悬停时只做合成器缩放，不再重绘
constexpr float kRenderScale = 1.3f;
constexpr float kIconFill = 0.78f;  // 图标在方块内的占比（没有底块，图标略放大）

constexpr UINT_PTR kAnimTimerId = 1;
constexpr UINT kAnimIntervalMs = 16;
constexpr UINT_PTR kPreviewTimerId = 2;
constexpr UINT kPreviewDelayMs = 450;  // 鼠标悬停多久后弹出窗口预览
constexpr UINT kMsgIconReady = WM_APP + 100;
constexpr UINT kMsgAppBar = WM_APP + 101;

// 指数平滑的时间常数（秒）：60fps 下约 4 帧收敛 60%
constexpr float kSmoothTau = 0.045f;

// 支持 shell: / ms- 这类由 ShellExecute 解释的目标；其余按文件路径检查是否存在
bool TargetExists(const std::wstring& target) {
    if (target.empty()) return false;
    if (target.rfind(L"shell:", 0) == 0 || target.rfind(L"ms-", 0) == 0) return true;
    return GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool SameRunningSpecs(const std::vector<DockRunningItem>& a, const std::vector<DockRunningItem>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].id != b[i].id || a[i].name != b[i].name || a[i].iconSource != b[i].iconSource) return false;
    }
    return true;
}

bool SameTraySpecs(const std::vector<DockTrayItem>& a, const std::vector<DockTrayItem>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].id != b[i].id || a[i].name != b[i].name || a[i].glyph != b[i].glyph ||
            a[i].iconSource != b[i].iconSource) {
            return false;
        }
    }
    return true;
}

}  // namespace

DockWindow::DockWindow(HINSTANCE hinst, std::vector<DockItem> items)
    : hinst_(hinst), configuredItems_(std::move(items)) {}

DockWindow::~DockWindow() {
    StopIconLoader();
    if (animTimer_ && hwnd_) KillTimer(hwnd_, animTimer_);
    animTimer_ = 0;
    if (previewTimer_ && hwnd_) KillTimer(hwnd_, previewTimer_);
    previewTimer_ = 0;

    // 先拆视觉与图集纹理，再释放渲染器
    for (auto& it : items_) it.surface.Destroy();
    items_.clear();
    atlas_.Release();
    background_.Destroy();
    renderer_.reset();

    if (hwnd_) {
        UnregisterAppBar();
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (hinst_) UnregisterClassW(kDockClass, hinst_);
}

float DockWindow::DpiScale() const { return UiScaleForDpi(dpi_); }

void DockWindow::ResolveMonitor(bool logChange) {
    bool found = false;
    MonitorInfo m = FindMonitor(monitorDevice_, &found);
    if (!found && !monitorDevice_.empty()) {
        log::Line(L"Dock: monitor '%ls' not available, falling back to primary '%ls'", monitorDevice_.c_str(),
                  m.device.c_str());
    }
    monitor_ = std::move(m);
    const UINT newDpi = monitor_.dpiX ? monitor_.dpiX : 96;
    if (logChange || newDpi != dpi_) {
        log::Line(L"Dock: monitor '%ls' %dx%d @ %u DPI (scale %.2f, work %ld,%ld,%ld,%ld)", monitor_.device.c_str(),
                  RectWidth(monitor_.bounds), RectHeight(monitor_.bounds), newDpi, UiScaleForDpi(newDpi),
                  monitor_.work.left, monitor_.work.top, monitor_.work.right, monitor_.work.bottom);
    }
    dpi_ = newDpi;
}

bool DockWindow::WorkArea(RECT* out) const {
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (monitor_.handle && GetMonitorInfoW(monitor_.handle, &mi)) {
        *out = mi.rcWork;
        return true;
    }
    if (SystemParametersInfoW(SPI_GETWORKAREA, 0, out, 0)) return true;
    out->left = 0;
    out->top = 0;
    out->right = GetSystemMetrics(SM_CXSCREEN);
    out->bottom = GetSystemMetrics(SM_CYSCREEN);
    return false;
}

float DockWindow::LogicalWidth() const {
    return contentWidth_ > 0.0f ? contentWidth_ : (kPadX * 2.0f + kTile);
}

float DockWindow::LogicalHeight() const { return kBarHeight + kHeadroom; }

int DockWindow::IconPixelSize() const {
    return std::max(16, static_cast<int>(std::lround(kTile * DpiScale() * kRenderScale * kIconFill)));
}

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
    hwnd_ = CreateWindowExW(exStyle, kDockClass, L"Xianer Dock", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, hinst_,
                            this);
    if (!hwnd_) {
        log::Line(L"Dock: CreateWindowEx failed: %lu", GetLastError());
        return false;
    }
    // 接收从资源管理器/桌面拖来的应用或快捷方式：松手即固定到 Dock
    DragAcceptFiles(hwnd_, TRUE);

    renderer_ = std::make_unique<Renderer>();
    if (!renderer_->Init(hwnd_)) {
        log::Line(L"Dock: renderer init failed");
        renderer_.reset();
        return false;
    }

    ResolveMonitor(true);
    // 托盘字形按钮用系统图标字体：Win11 是 Segoe Fluent Icons，Win10 退回 Segoe MDL2 Assets
    textReady_ = text_.Init();
    if (textReady_) {
        if (text_.HasFamily(L"Segoe Fluent Icons")) {
            glyphFamily_ = L"Segoe Fluent Icons";
        } else if (text_.HasFamily(L"Segoe MDL2 Assets")) {
            glyphFamily_ = L"Segoe MDL2 Assets";
        } else {
            glyphFamily_ = L"Segoe UI Symbol";
        }
    }
    RebuildModel();
    Layout();
    log::Line(L"Dock: created with %zu items", items_.size());
    return true;
}

void DockWindow::RebuildModel() {
    // 设置里没有固定项时回落到内置默认列表
    const std::vector<DockItem> defaults = configuredItems_.empty() ? DefaultDockItems() : configuredItems_;

    // 旧项先搬出来：重建时按身份（固定项路径 / 镜像项 id）复用已有的图标位图与表面，
    // 这样任务栏镜像增删一项时只有新项需要提取图标和光栅化，其余视觉保持不动。
    std::vector<Item> oldItems = std::move(items_);
    items_.clear();
    auto takeOldPinned = [&oldItems](const std::wstring& path, Item& out) {
        for (auto& old : oldItems) {
            if (!old.running && !old.tray && old.path == path) {
                out = std::move(old);
                return true;
            }
        }
        return false;
    };
    auto takeOldRunning = [&oldItems](const std::wstring& id, Item& out) {
        for (auto& old : oldItems) {
            if (old.running && !old.tray && old.id == id) {
                out = std::move(old);
                return true;
            }
        }
        return false;
    };
    auto takeOldTrayToggle = [&oldItems](Item& out) {
        for (auto& old : oldItems) {
            if (old.trayToggle) {
                out = std::move(old);
                return true;
            }
        }
        return false;
    };

    std::vector<Item> pinned;
    pinned.reserve(defaults.size());
    for (const auto& spec : defaults) {
        if (!TargetExists(spec.target)) {
            log::Line(L"Dock: skip missing app '%ls'", spec.target.c_str());
            continue;
        }
        Item it;
        takeOldPinned(spec.target, it);
        it.name = spec.name.empty() ? spec.target : spec.name;
        it.path = spec.target;
        it.running = false;
        it.tray = false;
        it.id.clear();
        it.glyph.clear();
        it.separatorBefore = false;
        it.start = false;
        it.showDesktop = false;
        it.w = kTile;
        pinned.push_back(std::move(it));
    }
    if (pinned.empty()) {
        log::Line(L"Dock: no configured item available, falling back to explorer.exe");
        Item it;
        takeOldPinned(L"C:\\Windows\\explorer.exe", it);
        it.name = L"文件资源管理器";
        it.path = L"C:\\Windows\\explorer.exe";
        it.running = false;
        it.tray = false;
        it.id.clear();
        it.glyph.clear();
        it.separatorBefore = false;
        it.start = false;
        it.showDesktop = false;
        it.w = kTile;
        pinned.push_back(std::move(it));
    }

    std::vector<Item> running;
    running.reserve(runningItems_.size());
    for (const auto& spec : runningItems_) {
        // 与固定项重名或同目标（exe 路径）的镜像项不重复显示
        bool dup = false;
        for (const auto& p : pinned) {
            if (_wcsicmp(p.name.c_str(), spec.name.c_str()) == 0 ||
                (!p.path.empty() && _wcsicmp(p.path.c_str(), spec.iconSource.c_str()) == 0)) {
                dup = true;
                break;
            }
        }
        if (dup) continue;
        Item it;
        takeOldRunning(spec.id, it);
        it.name = spec.name;
        it.path = spec.iconSource;
        it.id = spec.id;
        it.glyph.clear();
        it.running = true;
        it.tray = false;
        it.start = false;
        it.showDesktop = false;
        it.w = kTile;
        it.separatorBefore = false;
        running.push_back(std::move(it));
    }
    if (!running.empty()) running.front().separatorBefore = true;

    // 托盘区不再平铺：整个托盘（表情/输入法/网络/音量…）收进 Dock 右侧一个「上拉框」按钮
    bool hasTrayToggle = false;
    Item trayToggle;
    if (!trayItems_.empty()) {
        hasTrayToggle = true;
        takeOldTrayToggle(trayToggle);
        trayToggle.name = L"托盘";
        trayToggle.path.clear();
        trayToggle.id.clear();
        trayToggle.glyph.clear();
        trayToggle.running = false;
        trayToggle.tray = false;
        trayToggle.start = false;
        trayToggle.trayToggle = true;
        trayToggle.showDesktop = false;
        trayToggle.separatorBefore = true;
        trayToggle.w = kTile;
    }

    // 最左 9 宫格按钮（替代任务栏开始按钮）：点击打开/关闭启动台
    Item start;
    start.name = L"启动台";
    start.start = true;
    start.trayToggle = false;
    start.separatorBefore = false;
    start.w = kTile;

    // 九宫格右侧：Windows「开始菜单」按钮（系统开始菜单 + 启动台两者都要）
    Item startMenu;
    startMenu.name = L"开始菜单";
    startMenu.startMenu = true;
    startMenu.trayToggle = false;
    startMenu.separatorBefore = false;
    startMenu.w = kTile;

    // 「显示桌面」窄条已移除（之前渲染成图标下方一条突兀的竖线）；显示桌面仍可用 Win+D
    items_.reserve(pinned.size() + running.size() + (hasTrayToggle ? 1 : 0) + 2);
    items_.push_back(std::move(start));
    items_.push_back(std::move(startMenu));
    for (auto& it : pinned) items_.push_back(std::move(it));
    for (auto& it : running) items_.push_back(std::move(it));
    if (hasTrayToggle) items_.push_back(std::move(trayToggle));

    // 依次排位：开始 + 固定区 +（分隔线 + 镜像区）+ 托盘区
    float cursor = kPadX;
    for (auto& it : items_) {
        if (it.separatorBefore) cursor += kSepWidth;
        it.x = cursor;
        cursor += it.w + kGap;
    }
    contentWidth_ = items_.empty() ? (kPadX * 2.0f + kTile) : (cursor - kGap + kPadX);
}

void DockWindow::SetSurfaceStyle(const SurfaceSettings& style) {
    if (style.opacity == style_.opacity && style.offsetX == style_.offsetX && style.offsetY == style_.offsetY) {
        return;
    }
    style_ = style;
    if (!hwnd_ || !renderer_) return;
    Layout();  // 位置偏移可能变了
    if (background_.valid()) RenderBackground();  // 透明度变了：只重画背景这一块表面
    log::Line(L"Dock: surface opacity %d offset %d,%d", style_.opacity, style_.offsetX, style_.offsetY);
}

void DockWindow::Layout() {
    if (!hwnd_ || !renderer_) return;

    const float s = DpiScale();
    const UINT winW = static_cast<UINT>(std::lround(LogicalWidth() * s));
    const UINT winH = static_cast<UINT>(std::lround(LogicalHeight() * s));
    const int margin = static_cast<int>(std::lround(kBottomMargin * s));

    int x = 0;
    int y = 0;
    // 贴显示器底边：浮动显示不占工作区，或系统任务栏已隐藏（隐藏后任务栏仍占着工作区，不应给它让位）
    const bool pinToMonitorBottom = floating_ || (taskbarHidden_ && monitor_.bounds.bottom > monitor_.bounds.top);
    if (appBarRegistered_ && appBarRect_.right > appBarRect_.left && appBarRect_.bottom > appBarRect_.top) {
        // AppBar 模式：预留条带就是 appBarRect_（底边 = 预留后的工作区底边），胶囊贴在条带底部上方 margin 处
        int stripBottom = appBarRect_.bottom;
        if (pinToMonitorBottom) stripBottom = monitor_.bounds.bottom;
        x = appBarRect_.left + ((appBarRect_.right - appBarRect_.left) - static_cast<int>(winW)) / 2;
        y = stripBottom - margin - static_cast<int>(winH);
    } else {
        RECT wa{};
        WorkArea(&wa);
        if (floating_ && monitor_.bounds.right > monitor_.bounds.left && monitor_.bounds.bottom > monitor_.bounds.top) {
            // 浮动显示：直接贴所在显示器底边居中，不依赖工作区
            const RECT& mb = monitor_.bounds;
            x = mb.left + ((mb.right - mb.left) - static_cast<int>(winW)) / 2;
            y = mb.bottom - static_cast<int>(winH) - margin;
        } else {
            const int bottom = pinToMonitorBottom ? monitor_.bounds.bottom : wa.bottom;
            x = wa.left + ((wa.right - wa.left) - static_cast<int>(winW)) / 2;
            y = bottom - static_cast<int>(winH) - margin;
        }
    }
    // 桌面美化里的位置调整：逻辑像素偏移，并保证窗口仍完整留在所在显示器内
    x += static_cast<int>(std::lround(style_.offsetX * s));
    y += static_cast<int>(std::lround(style_.offsetY * s));
    const RECT& mb = monitor_.bounds;
    if (mb.right > mb.left && mb.bottom > mb.top) {
        x = std::max<int>(mb.left, std::min<int>(x, mb.right - static_cast<int>(winW)));
        y = std::max<int>(mb.top, std::min<int>(y, mb.bottom - static_cast<int>(winH)));
    }

    RECT cur{};
    const bool samePlace = GetWindowRect(hwnd_, &cur) && cur.left == x && cur.top == y &&
                           (cur.right - cur.left) == static_cast<int>(winW) &&
                           (cur.bottom - cur.top) == static_cast<int>(winH);
    if (!samePlace) {
        SetWindowPos(hwnd_, HWND_TOPMOST, x, y, static_cast<int>(winW), static_cast<int>(winH), SWP_NOACTIVATE);
    }

    // 背景只在尺寸变化时重画；CreateSurface 把新视觉加在最底层（AddVisual(TRUE, nullptr) 是插到已有子视觉之下），
    // 所以重画后的背景天然在最底层；图标表面创建后再移到最上层（见下方 item 循环），不会被背景盖住
    if (!background_.valid() || background_.width() != winW || background_.height() != winH) {
        background_.Destroy();
        if (background_.Create(*renderer_, winW, winH)) {
            RenderBackground();
        } else {
            log::Line(L"Dock: background surface create failed (%ux%u)", winW, winH);
        }
    }

    // DPI 变化（迁移到另一块显示器或系统缩放变化）时已有点阵图尺寸不对，重新提取图标；
    // 新图标到位前先按旧位图缩放绘制，不出现空白。
    const int newIconPx = IconPixelSize();
    if (newIconPx != iconPx_) {
        iconPx_ = newIconPx;
        for (auto& it : items_) {
            it.iconLoaded = false;
            it.iconQueued = false;
        }
        log::Line(L"Dock: icon size -> %d px", newIconPx);
    }

    const UINT tilePx = static_cast<UINT>(std::lround(kTile * s * kRenderScale));
    for (size_t i = 0; i < items_.size(); ++i) {
        Item& it = items_[i];
        // 「显示桌面」窄条不需要 1.3 倍的光栅化余量（不做悬停放大），宽度按逻辑宽 × DPI
        const UINT itemW = it.showDesktop ? static_cast<UINT>(std::lround(it.w * s))
                                          : static_cast<UINT>(std::lround(it.w * s * kRenderScale));
        // 已存在的表面（尺寸没变）直接保留，只给新项或 DPI 变化时重建
        if (it.surface.valid() && it.surface.width() == itemW) continue;
        it.surface.Destroy();
        if (!it.surface.Create(*renderer_, itemW, tilePx)) {
            log::Line(L"Dock: item %zu surface create failed (%ux%u)", i, itemW, tilePx);
            continue;
        }
        // 图标必须叠在背景之上：CreateSurface 默认把新视觉放到最底层（背景之下），这里挪到最上层
        renderer_->root()->RemoveVisual(it.surface.visual());
        renderer_->root()->AddVisual(it.surface.visual(), FALSE, nullptr);
        RenderItemTile(i);
    }
    ApplyTransforms();
    EnsureIconJobs();
}

void DockWindow::RegisterAppBar() {
    if (!hwnd_ || appBarRegistered_ || floating_) return;
    APPBARDATA abd{};
    abd.cbSize = sizeof(abd);
    abd.hWnd = hwnd_;
    abd.uCallbackMessage = kMsgAppBar;
    if (SHAppBarMessage(ABM_NEW, &abd)) {
        appBarRegistered_ = true;
        log::Line(L"Dock: appbar registered");
    } else {
        log::Line(L"Dock: appbar register failed: %lu", GetLastError());
    }
}

void DockWindow::UnregisterAppBar() {
    if (!appBarRegistered_) return;
    APPBARDATA abd{};
    abd.cbSize = sizeof(abd);
    abd.hWnd = hwnd_;
    SHAppBarMessage(ABM_REMOVE, &abd);
    appBarRegistered_ = false;
    appBarRect_ = {};
    log::Line(L"Dock: appbar removed");
}

void DockWindow::UpdateAppBarPos() {
    if (!hwnd_ || !appBarRegistered_ || floating_ || inAppBarUpdate_) return;
    inAppBarUpdate_ = true;

    const float s = DpiScale();
    const LONG strip = static_cast<LONG>(std::lround((kBarHeight + kBottomMargin) * s));
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    HMONITOR mon = monitor_.handle;
    if (!mon || !GetMonitorInfoW(mon, &mi)) {
        // 显示器被拔掉或句柄失效：重新解析显示器（会回落到主显示器）再取几何
        ResolveMonitor(true);
        mon = monitor_.handle;
    }
    if (!mon || !GetMonitorInfoW(mon, &mi)) {
        inAppBarUpdate_ = false;
        return;
    }

    APPBARDATA abd{};
    abd.cbSize = sizeof(abd);
    abd.hWnd = hwnd_;
    abd.uEdge = ABE_BOTTOM;
    abd.rc = {mi.rcMonitor.left, mi.rcMonitor.bottom - strip, mi.rcMonitor.right, mi.rcMonitor.bottom};
    if (!taskbarHidden_) {
        SHAppBarMessage(ABM_QUERYPOS, &abd);
        // QUERYPOS 会避开任务栏/其它 appbar；保持自己的条带高度，贴着调整后的底边往上放
        abd.rc.top = abd.rc.bottom - strip;
    }
    // taskbarHidden_：系统任务栏虽已不可见但仍占着工作区、会被 QUERYPOS 避让，Dock 替代它直接贴显示器底边
    if (abd.rc.top < mi.rcMonitor.top) abd.rc.top = mi.rcMonitor.top;
    if (!EqualRect(&abd.rc, &appBarRect_)) {
        const RECT want = abd.rc;
        SHAppBarMessage(ABM_SETPOS, &abd);
        appBarRect_ = abd.rc;
        inAppBarUpdate_ = false;
        if (!EqualRect(&want, &appBarRect_)) {
            // SETPOS 返回的是系统最终采纳的矩形，后续定位以它为准
        }
        log::Line(L"Dock: appbar rect %ld,%ld,%ld,%ld", appBarRect_.left, appBarRect_.top, appBarRect_.right,
                  appBarRect_.bottom);
        return;
    }
    inAppBarUpdate_ = false;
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

    // 桌面美化里的透明度：只作用于背景（图标与托盘字形保持不透明）；完全透明 = 只留图标
    const float f = SurfaceOpacityFactor(style_.opacity);
    if (f > 0.0f) {
        const D2D1_ROUNDED_RECT body = D2D1::RoundedRect(
            D2D1::RectF(stroke * 0.5f, top + stroke * 0.5f, W - stroke * 0.5f, H - stroke * 0.5f), radius, radius);
        brush->SetColor(D2D1::ColorF(0.08f, 0.09f, 0.12f, 0.66f * f));
        dc->FillRoundedRectangle(&body, brush.Get());
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f * f));
        dc->DrawRoundedRectangle(&body, brush.Get(), stroke);

        // 固定区与镜像区之间的细竖线
        const float tileTop = top + (barH - kTile * s) * 0.5f;
        for (const auto& it : items_) {
            if (!it.separatorBefore) continue;
            const float lineX = (it.x - kSepWidth * 0.5f) * s;
            brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.22f * f));
            dc->DrawLine(D2D1::Point2F(lineX, tileTop + 8.0f * s),
                         D2D1::Point2F(lineX, tileTop + (kTile - 8.0f) * s), brush.Get(), kSepLine * s);
        }
    }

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

    // 「显示桌面」窄条：一根竖线（悬停加亮），没有磁贴底块
    if (it.showDesktop) {
        const bool hot = static_cast<int>(index) == hovered_;
        const float H = static_cast<float>(it.surface.height());
        const float lineH = hot ? H * 0.62f : H * 0.44f;
        const float cx = C * 0.5f;
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, hot ? 0.75f : 0.38f));
        dc->DrawLine(D2D1::Point2F(cx, (H - lineH) * 0.5f), D2D1::Point2F(cx, (H + lineH) * 0.5f), brush.Get(),
                     std::max(1.5f, DpiScale()));
        return it.surface.EndDraw();
    }

    // 图标没有底块背景（只保留悬停放大）；最左「启动台」按钮是 3×3 九宫格（矢量绘制，不需要图标提取）
    if (it.start) {
        const float H = static_cast<float>(it.surface.height());
        // 九宫格整体占据与其他应用图标一样大的区域（kIconFill），视觉尺寸一致
        const float span = std::min(C, H) * kIconFill;
        const float unit = span / 3.6f;
        const float gapR = unit * 0.30f;
        const float total = unit * 3.0f + gapR * 2.0f;
        const float ox = (C - total) * 0.5f;
        const float oy = (H - total) * 0.5f;
        const bool hot = static_cast<int>(index) == hovered_;
        brush->SetColor(D2D1::ColorF(0.42f, 0.62f, 1.0f, hot ? 1.0f : 0.95f));
        for (int gy = 0; gy < 3; ++gy) {
            for (int gx = 0; gx < 3; ++gx) {
                const float r = unit * 0.30f;
                D2D1_ROUNDED_RECT q = D2D1::RoundedRect(
                    D2D1::RectF(ox + gx * (unit + gapR), oy + gy * (unit + gapR),
                                ox + gx * (unit + gapR) + unit, oy + gy * (unit + gapR) + unit),
                    r, r);
                dc->FillRoundedRectangle(&q, brush.Get());
            }
        }
        return it.surface.EndDraw();
    }

    // 「开始菜单」按钮：Windows 四格蓝色 logo（矢量绘制）
    if (it.startMenu) {
        const float H = static_cast<float>(it.surface.height());
        // 四宫格 Windows logo 同样占满与应用图标相同的区域内接框
        const float span = std::min(C, H) * kIconFill;
        const float unit = span / 2.16f;
        const float gap = unit * 0.16f;
        const float total = unit * 2.0f + gap;
        const float ox = (C - total) * 0.5f;
        const float oy = (H - total) * 0.5f;
        const bool hot = static_cast<int>(index) == hovered_;
        brush->SetColor(D2D1::ColorF(0.0f, 0.47f, 0.83f, hot ? 1.0f : 0.94f));
        for (int gy = 0; gy < 2; ++gy) {
            for (int gx = 0; gx < 2; ++gx) {
                const float r = unit * 0.10f;
                D2D1_ROUNDED_RECT q = D2D1::RoundedRect(
                    D2D1::RectF(ox + gx * (unit + gap), oy + gy * (unit + gap), ox + gx * (unit + gap) + unit,
                                oy + gy * (unit + gap) + unit),
                    r, r);
                dc->FillRoundedRectangle(&q, brush.Get());
            }
        }
        return it.surface.EndDraw();
    }

    // 托盘「上拉框」按钮：向上尖角（chevron-up），展开时高亮
    if (it.trayToggle) {
        const float H = static_cast<float>(it.surface.height());
        const float w = C * 0.17f;
        const float hh = C * 0.085f;
        const bool hot = static_cast<int>(index) == hovered_ || trayPanelOpen_;
        const float cx = C * 0.5f;
        const float cy = H * 0.5f + hh * 0.5f;
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, hot ? 0.95f : 0.68f));
        ComPtr<ID2D1StrokeStyle> strokeStyle;
        ID2D1Factory1* factory = renderer_ ? renderer_->d2dFactory() : nullptr;
        if (factory &&
            SUCCEEDED(factory->CreateStrokeStyle(
                D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                            D2D1_LINE_JOIN_ROUND, 10.0f),
                nullptr, 0, strokeStyle.Put()))) {
            dc->DrawLine(D2D1::Point2F(cx - w, cy + hh), D2D1::Point2F(cx, cy - hh), brush.Get(), C * 0.06f,
                         strokeStyle.Get());
            dc->DrawLine(D2D1::Point2F(cx, cy - hh), D2D1::Point2F(cx + w, cy + hh), brush.Get(), C * 0.06f,
                         strokeStyle.Get());
        } else {
            dc->DrawLine(D2D1::Point2F(cx - w, cy + hh), D2D1::Point2F(cx, cy - hh), brush.Get(), C * 0.06f);
            dc->DrawLine(D2D1::Point2F(cx, cy - hh), D2D1::Point2F(cx + w, cy + hh), brush.Get(), C * 0.06f);
        }
        return it.surface.EndDraw();
    }

    const float box = C * kIconFill;
    const float off = (C - box) * 0.5f;
    bool drewIcon = atlas_.Draw(dc, it.iconSprite, D2D1::RectF(off, off, off + box, off + box));
    if (!drewIcon && it.tray && textReady_) {
        // 托盘字形按钮（网络/音量/输入法…）：直接用 UIA 给出的图标字形按系统图标字体绘制；
        // 应用托盘图标在图标提取完成前用名字首字占位。
        const bool isGlyph = !it.glyph.empty();
        const std::wstring text = isGlyph ? it.glyph : (it.name.empty() ? L"?" : it.name.substr(0, 1));
        IDWriteTextFormat* fmt =
            text_.Format(C * (isGlyph ? 0.46f : 0.36f), DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER,
                         false, isGlyph ? glyphFamily_.c_str() : nullptr);
        if (fmt) {
            text_.Draw(dc, text, D2D1::RectF(0.0f, 0.0f, C, C), fmt,
                       D2D1::ColorF(1.0f, 1.0f, 1.0f, isGlyph ? 0.92f : 0.78f));
        }
    }
    return it.surface.EndDraw();
}

void DockWindow::ApplyTransforms() {
    if (!renderer_) return;
    if (items_.empty()) {
        renderer_->Commit();
        return;
    }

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
        // 显示桌面窄条不参与悬停放大（scale 恒为 1）
        const float D = it.showDesktop ? (it.w * s) : (it.w * s * it.scale);
        const float k = D / C;
        const float centerX = (it.x + it.w * 0.5f) * s;
        const D2D1_MATRIX_3X2_F m = {k, 0.0f, 0.0f, k, centerX - D * 0.5f, anchorY - D};
        it.surface.visual()->SetTransform(m);
    }
    renderer_->Commit();
}

int DockWindow::HitTest(int clientX, int clientY) const {
    int idx = -1;
    if (items_.empty()) return idx;
    const float s = DpiScale();
    const float lx = static_cast<float>(clientX) / s;
    const float ly = static_cast<float>(clientY) / s;
    if (ly >= kHeadroom - 8.0f && ly <= LogicalHeight() + 2.0f) {
        // 逐项矩形命中（含 kGap 的一半作为间隙容差）；「开始」与窄条也一并覆盖
        float best = 1e9f;
        for (size_t i = 0; i < items_.size(); ++i) {
            const Item& it = items_[i];
            const float lo = it.x - kGap * 0.5f;
            const float hi = it.x + it.w + kGap * 0.5f;
            if (lx < lo || lx > hi) continue;
            const float d = std::fabs(lx - (it.x + it.w * 0.5f));
            if (d < best) {
                best = d;
                idx = static_cast<int>(i);
            }
        }
    }
    return idx;
}

void DockWindow::UpdateHover(int clientX, int clientY) { SetHover(HitTest(clientX, clientY)); }

void DockWindow::SetHover(int index) {
    const int oldHovered = hovered_;
    if (index == hovered_) return;
    hovered_ = index;

    for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
        float t = 1.0f;
        if (hovered_ >= 0) {
            const int d = std::abs(i - hovered_);
            if (d == 0 && !items_[static_cast<size_t>(i)].showDesktop) {
                t = kWaveCenter;
            } else if (d == 1) {
                t = kWaveNeighbor;
            } else if (d == 2) {
                t = kWaveNext;
            }
        }
        items_[static_cast<size_t>(i)].target = t;
    }
    // 悬停预览：图标停留达延迟才弹出；换到别的项先收起旧预览，鼠标离开 Dock 交给预览窗口按光标自行收起
    CancelPreviewTimer();
    if (trayPanelOpen_) {
        // 托盘上拉框开着时不弹窗口预览（两个浮层不叠在一起）
        previewIdx_ = -1;
    } else if (index >= 0 && index < static_cast<int>(items_.size())) {
        const Item& it = items_[static_cast<size_t>(index)];
        const bool previewable =
            it.running || (!it.tray && !it.start && !it.startMenu && !it.showDesktop && !it.trayToggle);
        if (previewable) {
            if (previewShownIdx_ != index) {
                if (previewShownIdx_ != -1) HidePreviewNow();
                previewIdx_ = index;
                previewTimer_ = SetTimer(hwnd_, kPreviewTimerId, kPreviewDelayMs, nullptr);
                if (previewTimer_ == 0) {
                    previewIdx_ = -1;
                    ShowPreviewFor(index);
                }
            }
        } else if (previewShownIdx_ != -1) {
            HidePreviewNow();
        }
    } else {
        // index == -1：鼠标离开 Dock 窗口；已显示的预览保持，由预览窗口按光标位置决定何时收起
        previewIdx_ = -1;
    }
    // 显示桌面窄条 / 托盘按钮不参与波浪放大，但悬停要加亮：状态变化时重绘这两块表面（输入驱动，静止零重绘）
    for (int i : {oldHovered, hovered_}) {
        if (i >= 0 && i < static_cast<int>(items_.size()) &&
            (items_[static_cast<size_t>(i)].showDesktop || items_[static_cast<size_t>(i)].trayToggle)) {
            RenderItemTile(static_cast<size_t>(i));
        }
    }
    StartAnimation();
}

void DockWindow::CancelPreviewTimer() {
    if (previewTimer_ && hwnd_) KillTimer(hwnd_, kPreviewTimerId);
    previewTimer_ = 0;
}

void DockWindow::HidePreviewNow() {
    CancelPreviewTimer();
    previewIdx_ = -1;
    if (previewShownIdx_ == -1) return;
    previewShownIdx_ = -1;
    if (previewHide_) previewHide_();
}

void DockWindow::OnPreviewHidden() {
    previewShownIdx_ = -1;
    previewIdx_ = -1;
}

void DockWindow::ShowPreviewFor(int index) {
    if (!hwnd_ || index < 0 || index >= static_cast<int>(items_.size())) return;
    const Item& it = items_[static_cast<size_t>(index)];
    RECT wr{};
    if (!GetWindowRect(hwnd_, &wr)) return;
    const float s = DpiScale();
    RECT anchor{};
    anchor.left = wr.left + static_cast<int>(std::lround(it.x * s));
    anchor.right = wr.left + static_cast<int>(std::lround((it.x + it.w) * s));
    anchor.top = wr.top + static_cast<int>(std::lround((LogicalHeight() - kBarHeight) * s));
    anchor.bottom = wr.bottom;
    DockPreviewTarget t;
    t.running = it.running;
    t.name = it.name;
    if (it.running) {
        t.id = it.id;
        t.iconSource = it.path;
    } else {
        t.path = it.path;
    }
    previewShownIdx_ = index;
    previewIdx_ = -1;
    if (previewShow_) previewShow_(t, anchor);
    else previewShownIdx_ = -1;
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
    const Item& it = items_[index];
    HidePreviewNow();
    if (it.start) {
        log::Line(L"Dock: launchpad button");
        if (startHandler_) startHandler_();
        return;
    }
    if (it.startMenu) {
        log::Line(L"Dock: start menu button");
        if (startMenuHandler_) startMenuHandler_();
        return;
    }
    if (it.showDesktop) {
        log::Line(L"Dock: show desktop");
        if (showDesktopHandler_) showDesktopHandler_();
        return;
    }
    if (it.trayToggle) {
        RECT wr{};
        RECT anchor{};
        if (GetWindowRect(hwnd_, &wr)) {
            const float s = DpiScale();
            anchor.left = wr.left + static_cast<int>(std::lround(it.x * s));
            anchor.right = wr.left + static_cast<int>(std::lround((it.x + it.w) * s));
            anchor.top = wr.top + static_cast<int>(std::lround((LogicalHeight() - kBarHeight) * s));
            anchor.bottom = wr.bottom;
        }
        log::Line(L"Dock: tray toggle");
        if (trayToggleHandler_) trayToggleHandler_(anchor);
        return;
    }
    if (it.running) {
        log::Line(L"Dock: activate running '%ls' (%ls)", it.name.c_str(), it.id.c_str());
        if (runningActivate_) runningActivate_(it.id);
        return;
    }
    if (pinnedActivate_) {
        log::Line(L"Dock: pinned click '%ls'", it.path.c_str());
        pinnedActivate_(it.path);
        return;
    }
    const HINSTANCE r = ShellExecuteW(nullptr, L"open", it.path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    log::Line(L"Dock: launch '%ls' -> %lld", it.path.c_str(), static_cast<long long>(reinterpret_cast<INT_PTR>(r)));
}

void DockWindow::StartIconLoader() {
    if (iconThread_.joinable()) return;
    iconStop_ = false;
    iconThread_ = std::thread([this]() {
        const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        for (;;) {
            IconJob job;
            {
                std::unique_lock lk(iconMutex_);
                iconCv_.wait(lk, [this] { return iconStop_.load() || !iconJobs_.empty(); });
                if (iconStop_.load()) break;
                job = std::move(iconJobs_.front());
                iconJobs_.pop_front();
            }
            // 通用图标缓存：先查进程内存 LRU，再查磁盘（按像素尺寸分目录），都没有才调 Shell 提取
            const uint64_t stamp = AssetFileStamp(job.path);
            const AssetDiskCache disk(AssetKind::Icon, job.sizePx);
            IconPixels px;
            const AssetHit hit = SharedAssetCache().Load(AssetKind::Icon, job.path, job.sizePx, stamp, px, &disk);
            bool ready = hit != AssetHit::Miss;
            if (!ready && ExtractShellIcon(job.path, job.sizePx, px)) {
                if (!px.empty()) SharedAssetCache().Store(AssetKind::Icon, job.path, job.sizePx, stamp, px, &disk);
                ready = !px.empty();
            }
            if (ready) {
                {
                    std::lock_guard lk(iconMutex_);
                    if (iconStop_.load()) break;
                    pendingIcons_[job.token] = PendingIcon{std::move(px), job.sizePx};
                }
                PostMessageW(hwnd_, kMsgIconReady, static_cast<WPARAM>(job.token), 0);
            }
        }
        if (SUCCEEDED(hrCom)) CoUninitialize();
    });
}

void DockWindow::StopIconLoader() {
    {
        std::lock_guard lk(iconMutex_);
        iconStop_ = true;
        iconJobs_.clear();
        pendingIcons_.clear();
    }
    iconCv_.notify_all();
    if (iconThread_.joinable()) iconThread_.join();
}

void DockWindow::EnsureIconJobs() {
    if (!hwnd_ || items_.empty()) return;
    StartIconLoader();

    std::vector<IconJob> jobs;
    const int px = IconPixelSize();
    for (auto& it : items_) {
        if (it.iconLoaded || it.iconQueued || it.path.empty()) continue;
        it.iconToken = nextIconToken_++;
        it.iconQueued = true;
        jobs.push_back(IconJob{it.iconToken, it.path, px});
    }
    if (jobs.empty()) return;
    {
        std::lock_guard lk(iconMutex_);
        if (iconStop_.load()) return;
        for (auto& j : jobs) iconJobs_.push_back(std::move(j));
    }
    iconCv_.notify_one();
}

void DockWindow::OnIconReady(uint64_t token) {
    PendingIcon pending;
    {
        std::lock_guard lk(iconMutex_);
        auto f = pendingIcons_.find(token);
        if (f == pendingIcons_.end()) return;
        pending = std::move(f->second);
        pendingIcons_.erase(f);
    }
    if (pending.px.empty() || !renderer_) return;

    size_t idx = items_.size();
    for (size_t i = 0; i < items_.size(); ++i) {
        if (items_[i].iconToken == token) {
            idx = i;
            break;
        }
    }
    if (idx == items_.size()) return;  // 项在等待期间已被移除
    Item& it = items_[idx];

    it.iconQueued = false;
    it.iconLoaded = true;
    const int px = pending.sizePx;
    const std::wstring key = AssetIconKey(it.path, px);
    AtlasSprite sprite;
    std::vector<std::wstring> evicted;
    if (!atlas_.Insert(*renderer_, key, pending.px, &sprite, &evicted)) {
        log::Line(L"Dock: icon atlas insert failed for '%ls' (%dx%d)", it.name.c_str(), pending.px.width,
                  pending.px.height);
        return;
    }
    if (!evicted.empty()) log::Line(L"Dock: icon atlas evicted %zu entries", evicted.size());
    it.iconSprite = sprite;
    if (!RenderItemTile(idx)) log::Line(L"Dock: tile render failed for item %zu", idx);
    log::Line(L"Dock: icon ready '%ls' (%dx%d)", it.name.c_str(), pending.px.width, pending.px.height);
}

void DockWindow::SetPeekActive(bool active) {
    if (peekActive_ == active) return;
    peekActive_ = active;
}

void DockWindow::SetTaskbarHidden(bool hidden) {
    if (taskbarHidden_ == hidden) return;
    taskbarHidden_ = hidden;
    if (!hwnd_ || !visible_) return;
    if (appBarRegistered_) UpdateAppBarPos();
    Layout();
    log::Line(L"Dock: taskbar hidden -> %ls", hidden ? L"on (dock moved to screen bottom)" : L"off");
}

void DockWindow::SetFloating(bool floating) {
    if (floating_ == floating) return;
    floating_ = floating;
    if (!hwnd_) return;
    if (floating_) {
        // 浮动显示：撤销 AppBar，不再为 Dock 预留工作区（最大化窗口可延伸到屏幕底部）
        UnregisterAppBar();
        if (visible_) Layout();
    } else if (visible_) {
        RegisterAppBar();
        if (appBarRegistered_) UpdateAppBarPos();
        Layout();
    }
    log::Line(L"Dock: floating -> %ls", floating ? L"on (no work area reserved)" : L"off");
}

void DockWindow::SetMonitor(const std::wstring& device) {
    if (monitorDevice_ == device) return;
    monitorDevice_ = device;
    if (!hwnd_) return;
    ResolveMonitor(true);
    const bool wasAppBar = appBarRegistered_;
    if (wasAppBar) UnregisterAppBar();
    if (visible_ && wasAppBar) RegisterAppBar();
    if (visible_ && appBarRegistered_) UpdateAppBarPos();
    Layout();
}

void DockWindow::Show() {
    if (!hwnd_) return;
    autoHidden_ = false;
    if (!floating_) {
        RegisterAppBar();
        if (appBarRegistered_) UpdateAppBarPos();
    }
    Layout();
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    visible_ = true;
}

void DockWindow::Hide() {
    if (!hwnd_) return;
    StopAnimation();
    HidePreviewNow();
    if (hovered_ != -1) SetHover(-1);
    ShowWindow(hwnd_, SW_HIDE);
    visible_ = false;
    autoHidden_ = false;
    UnregisterAppBar();
}

void DockWindow::Toggle() {
    if (visible_) {
        Hide();
    } else {
        Show();
    }
}

void DockWindow::SetItems(std::vector<DockItem> items) {
    if (!hwnd_ || !renderer_) {
        configuredItems_ = std::move(items);
        return;
    }
    StopAnimation();
    HidePreviewNow();
    hovered_ = -1;
    configuredItems_ = std::move(items);
    RebuildModel();
    for (auto& it : items_) {
        it.scale = 1.0f;
        it.target = 1.0f;
    }
    Layout();
    log::Line(L"Dock: pinned items updated -> %zu items", items_.size());
}

void DockWindow::SetRunningItems(std::vector<DockRunningItem> items) {
    if (SameRunningSpecs(runningItems_, items)) return;
    runningItems_ = std::move(items);
    if (!hwnd_ || !renderer_) return;

    StopAnimation();
    HidePreviewNow();
    hovered_ = -1;
    RebuildModel();
    for (auto& it : items_) {
        it.scale = 1.0f;
        it.target = 1.0f;
    }
    Layout();
    log::Line(L"Dock: running items %zu -> %zu dock items", runningItems_.size(), items_.size());
}

void DockWindow::SetRunningActivateHandler(std::function<void(const std::wstring&)> handler) {
    runningActivate_ = std::move(handler);
}

void DockWindow::SetPinnedActivateHandler(std::function<void(const std::wstring&)> handler) {
    pinnedActivate_ = std::move(handler);
}

void DockWindow::SetTrayItems(std::vector<DockTrayItem> items) {
    if (SameTraySpecs(trayItems_, items)) return;
    trayItems_ = std::move(items);
    if (!hwnd_ || !renderer_) return;

    StopAnimation();
    HidePreviewNow();
    hovered_ = -1;
    RebuildModel();
    for (auto& it : items_) {
        it.scale = 1.0f;
        it.target = 1.0f;
    }
    Layout();
    log::Line(L"Dock: tray items %zu -> %zu dock items", trayItems_.size(), items_.size());
}

void DockWindow::SetPreviewHandlers(std::function<void(const DockPreviewTarget&, const RECT&)> show,
                                    std::function<void()> hide) {
    previewShow_ = std::move(show);
    previewHide_ = std::move(hide);
}

void DockWindow::SetTrayToggleHandler(std::function<void(const RECT&)> handler) {
    trayToggleHandler_ = std::move(handler);
}

void DockWindow::SetTrayPanelOpen(bool open) {
    if (trayPanelOpen_ == open) return;
    trayPanelOpen_ = open;
    if (open) HidePreviewNow();
    for (size_t i = 0; i < items_.size(); ++i) {
        if (items_[i].trayToggle) {
            RenderItemTile(i);
            break;
        }
    }
}

void DockWindow::SetStartHandler(std::function<void()> handler) { startHandler_ = std::move(handler); }

void DockWindow::SetStartMenuHandler(std::function<void()> handler) { startMenuHandler_ = std::move(handler); }

void DockWindow::SetShowDesktopHandler(std::function<void()> handler) { showDesktopHandler_ = std::move(handler); }

bool DockWindow::barScreenRect(RECT* out) const {
    if (!out || !hwnd_) return false;
    RECT wr{};
    if (!GetWindowRect(hwnd_, &wr)) return false;
    const float s = DpiScale();
    RECT r = wr;
    r.top = wr.top + static_cast<int>(std::lround((LogicalHeight() - kBarHeight) * s));
    *out = r;
    return true;
}

void DockWindow::SetTrayContextMenuHandler(std::function<void(const std::wstring&)> handler) {
    trayContextMenu_ = std::move(handler);
}

void DockWindow::SetContextMenuHandler(std::function<void(const DockContextTarget&)> handler) {
    contextMenu_ = std::move(handler);
}

void DockWindow::SetDropHandler(std::function<void(std::vector<std::wstring>)> handler) {
    dropHandler_ = std::move(handler);
}

void DockWindow::OnTaskbarCreated() {
    if (!hwnd_ || !visible_) return;
    if (floating_) {
        UnregisterAppBar();
        Layout();
        return;
    }
    if (appBarRegistered_) {
        APPBARDATA abd{};
        abd.cbSize = sizeof(abd);
        abd.hWnd = hwnd_;
        SHAppBarMessage(ABM_REMOVE, &abd);
        appBarRegistered_ = false;
    }
    appBarRect_ = {};
    RegisterAppBar();
    if (appBarRegistered_) UpdateAppBarPos();
    Layout();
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
            OnIconReady(static_cast<uint64_t>(wp));
            return 0;
        case WM_TIMER:
            if (wp == kAnimTimerId) {
                StepAnimation();
                return 0;
            }
            if (wp == kPreviewTimerId) {
                CancelPreviewTimer();
                const int idx = previewIdx_;
                previewIdx_ = -1;
                if (idx >= 0 && idx == hovered_) ShowPreviewFor(idx);
                return 0;
            }
            break;
        case WM_DROPFILES: {
            // 拖到 Dock 上松手：取出所有路径交给 App 固定（去重、上限、落盘都在 App 里）
            HDROP drop = reinterpret_cast<HDROP>(wp);
            const UINT count = DragQueryFileW(drop, 0xFFFFFFFFu, nullptr, 0);
            std::vector<std::wstring> paths;
            paths.reserve(count);
            for (UINT i = 0; i < count; ++i) {
                const UINT len = DragQueryFileW(drop, i, nullptr, 0);
                if (len == 0) continue;
                std::wstring path(len + 1, L'\0');
                const UINT got = DragQueryFileW(drop, i, path.data(), len + 1);
                if (got == 0) continue;
                path.resize(got);
                paths.push_back(std::move(path));
            }
            DragFinish(drop);
            if (!paths.empty() && dropHandler_) dropHandler_(std::move(paths));
            return 0;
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
            UpdateHover(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            return 0;
        }
        case WM_MOUSELEAVE:
            trackingMouse_ = false;
            UpdateHover(-1, -1);
            return 0;
        case WM_LBUTTONUP: {
            // 直接按坐标命中（不依赖此前的 WM_MOUSEMOVE）：真实鼠标点击前必然移动过指针，
            // 但程序化注入/触控等路径可能直接落点，这里以命中为准。
            const int idx = HitTest(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            if (idx >= 0 && idx < static_cast<int>(items_.size())) {
                LaunchItem(static_cast<size_t>(idx));
            }
            return 0;
        }
        case WM_RBUTTONUP: {
            const int idx = HitTest(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            HidePreviewNow();
            if (idx >= 0 && idx < static_cast<int>(items_.size())) {
                const Item& it = items_[static_cast<size_t>(idx)];
                if (it.start || it.startMenu || it.showDesktop || it.trayToggle) {
                    // 启动台/开始菜单/托盘按钮/显示桌面没有右键菜单
                    return 0;
                }
                if (it.tray) {
                    // 托盘项的右键：在真实托盘按钮位置弹系统菜单（等同右键任务栏托盘图标）
                    if (trayContextMenu_) trayContextMenu_(it.id);
                    return 0;
                }
                if (contextMenu_) {
                    DockContextTarget t;
                    t.running = it.running;
                    t.name = it.name;
                    t.id = it.id;
                    t.path = it.path;
                    contextMenu_(t);
                }
            }
            return 0;
        }
        case kMsgAppBar: {
            const UINT code = static_cast<UINT>(LOWORD(wp));
            if (code == ABN_POSCHANGED) {
                UpdateAppBarPos();
                Layout();
            } else if (code == ABN_FULLSCREENAPP) {
                // 全屏应用（视频/游戏）出现时临时藏起 Dock；退出全屏后恢复。
                // 本程序自己的全屏预览覆盖窗也会触发该通知，此时保持 Dock 不动
                if (peekActive_) return 0;
                if (lp) {
                    if (visible_ && !autoHidden_) {
                        ShowWindow(hwnd_, SW_HIDE);
                        autoHidden_ = true;
                        log::Line(L"Dock: hidden for fullscreen app");
                    }
                } else if (autoHidden_) {
                    autoHidden_ = false;
                    if (visible_) ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
                    log::Line(L"Dock: restored after fullscreen app");
                }
            }
            return 0;
        }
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
        case WM_DPICHANGED: {
            const UINT newDpi = HIWORD(wp) ? HIWORD(wp) : LOWORD(wp);
            if (newDpi && newDpi != dpi_) {
                dpi_ = newDpi;
                log::Line(L"Dock: dpi -> %u (scale %.2f)", dpi_, DpiScale());
            }
            UpdateAppBarPos();
            Layout();
            return 0;
        }
        case WM_DISPLAYCHANGE:
            ResolveMonitor(true);
            if (visible_) UpdateAppBarPos();
            Layout();
            return 0;
        case WM_SETTINGCHANGE:
            if (wp == SPI_SETWORKAREA) {
                if (!inAppBarUpdate_) {
                    UpdateAppBarPos();
                    Layout();
                }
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
