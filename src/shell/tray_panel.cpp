#include "shell/tray_panel.h"

#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cwchar>

#include "platform/log.h"
#include "platform/monitor.h"

namespace xs {
namespace {

constexpr wchar_t kClass[] = L"XianerShell.TrayPanel";

// 逻辑像素（96 DPI）布局
constexpr float kWidth = 244.0f;
constexpr float kPadY = 10.0f;
constexpr float kRowH = 44.0f;
constexpr float kRowGap = 2.0f;
constexpr float kRowInsetX = 8.0f;
constexpr float kIconBox = 22.0f;
constexpr float kIconLeft = 22.0f;
constexpr float kTextLeft = 56.0f;
constexpr float kTextRightPad = 16.0f;

constexpr UINT_PTR kPollTimer = 1;
constexpr UINT kPollMs = 80;
// Win11 圆角窗口属性（部分 SDK 头里缺这个枚举，直接用数值）
constexpr DWORD kDwmCornerPreference = 33;  // DWMWA_WINDOW_CORNER_PREFERENCE
constexpr int kDwmCornerRound = 2;          // DWMWCP_ROUND

bool HasFontFamily(const wchar_t* face) {
    HDC dc = GetDC(nullptr);
    if (!dc) return false;
    LOGFONTW lf{};
    lf.lfCharSet = DEFAULT_CHARSET;
    wcsncpy_s(lf.lfFaceName, face, _TRUNCATE);
    bool found = false;
    EnumFontFamiliesExW(
        dc, &lf,
        [](const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM lp) -> int {
            *reinterpret_cast<bool*>(lp) = true;
            return 0;
        },
        reinterpret_cast<LPARAM>(&found), 0);
    ReleaseDC(nullptr, dc);
    return found;
}

bool SameTrayPanelItems(const std::vector<TrayPanelItem>& a, const std::vector<TrayPanelItem>& b) {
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

TrayPanelWindow::TrayPanelWindow(HINSTANCE hinst) : hinst_(hinst) {}

TrayPanelWindow::~TrayPanelWindow() {
    if (hwnd_) {
        KillTimer(hwnd_, kPollTimer);
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    for (auto& kv : icons_) {
        if (kv.second) DestroyIcon(kv.second);
    }
    icons_.clear();
    if (fontRow_) DeleteObject(fontRow_);
    if (fontGlyph_) DeleteObject(fontGlyph_);
    fontRow_ = nullptr;
    fontGlyph_ = nullptr;
    if (hinst_) UnregisterClassW(kClass, hinst_);
}

bool TrayPanelWindow::EnsureWindow() {
    if (hwnd_) return true;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &TrayPanelWindow::WndProc;
    wc.hInstance = hinst_;
    wc.lpszClassName = kClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        log::Line(L"TrayPanel: RegisterClassEx failed: %lu", GetLastError());
        return false;
    }
    hwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kClass, L"Xianer Tray",
                            WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, hinst_, this);
    if (!hwnd_) {
        log::Line(L"TrayPanel: CreateWindowEx failed: %lu", GetLastError());
        return false;
    }
    const int round = kDwmCornerRound;
    DwmSetWindowAttribute(hwnd_, kDwmCornerPreference, &round, sizeof(round));
    return true;
}

bool TrayPanelWindow::EnsureFonts(float scale) {
    if (fontRow_ && fontGlyph_ && fontScale_ == scale) return true;
    if (fontRow_) DeleteObject(fontRow_);
    if (fontGlyph_) DeleteObject(fontGlyph_);
    fontRow_ = CreateFontW(-static_cast<int>(lround(13.0f * scale)), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                           DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                           DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    const wchar_t* glyphFace = L"Segoe Fluent Icons";
    if (!HasFontFamily(glyphFace)) {
        glyphFace = HasFontFamily(L"Segoe MDL2 Assets") ? L"Segoe MDL2 Assets" : L"Segoe UI Symbol";
    }
    fontGlyph_ = CreateFontW(-static_cast<int>(lround(18.0f * scale)), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                             DEFAULT_PITCH | FF_DONTCARE, glyphFace);
    fontScale_ = scale;
    return fontRow_ != nullptr && fontGlyph_ != nullptr;
}

void TrayPanelWindow::SetItems(std::vector<TrayPanelItem> items) {
    if (SameTrayPanelItems(items_, items)) return;
    items_ = std::move(items);
    if (!visible_) return;
    if (items_.empty()) {
        Hide();
        return;
    }
    ApplyLayout();
    InvalidateRect(hwnd_, nullptr, FALSE);
    UpdateWindow(hwnd_);
}

void TrayPanelWindow::ApplyLayout() {
    if (!hwnd_) return;
    const int n = static_cast<int>(items_.size());
    const int w = Px(kWidth);
    const int h = Px(kPadY * 2.0f + static_cast<float>(n) * kRowH + static_cast<float>(n > 0 ? n - 1 : 0) * kRowGap);
    rows_.clear();
    rows_.reserve(items_.size());
    for (int i = 0; i < n; ++i) {
        const int top = Px(kPadY + static_cast<float>(i) * (kRowH + kRowGap));
        rows_.push_back(RECT{Px(kRowInsetX), top, w - Px(kRowInsetX), top + Px(kRowH)});
    }

    const MonitorInfo mon = MonitorForRect(anchor_);
    const RECT& bounds = mon.bounds;
    const int margin = Px(8.0f);
    int x = (anchor_.left + anchor_.right) / 2 - w / 2;
    int y = anchor_.top - Px(10.0f) - h;
    if (x < bounds.left + margin) x = bounds.left + margin;
    if (x + w > bounds.right - margin) x = bounds.right - margin - w;
    if (y < bounds.top + margin) y = bounds.top + margin;
    panel_ = RECT{x, y, x + w, y + h};
    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE);
}

void TrayPanelWindow::ShowAnchored(const RECT& anchor) {
    if (!EnsureWindow()) return;
    if (items_.empty()) {
        Hide();
        return;
    }
    anchor_ = anchor;
    const MonitorInfo mon = MonitorForRect(anchor);
    scale_ = UiScaleForDpi(mon.dpiX ? mon.dpiX : 96);
    if (!EnsureFonts(scale_)) return;
    ApplyLayout();
    openedFg_ = GetForegroundWindow();
    if (openedFg_ == hwnd_) openedFg_ = nullptr;
    escWasDown_ = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
    hovered_ = -1;
    tracking_ = false;
    ShowWindow(hwnd_, SW_SHOW);
    SetWindowPos(hwnd_, HWND_TOPMOST, panel_.left, panel_.top, RectWidth(panel_), RectHeight(panel_),
                 SWP_SHOWWINDOW);
    // 激活自己（面板刚响应 Dock 上的点击，本进程有最近输入事件，SetForegroundWindow 会成功）：
    // 这样点击面板外任何地方都会先让我们收到 WM_ACTIVATE(WA_INACTIVE) 而收起，点击本身照常
    // 传给目标窗口；Esc 也直接以 WM_KEYDOWN 送到面板。
    SetForegroundWindow(hwnd_);
    SetFocus(hwnd_);
    visible_ = true;
    activated_ = (GetForegroundWindow() == hwnd_);
    if (!activated_) log::Line(L"TrayPanel: SetForegroundWindow failed, fallback to polling");
    SetTimer(hwnd_, kPollTimer, kPollMs, nullptr);
    InvalidateRect(hwnd_, nullptr, FALSE);
    UpdateWindow(hwnd_);
    log::Line(L"TrayPanel: show %zu item(s) at %ld,%ld %dx%d", items_.size(), panel_.left, panel_.top,
              RectWidth(panel_), RectHeight(panel_));
}

void TrayPanelWindow::Hide() {
    const bool was = visible_;
    visible_ = false;
    if (hwnd_) {
        KillTimer(hwnd_, kPollTimer);
        if (was) ShowWindow(hwnd_, SW_HIDE);
    }
    hovered_ = -1;
    tracking_ = false;
    if (was) {
        // 把焦点还给打开前的窗口（如果它还活着且没被别的窗口抢占）
        if (activated_ && openedFg_ && IsWindow(openedFg_) && GetForegroundWindow() == hwnd_) {
            SetForegroundWindow(openedFg_);
        }
        activated_ = false;
        openedFg_ = nullptr;
        log::Line(L"TrayPanel: hidden");
        if (hidden_) hidden_();
    }
}

void TrayPanelWindow::Toggle(const RECT& anchor) {
    if (visible_) {
        Hide();
    } else {
        ShowAnchored(anchor);
    }
}

int TrayPanelWindow::HitRow(int x, int y) const {
    for (size_t i = 0; i < rows_.size(); ++i) {
        const RECT& r = rows_[i];
        if (x >= r.left && x < r.right && y >= r.top && y < r.bottom) return static_cast<int>(i);
    }
    return -1;
}

void TrayPanelWindow::PollState() {
    if (!visible_ || !hwnd_) return;
    POINT pt{};
    if (!GetCursorPos(&pt)) return;
    const bool inside = PtInRect(&panel_, pt) != FALSE;

    const bool escDown = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
    if (escDown && !escWasDown_) {
        Hide();
        return;
    }
    escWasDown_ = escDown;
    const HWND fg = GetForegroundWindow();
    if (activated_) {
        // 已激活：前台不是自己就说明焦点被别的窗口拿走（点击外部 / 其它浮层弹出…）
        if (fg != hwnd_) {
            Hide();
            return;
        }
    } else {
        // 兜底：没能抢到前台时，靠「前台变化 / 面板外按下鼠标」判断
        if (!inside &&
            ((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON)) & 0x8000) != 0) {
            Hide();
            return;
        }
        if (fg && fg != openedFg_ && fg != hwnd_) {
            Hide();
            return;
        }
    }
    // 轮询兜底刷新悬停行（防止快速移动时漏消息）
    const int idx = inside ? HitRow(pt.x - panel_.left, pt.y - panel_.top) : -1;
    if (idx != hovered_) {
        hovered_ = idx;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

HICON TrayPanelWindow::IconFor(const std::wstring& source) {
    if (source.empty()) return nullptr;
    auto f = icons_.find(source);
    if (f != icons_.end()) return f->second;
    SHFILEINFOW sfi{};
    HICON icon = nullptr;
    if (SHGetFileInfoW(source.c_str(), 0, &sfi, sizeof(sfi), SHGFI_ICON | SHGFI_LARGEICON) && sfi.hIcon) {
        icon = sfi.hIcon;
    }
    icons_[source] = icon;
    return icon;
}

void TrayPanelWindow::Paint(HDC hdc, const RECT& rc) {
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
    HBRUSH border = CreateSolidBrush(RGB(62, 66, 80));
    FrameRect(mem, &rc, border);
    DeleteObject(border);

    SetBkMode(mem, TRANSPARENT);
    for (size_t i = 0; i < items_.size() && i < rows_.size(); ++i) {
        const TrayPanelItem& it = items_[i];
        const RECT& row = rows_[i];
        const bool hot = static_cast<int>(i) == hovered_;
        if (hot) {
            HBRUSH hb = CreateSolidBrush(RGB(44, 48, 61));
            HPEN pen = CreatePen(PS_SOLID, 1, RGB(110, 140, 225));
            HGDIOBJ ob = SelectObject(mem, hb);
            HGDIOBJ op = SelectObject(mem, pen);
            RoundRect(mem, row.left, row.top, row.right, row.bottom, Px(8.0f), Px(8.0f));
            SelectObject(mem, op);
            SelectObject(mem, ob);
            DeleteObject(hb);
            DeleteObject(pen);
        }

        // 图标区：托盘字形（Segoe Fluent Icons）> 应用图标 > 名字首字
        const int box = Px(kIconBox);
        const int ix = row.left + Px(kIconLeft - kRowInsetX);
        const int iy = row.top + (RectHeight(row) - box) / 2;
        const RECT boxRect{ix, iy, ix + box, iy + box};
        bool drewIcon = false;
        if (it.glyph.empty()) {
            if (HICON hi = IconFor(it.iconSource)) {
                HDC tmp = CreateCompatibleDC(mem);
                HBITMAP tb = CreateCompatibleBitmap(mem, box, box);
                if (tmp && tb) {
                    HGDIOBJ old = SelectObject(tmp, tb);
                    HBRUSH black = CreateSolidBrush(RGB(22, 24, 31));
                    RECT z{0, 0, box, box};
                    FillRect(tmp, &z, black);
                    DeleteObject(black);
                    DrawIconEx(tmp, 0, 0, hi, box, box, 0, nullptr, DI_NORMAL);
                    BitBlt(mem, ix, iy, box, box, tmp, 0, 0, SRCCOPY);
                    SelectObject(tmp, old);
                }
                if (tb) DeleteObject(tb);
                if (tmp) DeleteDC(tmp);
                drewIcon = true;
            }
        }
        if (!drewIcon) {
            const bool isGlyph = !it.glyph.empty();
            std::wstring text = isGlyph ? it.glyph : (it.name.empty() ? L"?" : it.name.substr(0, 1));
            HFONT f = isGlyph ? fontGlyph_ : fontRow_;
            if (f) SelectObject(mem, f);
            SetTextColor(mem, isGlyph ? RGB(238, 240, 246) : RGB(210, 214, 224));
            DrawTextW(mem, text.c_str(), -1, const_cast<RECT*>(&boxRect),
                      DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
        }

        if (fontRow_) SelectObject(mem, fontRow_);
        SetTextColor(mem, RGB(232, 235, 243));
        RECT tr{row.left + Px(kTextLeft - kRowInsetX), row.top, row.right - Px(kTextRightPad), row.bottom};
        DrawTextW(mem, it.name.c_str(), -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    }

    BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

LRESULT CALLBACK TrayPanelWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    TrayPanelWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<TrayPanelWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<TrayPanelWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->Dispatch(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT TrayPanelWindow::Dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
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
                PollState();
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
            const int idx = HitRow(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            if (idx != hovered_) {
                hovered_ = idx;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            tracking_ = false;
            if (hovered_ != -1) {
                hovered_ = -1;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_LBUTTONUP: {
            const int idx = HitRow(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            if (idx >= 0 && idx < static_cast<int>(items_.size())) {
                const std::wstring id = items_[static_cast<size_t>(idx)].id;
                const std::wstring name = items_[static_cast<size_t>(idx)].name;
                log::Line(L"TrayPanel: activate '%ls' (%ls)", name.c_str(), id.c_str());
                if (activate_) activate_(id);
            }
            return 0;
        }
        case WM_RBUTTONUP: {
            const int idx = HitRow(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            if (idx >= 0 && idx < static_cast<int>(items_.size())) {
                const std::wstring id = items_[static_cast<size_t>(idx)].id;
                const std::wstring name = items_[static_cast<size_t>(idx)].name;
                log::Line(L"TrayPanel: context menu '%ls' (%ls)", name.c_str(), id.c_str());
                Hide();
                if (contextMenu_) contextMenu_(id);
            }
            return 0;
        }
        case WM_ACTIVATE:
            // 点到面板外（或焦点被其它窗口拿走）→ 立刻收起；此刻焦点已自然转给目标窗口
            if (LOWORD(wp) == WA_INACTIVE && visible_) Hide();
            return 0;
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) {
                Hide();
                return 0;
            }
            break;
        case WM_LBUTTONDOWN:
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

}  // namespace xs
