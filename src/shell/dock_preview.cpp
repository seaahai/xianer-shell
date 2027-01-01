#include "shell/dock_preview.h"

#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "platform/log.h"
#include "platform/monitor.h"

namespace xs {
namespace {

constexpr wchar_t kClass[] = L"XianerShell.Preview";
constexpr wchar_t kPeekClass[] = L"XianerShell.Peek";
// 全屏预览覆盖窗底色（窗口内容按原始比例最大化居中，其余留黑）
constexpr COLORREF kColPeekBg = RGB(9, 10, 13);

// 逻辑像素（96 DPI）布局
constexpr float kCardW = 200.0f;
constexpr float kThumbW = 184.0f;
constexpr float kThumbH = 104.0f;
constexpr float kThumbPad = 8.0f;
constexpr float kTitleH = 26.0f;
constexpr float kCardH = kThumbPad + kThumbH + 4.0f + kTitleH + kThumbPad;
constexpr float kGap = 10.0f;
constexpr float kPad = 10.0f;
constexpr float kIconSize = 16.0f;
constexpr int kMaxCols = 4;

constexpr UINT_PTR kPollTimer = 1;
constexpr UINT kPollMs = 80;
// Win11 圆角窗口属性（部分 SDK 头里缺这个枚举，直接用数值）
constexpr DWORD kDwmCornerPreference = 33;  // DWMWA_WINDOW_CORNER_PREFERENCE
constexpr int kDwmCornerRound = 2;          // DWMWCP_ROUND

// 窗口的正常位置/尺寸矩形：最小化窗口的 GetWindowRect 会返回 -32000 附近的图标占位矩形（宽高比失真），
// 最小化时改用 GetWindowPlacement 的 rcNormalPosition 还原正常宽高比。
RECT WindowBoundsRect(HWND hwnd) {
    WINDOWPLACEMENT wp{};
    wp.length = sizeof(wp);
    if (GetWindowPlacement(hwnd, &wp)) {
        const UINT st = wp.showCmd & 0x0Fu;
        if (st == SW_SHOWMINIMIZED || st == SW_MINIMIZE || st == SW_SHOWMINNOACTIVE) {
            const RECT r = wp.rcNormalPosition;
            if (r.right > r.left && r.bottom > r.top) return r;
        }
    }
    RECT r{};
    if (!GetWindowRect(hwnd, &r) || r.right <= r.left || r.bottom <= r.top) r = {0, 0, 16, 10};
    return r;
}

// 把 src 宽高比的矩形等比缩放并居中放进 box（保持比例，多余部分留边）
RECT FitAspect(const RECT& src, const RECT& box) {
    const double sw = std::max(1, RectWidth(src));
    const double sh = std::max(1, RectHeight(src));
    const double bw = std::max(1, RectWidth(box));
    const double bh = std::max(1, RectHeight(box));
    const double fit = std::min(bw / sw, bh / sh);
    const int w = std::max(1, static_cast<int>(lround(sw * fit)));
    const int h = std::max(1, static_cast<int>(lround(sh * fit)));
    const int x = box.left + (RectWidth(box) - w) / 2;
    const int y = box.top + (RectHeight(box) - h) / 2;
    return RECT{x, y, x + w, y + h};
}

std::wstring WindowTextOf(HWND hwnd) {
    const int len = GetWindowTextLengthW(hwnd);
    if (len <= 0) return {};
    std::wstring s(static_cast<size_t>(len) + 1, L'\0');
    const int n = GetWindowTextW(hwnd, s.data(), len + 1);
    s.resize(n > 0 ? static_cast<size_t>(n) : 0);
    return s;
}

// 取窗口的小图标（先问窗口自身，再问窗口类，最后取进程 exe 的图标）；返回的 HICON 归调用方销毁。
HICON WindowIcon(HWND hwnd) {
    DWORD_PTR res = 0;
    if (SendMessageTimeoutW(hwnd, WM_GETICON, ICON_SMALL, 0, SMTO_ABORTIFHUNG, 150, &res) && res) {
        if (HICON copy = CopyIcon(reinterpret_cast<HICON>(res))) return copy;
    }
    if (HICON cls = reinterpret_cast<HICON>(GetClassLongPtrW(hwnd, GCLP_HICONSM))) {
        if (HICON copy = CopyIcon(cls)) return copy;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid) {
        HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (proc) {
            wchar_t path[MAX_PATH * 2]{};
            DWORD len = MAX_PATH * 2;
            if (QueryFullProcessImageNameW(proc, 0, path, &len) && len) {
                SHFILEINFOW sfi{};
                if (SHGetFileInfoW(path, 0, &sfi, sizeof(sfi), SHGFI_ICON | SHGFI_SMALLICON) && sfi.hIcon) {
                    CloseHandle(proc);
                    return sfi.hIcon;
                }
            }
            CloseHandle(proc);
        }
    }
    return nullptr;
}

}  // namespace

DockPreviewWindow::DockPreviewWindow(HINSTANCE hinst) : hinst_(hinst) {}

DockPreviewWindow::~DockPreviewWindow() {
    ClearCards();
    if (fontTitle_) DeleteObject(fontTitle_);
    fontTitle_ = nullptr;
    if (peekHwnd_) {
        DestroyWindow(peekHwnd_);
        peekHwnd_ = nullptr;
    }
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (hinst_) {
        UnregisterClassW(kPeekClass, hinst_);
        UnregisterClassW(kClass, hinst_);
    }
}

bool DockPreviewWindow::EnsureWindow() {
    if (hwnd_) return true;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &DockPreviewWindow::WndProc;
    wc.hInstance = hinst_;
    wc.lpszClassName = kClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        log::Line(L"Preview: RegisterClassEx failed: %lu", GetLastError());
        return false;
    }
    hwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, kClass, L"Xianer Preview",
                            WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, hinst_, this);
    if (!hwnd_) {
        log::Line(L"Preview: CreateWindowEx failed: %lu", GetLastError());
        return false;
    }
    const int round = kDwmCornerRound;
    DwmSetWindowAttribute(hwnd_, kDwmCornerPreference, &round, sizeof(round));
    return true;
}

bool DockPreviewWindow::EnsurePeekWindow() {
    if (peekHwnd_) return true;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &DockPreviewWindow::PeekWndProc;
    wc.hInstance = hinst_;
    wc.lpszClassName = kPeekClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        log::Line(L"Preview: peek RegisterClassEx failed: %lu", GetLastError());
        return false;
    }
    // 普通弹出窗（非 layered / 非 NOREDIRECTIONBITMAP），否则 DWM 缩略图无法绘制到窗口上
    peekHwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, kPeekClass, L"Xianer Peek",
                                WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, hinst_, this);
    if (!peekHwnd_) {
        log::Line(L"Preview: peek CreateWindowEx failed: %lu", GetLastError());
        return false;
    }
    return true;
}

bool DockPreviewWindow::EnsureFonts(float scale) {
    if (fontTitle_ && fontScale_ == scale) return true;
    if (fontTitle_) DeleteObject(fontTitle_);
    fontTitle_ = nullptr;
    auto make = [scale](float logicalPx, int weight) -> HFONT {
        return CreateFontW(-static_cast<int>(lround(logicalPx * scale)), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                           DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                           DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    };
    fontTitle_ = make(12.0f, FW_NORMAL);
    fontScale_ = scale;
    return fontTitle_ != nullptr;
}

void DockPreviewWindow::ClearCards() {
    StopPeek();
    for (Card& c : cards_) {
        if (c.thumbHandle) {
            DwmUnregisterThumbnail(c.thumbHandle);
            c.thumbHandle = nullptr;
        }
        if (c.icon) {
            DestroyIcon(c.icon);
            c.icon = nullptr;
        }
    }
    cards_.clear();
    hovered_ = -1;
}

void DockPreviewWindow::StartPeek(HWND target) {
    if (!target || !IsWindow(target)) return;
    if (peekVisible_ && peekTarget_ == target) return;
    StopPeek();
    if (!EnsurePeekWindow()) return;
    const MonitorInfo mon = MonitorForRect(panel_);
    const RECT& b = mon.bounds;
    const RECT wr = WindowBoundsRect(target);
    const int mw = RectWidth(b);
    const int mh = RectHeight(b);
    if (mw <= 0 || mh <= 0) return;
    // 原位原尺寸预览：窗口本来多大就显示多大、在它本来的屏幕位置（不缩放、不居中）
    RECT dest{wr.left - b.left, wr.top - b.top, wr.right - b.left, wr.bottom - b.top};
    // 裁剪到覆盖窗内（窗口部分超出当前显示器时）
    dest.left = std::max<LONG>(0, dest.left);
    dest.top = std::max<LONG>(0, dest.top);
    dest.right = std::min<LONG>(mw, dest.right);
    dest.bottom = std::min<LONG>(mh, dest.bottom);
    if (dest.right - dest.left < 1 || dest.bottom - dest.top < 1) {
        // 窗口完全在另一块显示器上：退化回等比放入当前覆盖窗，至少能预览到
        dest = FitAspect(wr, RECT{0, 0, mw, mh});
    }
    const int dw = static_cast<int>(dest.right - dest.left);
    const int dh = static_cast<int>(dest.bottom - dest.top);
    HTHUMBNAIL th = nullptr;
    if (FAILED(DwmRegisterThumbnail(peekHwnd_, target, &th)) || !th) {
        log::Line(L"Preview: peek register failed for %p", static_cast<void*>(target));
        return;
    }
    // 覆盖窗只占窗口本身的矩形（不再铺满显示器），缩略图铺满窗口客户区：
    // 预览周围没有任何背景遮罩，就是窗口原地原尺寸的实时画面
    const RECT fill{0, 0, dw, dh};
    DWM_THUMBNAIL_PROPERTIES props{};
    props.dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_VISIBLE | DWM_TNP_OPACITY | DWM_TNP_SOURCECLIENTAREAONLY;
    props.rcDestination = fill;
    props.opacity = 255;
    props.fVisible = TRUE;
    props.fSourceClientAreaOnly = FALSE;
    if (FAILED(DwmUpdateThumbnailProperties(th, &props))) {
        DwmUnregisterThumbnail(th);
        return;
    }
    // 覆盖窗可能覆盖整屏（窗口最大化时）会被 explorer 当成「全屏应用」并广播 ABN_FULLSCREENAPP
    // （会让 Dock 自我隐藏），所以先通知 Dock 忽略该通知；再以「插入到预览面板之后」的方式显示
    // （紧贴面板下方），避免覆盖窗瞬间盖住面板导致误触 WM_MOUSELEAVE
    if (peek_) peek_(true);
    SetWindowPos(peekHwnd_, hwnd_, b.left + dest.left, b.top + dest.top, dw, dh, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    peekThumb_ = th;
    peekTarget_ = target;
    peekVisible_ = true;
    // 预览卡片面板必须盖在预览之上，鼠标才能继续在卡片间移动/点击
    SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    log::Line(L"Preview: peek hwnd %p -> %dx%d at %ld,%ld", static_cast<void*>(target), dw, dh,
              b.left + dest.left, b.top + dest.top);
}

void DockPreviewWindow::StopPeek() {
    if (!peekVisible_ && !peekThumb_) return;
    if (peekThumb_) {
        DwmUnregisterThumbnail(peekThumb_);
        peekThumb_ = nullptr;
    }
    if (peekHwnd_ && peekVisible_) {
        ShowWindow(peekHwnd_, SW_HIDE);
        log::Line(L"Preview: peek hidden");
    }
    const bool was = peekVisible_;
    peekVisible_ = false;
    peekTarget_ = nullptr;
    if (was && peek_) peek_(false);
}

void DockPreviewWindow::ShowFor(const std::wstring& appName, const std::vector<HWND>& wins, const RECT& anchor) {
    if (wins.empty() || !EnsureWindow()) return;
    ClearCards();
    appName_ = appName;
    anchor_ = anchor;

    const MonitorInfo mon = MonitorForRect(anchor);
    scale_ = UiScaleForDpi(mon.dpiX ? mon.dpiX : 96);
    if (!EnsureFonts(scale_)) return;

    const int n = static_cast<int>(wins.size());
    const int cols = std::min(n, kMaxCols);
    const int rows = (n + cols - 1) / cols;
    const int w = Px(kPad * 2.0f + cols * kCardW + (cols - 1) * kGap);
    const int h = Px(kPad * 2.0f + rows * kCardH + (rows - 1) * kGap);

    cards_.reserve(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        Card c;
        c.hwnd = wins[static_cast<size_t>(i)];
        c.title = WindowTextOf(c.hwnd);
        if (c.title.empty()) c.title = appName;
        c.icon = WindowIcon(c.hwnd);
        const int col = i % kMaxCols;
        const int row = i / kMaxCols;
        const int cx = Px(kPad + static_cast<float>(col) * (kCardW + kGap));
        const int cy = Px(kPad + static_cast<float>(row) * (kCardH + kGap));
        c.cell = RECT{cx, cy, cx + Px(kCardW), cy + Px(kCardH)};
        c.thumb = RECT{cx + Px(kThumbPad), cy + Px(kThumbPad), cx + Px(kThumbPad + kThumbW),
                       cy + Px(kThumbPad + kThumbH)};
        // 缩略图按窗口真实宽高比等比放进槽位（不再硬拉伸成 16:9 槽位造成变形）
        c.thumbDest = FitAspect(WindowBoundsRect(c.hwnd), c.thumb);
        cards_.push_back(std::move(c));
    }

    // 位置：居中对齐在图标上方，整个面板夹在所在显示器内
    const RECT& bounds = mon.bounds;
    const int margin = Px(8.0f);
    int x = (anchor.left + anchor.right) / 2 - w / 2;
    int y = anchor.top - Px(10.0f) - h;
    if (x < bounds.left + margin) x = bounds.left + margin;
    if (x + w > bounds.right - margin) x = bounds.right - margin - w;
    if (y < bounds.top + margin) y = bounds.top + margin;

    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    panel_ = RECT{x, y, x + w, y + h};

    // 注册 DWM 实时缩略图（目标矩形是客户区坐标）
    for (Card& c : cards_) {
        if (!IsWindow(c.hwnd)) continue;
        HTHUMBNAIL th = nullptr;
        if (FAILED(DwmRegisterThumbnail(hwnd_, c.hwnd, &th)) || !th) continue;
        DWM_THUMBNAIL_PROPERTIES props{};
        props.dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_VISIBLE | DWM_TNP_OPACITY | DWM_TNP_SOURCECLIENTAREAONLY;
        props.rcDestination = c.thumbDest;
        props.opacity = 255;
        props.fVisible = TRUE;
        props.fSourceClientAreaOnly = FALSE;
        if (FAILED(DwmUpdateThumbnailProperties(th, &props))) {
            DwmUnregisterThumbnail(th);
            continue;
        }
        c.thumbHandle = th;
        c.thumbOk = true;
    }

    visible_ = true;
    hovered_ = -1;
    tracking_ = false;
    SetTimer(hwnd_, kPollTimer, kPollMs, nullptr);
    InvalidateRect(hwnd_, nullptr, FALSE);
    UpdateWindow(hwnd_);
    log::Line(L"Preview: show '%ls' %d window(s) at %d,%d %dx%d", appName_.c_str(), n, x, y, w, h);
}

void DockPreviewWindow::Hide() {
    const bool was = visible_;
    if (hwnd_) {
        KillTimer(hwnd_, kPollTimer);
        ClearCards();
        if (was) ShowWindow(hwnd_, SW_HIDE);
    }
    visible_ = false;
    tracking_ = false;
    if (was) {
        log::Line(L"Preview: hidden");
        if (hidden_) hidden_();
    }
}

void DockPreviewWindow::UpdateHoverAtCursor(bool cursorInsidePanel) {
    int idx = -1;
    if (cursorInsidePanel) {
        POINT pt{};
        if (GetCursorPos(&pt)) {
            const int cx = pt.x - panel_.left;
            const int cy = pt.y - panel_.top;
            idx = HitCard(cx, cy);
        }
    }
    if (idx == hovered_) return;
    hovered_ = idx;
    if (idx >= 0 && idx < static_cast<int>(cards_.size())) {
        StartPeek(cards_[static_cast<size_t>(idx)].hwnd);
    } else {
        StopPeek();
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void DockPreviewWindow::PollCursor() {
    if (!visible_ || !hwnd_) return;
    POINT pt{};
    if (!GetCursorPos(&pt)) return;
    RECT keep = anchor_;
    const int pad = Px(18.0f);
    keep.left -= pad;
    keep.right += pad;
    keep.top -= pad;
    keep.bottom += pad;
    const bool inPanel = PtInRect(&panel_, pt) != 0;
    if (!inPanel && !PtInRect(&keep, pt)) {
        Hide();
        return;
    }
    // 悬停卡片判定用光标位置（不依赖 WM_MOUSEMOVE / WM_MOUSELEAVE）：预览覆盖窗出现/消失
    // 可能带来虚假的鼠标离开消息，位置轮询不受影响
    UpdateHoverAtCursor(inPanel);
}

int DockPreviewWindow::HitCard(int x, int y) const {
    for (size_t i = 0; i < cards_.size(); ++i) {
        const RECT& r = cards_[i].cell;
        if (x >= r.left && x < r.right && y >= r.top && y < r.bottom) return static_cast<int>(i);
    }
    return -1;
}

void DockPreviewWindow::Paint(HDC hdc, const RECT& rc) {
    const int w = rc.right;
    const int h = rc.bottom;
    if (w <= 0 || h <= 0) return;
    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
    if (!mem || !bmp) {
        if (mem) DeleteDC(mem);
        if (bmp) DeleteObject(bmp);
        return;
    }
    HGDIOBJ oldBmp = SelectObject(mem, bmp);

    HBRUSH bg = CreateSolidBrush(RGB(22, 24, 31));
    FillRect(mem, &rc, bg);
    DeleteObject(bg);
    // 不加外层描边：圆角由 DWM 提供，面板边缘保持干净

    SetBkMode(mem, TRANSPARENT);

    for (size_t i = 0; i < cards_.size(); ++i) {
        const Card& c = cards_[i];
        const bool hot = static_cast<int>(i) == hovered_;
        // 不再给卡片画外框/悬停底色（“预览框外层去掉”）：只有缩略图与底部标题行；
        // 悬停缩略图时的反馈改为全屏预览（见 StartPeek）
        // 槽位底色：缩略图等比适配后两侧/上下的留边（以及无缩略图时的占位）
        {
            HBRUSH pb = CreateSolidBrush(RGB(16, 18, 24));
            RECT tr = c.thumb;
            FillRect(mem, &tr, pb);
            DeleteObject(pb);
        }
        // 缩略图边框画在目标矩形外侧 1px，不会被 DWM 缩略图盖住
        HBRUSH tb = CreateSolidBrush(hot ? RGB(120, 150, 230) : RGB(60, 64, 78));
        RECT fr{c.thumb.left - 1, c.thumb.top - 1, c.thumb.right + 1, c.thumb.bottom + 1};
        FrameRect(mem, &fr, tb);
        DeleteObject(tb);

        // 底部一行：应用图标 + 窗口标题（不再显示顶部标题栏）
        const int sz = Px(kIconSize);
        const int rowTop = c.thumb.bottom + Px(4.0f);
        const int rowBottom = c.cell.bottom - Px(4.0f);
        int textLeft = c.cell.left + Px(kThumbPad);
        if (c.icon) {
            const int ix = c.cell.left + Px(kThumbPad);
            const int iy = (rowTop + rowBottom - sz) / 2;
            // 图标画在与行底色一致的临时位图上再拷贝，避免 alpha 图标的黑边
            HDC tmp = CreateCompatibleDC(mem);
            HBITMAP iconBmp = tmp ? CreateCompatibleBitmap(mem, sz, sz) : nullptr;
            if (tmp && iconBmp) {
                HGDIOBJ ob = SelectObject(tmp, iconBmp);
                HBRUSH bb = CreateSolidBrush(hot ? RGB(44, 48, 61) : RGB(22, 24, 31));
                RECT z{0, 0, sz, sz};
                FillRect(tmp, &z, bb);
                DeleteObject(bb);
                DrawIconEx(tmp, 0, 0, c.icon, sz, sz, 0, nullptr, DI_NORMAL);
                BitBlt(mem, ix, iy, sz, sz, tmp, 0, 0, SRCCOPY);
                SelectObject(tmp, ob);
            }
            if (iconBmp) DeleteObject(iconBmp);
            if (tmp) DeleteDC(tmp);
            textLeft = ix + sz + Px(6.0f);
        }
        if (fontTitle_) SelectObject(mem, fontTitle_);
        SetTextColor(mem, RGB(226, 229, 238));
        RECT tr{textLeft, rowTop, c.cell.right - Px(kThumbPad), rowBottom};
        DrawTextW(mem, c.title.c_str(), -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    }

    BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

LRESULT CALLBACK DockPreviewWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    DockPreviewWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<DockPreviewWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<DockPreviewWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->Dispatch(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT DockPreviewWindow::Dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rc{};
            GetClientRect(hwnd, &rc);
            if (rc.right > 0 && rc.bottom > 0) Paint(dc, rc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_TIMER:
            if (wp == kPollTimer) {
                PollCursor();
                return 0;
            }
            break;
        case WM_MOUSEMOVE: {
            if (!tracking_) {
                TRACKMOUSEEVENT tme{};
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                TrackMouseEvent(&tme);
                tracking_ = true;
            }
            POINT pt{};
            if (GetCursorPos(&pt)) UpdateHoverAtCursor(PtInRect(&panel_, pt) != 0);
            return 0;
        }
        case WM_MOUSELEAVE:
            tracking_ = false;
            {
                POINT pt{};
                UpdateHoverAtCursor(GetCursorPos(&pt) && PtInRect(&panel_, pt));
            }
            return 0;
        case WM_LBUTTONUP: {
            const int idx = HitCard(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            if (idx >= 0 && idx < static_cast<int>(cards_.size())) {
                const HWND target = cards_[static_cast<size_t>(idx)].hwnd;
                Hide();
                if (activate_) activate_(target);
            }
            return 0;
        }
        case WM_RBUTTONUP:
            Hide();
            return 0;
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_DPICHANGED:
        case WM_DISPLAYCHANGE:
            Hide();
            return 0;
        case WM_ERASEBKGND:
            return 1;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// 全屏预览覆盖窗：鼠标穿透（不挡下层窗口），点在上面等同点到外面 → 收起预览
LRESULT CALLBACK DockPreviewWindow::PeekWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_NCCREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            break;
        }
        case WM_NCHITTEST:
            return HTTRANSPARENT;
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            if (dc) {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                HBRUSH bg = CreateSolidBrush(kColPeekBg);
                FillRect(dc, &rc, bg);
                DeleteObject(bg);
                EndPaint(hwnd, &ps);
            }
            return 0;
        }
        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN: {
            auto* self = reinterpret_cast<DockPreviewWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            if (self) self->Hide();
            return 0;
        }
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace xs
