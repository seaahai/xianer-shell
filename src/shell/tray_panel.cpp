#include "shell/tray_panel.h"

#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cstring>
#include <cwchar>

#include "platform/log.h"
#include "platform/monitor.h"

namespace xs {
namespace {

constexpr wchar_t kClass[] = L"XianerShell.TrayPanel";

// 逻辑像素（96 DPI）布局
constexpr float kWidth = 320.0f;
constexpr float kPadX = 12.0f;
constexpr float kPadY = 12.0f;
constexpr float kTileH = 56.0f;
constexpr float kTileGap = 8.0f;
constexpr float kSliderH = 56.0f;
constexpr float kSectionGap = 8.0f;
constexpr float kSectionTitleH = 22.0f;
constexpr float kGridCell = 40.0f;
constexpr float kGridGap = 8.0f;
constexpr float kTrayDividerGap = 16.0f;  // 托盘按钮一排与隐藏图标网格之间的分隔间距（含 1px 细线）
constexpr int kGridCols = 6;
constexpr float kRowH = 44.0f;
constexpr float kRowGap = 2.0f;
constexpr float kIconBox = 22.0f;

constexpr UINT_PTR kPollTimer = 1;
constexpr UINT kPollMs = 80;
// 面板整体半透明（LWA_ALPHA）：背景与内容一起透出底下一点桌面，不再是实心深色块
constexpr BYTE kPanelAlpha = 220;
// Win11 圆角窗口属性（部分 SDK 头里缺这个枚举，直接用数值）
constexpr DWORD kDwmCornerPreference = 33;  // DWMWA_WINDOW_CORNER_PREFERENCE
constexpr int kDwmCornerRound = 2;          // DWMWCP_ROUND

// 控件编号（与 App 的 QuickControls 调用对应）
constexpr int kCtlWifi = 0;
constexpr int kCtlBt = 1;
constexpr int kCtlMute = 2;
constexpr int kCtlVolume = 0;
constexpr int kCtlBrightness = 1;

// 调色板
const COLORREF kColBg = RGB(22, 24, 31);
const COLORREF kColBorder = RGB(62, 66, 80);
const COLORREF kColTileOff = RGB(44, 47, 58);
const COLORREF kColTileOffHot = RGB(54, 58, 72);
const COLORREF kColTileOn = RGB(48, 92, 196);
const COLORREF kColTileOnHot = RGB(60, 106, 214);
const COLORREF kColTileDisabled = RGB(34, 36, 44);
const COLORREF kColCard = RGB(34, 37, 47);
const COLORREF kColCardHot = RGB(42, 46, 58);
const COLORREF kColText = RGB(232, 235, 243);
const COLORREF kColTextDim = RGB(150, 158, 176);
const COLORREF kColTextDisabled = RGB(110, 116, 130);
const COLORREF kColTrack = RGB(72, 76, 90);
const COLORREF kColFill = RGB(236, 239, 247);
const COLORREF kColHotBg = RGB(44, 48, 61);
const COLORREF kColHotBorder = RGB(110, 140, 225);
const COLORREF kColWarn = RGB(255, 122, 122);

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

bool SameQuickLayout(const QuickState& a, const QuickState& b) {
    return a.audioOk == b.audioOk && a.brightnessOk == b.brightnessOk && a.wifiSupported == b.wifiSupported &&
           a.btSupported == b.btSupported;
}

void FillRound(HDC dc, const RECT& r, int radius, COLORREF color) {
    HBRUSH br = CreateSolidBrush(color);
    if (!br) return;
    HGDIOBJ ob = SelectObject(dc, br);
    HGDIOBJ op = SelectObject(dc, GetStockObject(NULL_PEN));
    RoundRect(dc, r.left, r.top, r.right, r.bottom, radius * 2, radius * 2);
    SelectObject(dc, op);
    SelectObject(dc, ob);
    DeleteObject(br);
}

void StrokeRound(HDC dc, const RECT& r, int radius, COLORREF color, int width) {
    HPEN pen = CreatePen(PS_SOLID, width, color);
    if (!pen) return;
    HGDIOBJ op = SelectObject(dc, pen);
    HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    RoundRect(dc, r.left, r.top, r.right, r.bottom, radius * 2, radius * 2);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(pen);
}

HFONT MakeFont(int heightPx, int weight, const wchar_t* face) {
    return CreateFontW(-heightPx, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, face);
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
    for (HBITMAP b : hiddenBmps_) {
        if (b) DeleteObject(b);
    }
    hiddenBmps_.clear();
    if (fontRow_) DeleteObject(fontRow_);
    if (fontSmall_) DeleteObject(fontSmall_);
    if (fontTitle_) DeleteObject(fontTitle_);
    if (fontGlyph_) DeleteObject(fontGlyph_);
    if (fontCell_) DeleteObject(fontCell_);
    fontRow_ = fontSmall_ = fontTitle_ = fontGlyph_ = fontCell_ = nullptr;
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
    // WS_EX_LAYERED + LWA_ALPHA：半透明背景（不用 UpdateLayeredWindow，DWM 圆角仍生效）
    hwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED, kClass, L"Xianer Control Center",
                            WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, hinst_, this);
    if (!hwnd_) {
        log::Line(L"TrayPanel: CreateWindowEx failed: %lu", GetLastError());
        return false;
    }
    SetLayeredWindowAttributes(hwnd_, 0, kPanelAlpha, LWA_ALPHA);
    const int round = kDwmCornerRound;
    DwmSetWindowAttribute(hwnd_, kDwmCornerPreference, &round, sizeof(round));
    return true;
}

bool TrayPanelWindow::EnsureFonts(float scale) {
    if (fontRow_ && fontSmall_ && fontTitle_ && fontGlyph_ && fontCell_ && fontScale_ == scale) return true;
    if (fontRow_) DeleteObject(fontRow_);
    if (fontSmall_) DeleteObject(fontSmall_);
    if (fontTitle_) DeleteObject(fontTitle_);
    if (fontGlyph_) DeleteObject(fontGlyph_);
    if (fontCell_) DeleteObject(fontCell_);
    fontRow_ = MakeFont(static_cast<int>(lround(13.0f * scale)), FW_NORMAL, L"Microsoft YaHei UI");
    fontSmall_ = MakeFont(static_cast<int>(lround(11.5f * scale)), FW_NORMAL, L"Microsoft YaHei UI");
    fontTitle_ = MakeFont(static_cast<int>(lround(13.5f * scale)), FW_SEMIBOLD, L"Microsoft YaHei UI");
    const wchar_t* glyphFace = L"Segoe Fluent Icons";
    if (!HasFontFamily(glyphFace)) {
        glyphFace = HasFontFamily(L"Segoe MDL2 Assets") ? L"Segoe MDL2 Assets" : L"Segoe Fluent Icons";
        if (!HasFontFamily(glyphFace)) glyphFace = L"Segoe UI Symbol";
    }
    fontGlyph_ = MakeFont(static_cast<int>(lround(18.0f * scale)), FW_NORMAL, glyphFace);
    fontCell_ = MakeFont(static_cast<int>(lround(21.0f * scale)), FW_NORMAL, glyphFace);
    fontScale_ = scale;
    return fontRow_ && fontSmall_ && fontTitle_ && fontGlyph_ && fontCell_;
}

void TrayPanelWindow::SetItems(std::vector<TrayPanelItem> items) {
    items_ = std::move(items);
    if (!visible_) return;
    ApplyLayout();
    InvalidateRect(hwnd_, nullptr, FALSE);
    UpdateWindow(hwnd_);
}

void TrayPanelWindow::SetQuickState(const QuickState& state) {
    const bool layoutChanged = !SameQuickLayout(quick_, state);
    quick_ = state;
    if (!visible_) return;
    if (layoutChanged) ApplyLayout();
    InvalidateRect(hwnd_, nullptr, FALSE);
    UpdateWindow(hwnd_);
}

void TrayPanelWindow::RebuildHiddenBitmaps() {
    for (HBITMAP b : hiddenBmps_) {
        if (b) DeleteObject(b);
    }
    hiddenBmps_.clear();
    hiddenBmps_.reserve(hiddenIcons_.size());
    for (const auto& icon : hiddenIcons_) {
        HBITMAP bmp = nullptr;
        if (icon.w > 0 && icon.h > 0 && icon.pixels.size() >= static_cast<size_t>(icon.w) * icon.h) {
            BITMAPINFO bmi{};
            bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bmi.bmiHeader.biWidth = icon.w;
            bmi.bmiHeader.biHeight = -icon.h;
            bmi.bmiHeader.biPlanes = 1;
            bmi.bmiHeader.biBitCount = 32;
            bmi.bmiHeader.biCompression = BI_RGB;
            void* bits = nullptr;
            HDC screen = GetDC(nullptr);
            bmp = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
            if (screen) ReleaseDC(nullptr, screen);
            if (bmp && bits) {
                // 溢出浮层背景是纯色（浅色/深色主题不同）：以四角平均色当底色做色键抠图，
                // 生成预乘 alpha 的 32bpp 位图供 AlphaBlend 使用，避免在深色面板里出现一块浅色方块。
                const int w = icon.w;
                const int h = icon.h;
                const uint32_t* src = icon.pixels.data();
                const uint32_t corners[4] = {src[0], src[w - 1], src[(h - 1) * w], src[(h - 1) * w + w - 1]};
                int bgR = 0, bgG = 0, bgB = 0;
                for (uint32_t c : corners) {
                    bgB += static_cast<int>(c & 0xFF);
                    bgG += static_cast<int>((c >> 8) & 0xFF);
                    bgR += static_cast<int>((c >> 16) & 0xFF);
                }
                bgR /= 4;
                bgG /= 4;
                bgB /= 4;
                auto* dst = static_cast<uint32_t*>(bits);
                for (int i = 0; i < w * h; ++i) {
                    const uint32_t c = src[i];
                    const int b = static_cast<int>(c & 0xFF);
                    const int g = static_cast<int>((c >> 8) & 0xFF);
                    const int r = static_cast<int>((c >> 16) & 0xFF);
                    const int d = std::max({std::abs(r - bgR), std::abs(g - bgG), std::abs(b - bgB)});
                    const int a = std::clamp((d - 6) * 255 / 28, 0, 255);
                    const uint32_t pb = static_cast<uint32_t>(b * a / 255);
                    const uint32_t pg = static_cast<uint32_t>(g * a / 255);
                    const uint32_t pr = static_cast<uint32_t>(r * a / 255);
                    dst[i] = (static_cast<uint32_t>(a) << 24) | (pr << 16) | (pg << 8) | pb;
                }
            } else if (bmp) {
                DeleteObject(bmp);
                bmp = nullptr;
            }
        }
        hiddenBmps_.push_back(bmp);
    }
}

void TrayPanelWindow::SetHiddenIcons(std::vector<TrayHiddenIcon> icons) {
    hiddenIcons_ = std::move(icons);
    RebuildHiddenBitmaps();
    if (!visible_) return;
    ApplyLayout();
    InvalidateRect(hwnd_, nullptr, FALSE);
    UpdateWindow(hwnd_);
}

void TrayPanelWindow::ApplyLayout() {
    if (!hwnd_) return;
    const int w = Px(kWidth);
    const int padX = Px(kPadX);
    const float tileW = (kWidth - kPadX * 2.0f - kTileGap) * 0.5f;
    showAudio_ = quick_.audioOk;
    showBright_ = quick_.brightnessOk;
    showHidden_ = !hiddenIcons_.empty();

    int y = 0;  // 先以客户区逻辑 y 递推（用 Px 换算保持像素对齐）
    auto ypx = [&](float ly) { return static_cast<int>(lround(ly * scale_)); };
    const float top = kPadY;
    float fy = top;
    wifiRect_ = RECT{padX, ypx(fy), padX + Px(tileW), ypx(fy + kTileH)};
    btRect_ = RECT{padX + Px(tileW) + Px(kTileGap), ypx(fy), w - padX, ypx(fy + kTileH)};
    fy += kTileH + kTileGap;

    if (showAudio_) {
        audioRow_ = RECT{padX, ypx(fy), w - padX, ypx(fy + kSliderH)};
        const int cyRow = (audioRow_.top + audioRow_.bottom) / 2;
        const int btn = Px(36.0f);
        muteRect_ = RECT{audioRow_.left + Px(6.0f), cyRow - btn / 2, audioRow_.left + Px(6.0f) + btn, cyRow + btn / 2};
        audioTrack_ = RECT{audioRow_.left + Px(50.0f), cyRow - Px(2.0f), audioRow_.right - Px(46.0f), cyRow + Px(2.0f)};
        fy += kSliderH + kTileGap;
    } else {
        audioRow_ = muteRect_ = audioTrack_ = RECT{};
    }
    if (showBright_) {
        brightRow_ = RECT{padX, ypx(fy), w - padX, ypx(fy + kSliderH)};
        const int cyRow = (brightRow_.top + brightRow_.bottom) / 2;
        brightTrack_ = RECT{brightRow_.left + Px(50.0f), cyRow - Px(2.0f), brightRow_.right - Px(46.0f), cyRow + Px(2.0f)};
        fy += kSliderH + kTileGap;
    } else {
        brightRow_ = brightTrack_ = RECT{};
    }

    // 网格：剩余托盘按钮（表情、输入法等）单独一排；隐藏托盘图标另起一组排在下面，两组不混排
    iconRects_.clear();
    rowRects_.clear();
    dividerY_ = -1;
    const int hiddenCount = showHidden_ ? static_cast<int>(hiddenIcons_.size()) : 0;
    const int itemCount = static_cast<int>(items_.size());
    if (itemCount > 0 || hiddenCount > 0) {
        const int gridX = padX + Px(8.0f);
        const int cell = Px(kGridCell);
        const int gap = Px(kGridGap);
        auto cellRect = [&](int col, float topLogical) {
            const int left = gridX + col * (cell + gap);
            const int top = ypx(topLogical);
            return RECT{left, top, left + cell, top + cell};
        };
        float gy = fy;
        const int itemRows = (itemCount + kGridCols - 1) / kGridCols;
        const int hiddenRows = (hiddenCount + kGridCols - 1) / kGridCols;
        for (int i = 0; i < itemCount; ++i) {
            rowRects_.push_back(cellRect(i % kGridCols, gy + (i / kGridCols) * (kGridCell + kGridGap)));
        }
        if (itemCount > 0) gy += itemRows * kGridCell + (itemRows - 1) * kGridGap;
        if (itemCount > 0 && hiddenCount > 0) {
            dividerY_ = ypx(gy + kTrayDividerGap * 0.5f);
            gy += kTrayDividerGap;
        }
        for (int i = 0; i < hiddenCount; ++i) {
            iconRects_.push_back(cellRect(i % kGridCols, gy + (i / kGridCols) * (kGridCell + kGridGap)));
        }
        if (hiddenCount > 0) gy += hiddenRows * kGridCell + (hiddenRows - 1) * kGridGap;
        fy = gy;
    }
    fy += kPadY;

    const int h = static_cast<int>(lround(fy * scale_));
    const MonitorInfo mon = MonitorForRect(anchor_);
    const RECT& bounds = mon.bounds;
    const int margin = Px(8.0f);
    int x = (anchor_.left + anchor_.right) / 2 - w / 2;
    int yWin = anchor_.top - Px(10.0f) - h;
    if (x < bounds.left + margin) x = bounds.left + margin;
    if (x + w > bounds.right - margin) x = bounds.right - margin - w;
    if (yWin < bounds.top + margin) yWin = bounds.top + margin;
    panel_ = RECT{x, yWin, x + w, yWin + h};
    SetWindowPos(hwnd_, HWND_TOPMOST, x, yWin, w, h, SWP_NOACTIVATE);
    (void)y;
}

void TrayPanelWindow::ShowAnchored(const RECT& anchor) {
    if (!EnsureWindow()) return;
    anchor_ = anchor;
    const MonitorInfo mon = MonitorForRect(anchor);
    scale_ = UiScaleForDpi(mon.dpiX ? mon.dpiX : 96);
    if (!EnsureFonts(scale_)) return;
    ApplyLayout();
    openedFg_ = GetForegroundWindow();
    if (openedFg_ == hwnd_) openedFg_ = nullptr;
    escWasDown_ = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
    hoveredKind_ = 0;
    hoveredIndex_ = -1;
    tracking_ = false;
    drag_ = 0;
    ShowWindow(hwnd_, SW_SHOW);
    SetWindowPos(hwnd_, HWND_TOPMOST, panel_.left, panel_.top, RectWidth(panel_), RectHeight(panel_), SWP_SHOWWINDOW);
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
    log::Line(L"TrayPanel: show %zu row(s), %zu hidden icon(s) at %ld,%ld %dx%d", items_.size(), hiddenIcons_.size(),
              panel_.left, panel_.top, RectWidth(panel_), RectHeight(panel_));
}

void TrayPanelWindow::Hide() {
    const bool was = visible_;
    visible_ = false;
    drag_ = 0;
    if (hwnd_) {
        if (GetCapture() == hwnd_) ReleaseCapture();
        KillTimer(hwnd_, kPollTimer);
        if (was) ShowWindow(hwnd_, SW_HIDE);
    }
    hoveredKind_ = 0;
    hoveredIndex_ = -1;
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
    for (size_t i = 0; i < rowRects_.size(); ++i) {
        const RECT& r = rowRects_[i];
        if (x >= r.left && x < r.right && y >= r.top && y < r.bottom) return static_cast<int>(i);
    }
    return -1;
}

TrayPanelWindow::Hit TrayPanelWindow::HitTest(int x, int y) const {
    Hit h;
    auto in = [&](const RECT& r) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; };
    if (showAudio_) {
        if (in(muteRect_)) {
            h.kind = Hit::Mute;
            return h;
        }
        RECT trackHit = audioTrack_;
        trackHit.left -= Px(6.0f);
        trackHit.right += Px(6.0f);
        trackHit.top = audioRow_.top;
        trackHit.bottom = audioRow_.bottom;
        if (in(trackHit)) {
            h.kind = Hit::Volume;
            return h;
        }
    }
    if (showBright_) {
        RECT trackHit = brightTrack_;
        trackHit.left -= Px(6.0f);
        trackHit.right += Px(6.0f);
        trackHit.top = brightRow_.top;
        trackHit.bottom = brightRow_.bottom;
        if (in(trackHit)) {
            h.kind = Hit::Bright;
            return h;
        }
    }
    if (in(wifiRect_)) {
        h.kind = Hit::Wifi;
        return h;
    }
    if (in(btRect_)) {
        h.kind = Hit::Bt;
        return h;
    }
    for (size_t i = 0; i < iconRects_.size(); ++i) {
        if (in(iconRects_[i])) {
            h.kind = Hit::Icon;
            h.index = static_cast<int>(i);
            return h;
        }
    }
    const int row = HitRow(x, y);
    if (row >= 0) {
        h.kind = Hit::Row;
        h.index = row;
        return h;
    }
    return h;
}

void TrayPanelWindow::UpdateHover(int x, int y) {
    const Hit h = HitTest(x, y);
    if (static_cast<int>(h.kind) != hoveredKind_ || h.index != hoveredIndex_) {
        hoveredKind_ = static_cast<int>(h.kind);
        hoveredIndex_ = h.index;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void TrayPanelWindow::PollState() {
    if (!visible_ || !hwnd_) return;
    if (drag_ != 0) return;  // 拖动滑杆期间不自动收起
    POINT pt{};
    if (!GetCursorPos(&pt)) return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const int cx = pt.x - panel_.left;
    const int cy = pt.y - panel_.top;
    const bool inside = cx >= 0 && cy >= 0 && cx < rc.right && cy < rc.bottom;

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
        // 兜底：没能抢到前台时，靠「点击外部 / 前台变化」判断
        if (!inside && ((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON)) & 0x8000) != 0) {
            Hide();
            return;
        }
        if (fg && fg != openedFg_ && fg != hwnd_) {
            Hide();
            return;
        }
    }
    if (inside) {
        UpdateHover(cx, cy);
    } else if (hoveredKind_ != 0) {
        hoveredKind_ = 0;
        hoveredIndex_ = -1;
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

void TrayPanelWindow::DrawToggleTile(HDC dc, const RECT& rc, const wchar_t* glyph, const std::wstring& title,
                                     const std::wstring& detail, bool on, bool enabled, bool hot) const {
    COLORREF bg = !enabled ? kColTileDisabled : (on ? (hot ? kColTileOnHot : kColTileOn) : (hot ? kColTileOffHot : kColTileOff));
    FillRound(dc, rc, Px(8.0f), bg);
    const int cy = (rc.top + rc.bottom) / 2;
    RECT gr{rc.left + Px(10.0f), cy - Px(14.0f), rc.left + Px(38.0f), cy + Px(14.0f)};
    HGDIOBJ old = SelectObject(dc, fontGlyph_);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, !enabled ? kColTextDisabled : kColText);
    DrawTextW(dc, glyph, -1, &gr, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
    RECT tr{rc.left + Px(44.0f), rc.top + Px(9.0f), rc.right - Px(6.0f), rc.top + Px(29.0f)};
    SelectObject(dc, fontTitle_);
    DrawTextW(dc, title.c_str(), -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    RECT dr{rc.left + Px(44.0f), rc.top + Px(28.0f), rc.right - Px(6.0f), rc.top + Px(48.0f)};
    SelectObject(dc, fontSmall_);
    SetTextColor(dc, !enabled ? kColTextDisabled : (on ? RGB(216, 228, 255) : kColTextDim));
    DrawTextW(dc, detail.c_str(), -1, &dr, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    SelectObject(dc, old);
}

void TrayPanelWindow::DrawSliderRow(HDC dc, const RECT& rc, const wchar_t* glyph, int percent, bool hotKnob,
                                    bool hotIcon, bool mutedLook) const {
    FillRound(dc, rc, Px(8.0f), kColCard);
    const int cy = (rc.top + rc.bottom) / 2;
    RECT gr{rc.left + Px(6.0f), cy - Px(18.0f), rc.left + Px(42.0f), cy + Px(18.0f)};
    HGDIOBJ old = SelectObject(dc, fontGlyph_);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, mutedLook ? kColWarn : kColText);
    DrawTextW(dc, glyph, -1, &gr, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
    (void)hotIcon;

    // 轨道：白/红分割；与 ApplyLayout 的轨道几何保持一致
    RECT track{rc.left + Px(50.0f), cy - Px(2.0f), rc.right - Px(46.0f), cy + Px(2.0f)};
    percent = std::clamp(percent, 0, 100);
    const int trackW = track.right - track.left;
    const int knobX = track.left + static_cast<int>(lround(trackW * (percent / 100.0)));
    FillRound(dc, track, Px(2.0f), kColTrack);
    if (percent > 0) {
        RECT fill{track.left, track.top, knobX, track.bottom};
        if (fill.right > fill.left) FillRound(dc, fill, Px(2.0f), kColFill);
    }
    const int r = Px(8.0f);
    HBRUSH kb = CreateSolidBrush(hotKnob ? RGB(170, 196, 255) : kColFill);
    HGDIOBJ ob = SelectObject(dc, kb);
    HGDIOBJ op = SelectObject(dc, GetStockObject(NULL_PEN));
    Ellipse(dc, knobX - r, cy - r, knobX + r, cy + r);
    SelectObject(dc, op);
    SelectObject(dc, ob);
    DeleteObject(kb);

    wchar_t buf[16];
    swprintf_s(buf, L"%d", percent);
    RECT vr{rc.right - Px(46.0f), rc.top, rc.right - Px(10.0f), rc.bottom};
    SelectObject(dc, fontSmall_);
    SetTextColor(dc, kColText);
    DrawTextW(dc, buf, -1, &vr, DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX);
    SelectObject(dc, old);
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

    HBRUSH bg = CreateSolidBrush(kColBg);
    // 不加外框线：面板四周留干净边缘（半透明底色 + DWM 圆角即可）
    FillRect(mem, &rc, bg);
    DeleteObject(bg);
    SetBkMode(mem, TRANSPARENT);

    const int hk = hoveredKind_;
    // 顶部两个开关磁贴
    DrawToggleTile(mem, wifiRect_, L"\xE701", L"Wi-Fi", quick_.wifiDetail.empty() ? L"不可用" : quick_.wifiDetail,
                   quick_.wifiOn, quick_.wifiSupported, hk == Hit::Wifi);
    DrawToggleTile(mem, btRect_, L"\xE702", L"蓝牙", quick_.btDetail.empty() ? L"不可用" : quick_.btDetail, quick_.btOn,
                   quick_.btSupported, hk == Hit::Bt);

    if (showAudio_) {
        const int pct = static_cast<int>(lround(std::clamp(quick_.volume, 0.0f, 1.0f) * 100.0f));
        DrawSliderRow(mem, audioRow_, quick_.muted ? L"\xE74F" : L"\xE767", pct, drag_ == 1, hk == Hit::Mute,
                      quick_.muted);
    }
    if (showBright_) {
        const int maxV = std::max(1, quick_.brightnessMax);
        const int pct = static_cast<int>(lround(std::clamp(quick_.brightness, 0, maxV) * 100.0 / maxV));
        DrawSliderRow(mem, brightRow_, L"\xE706", pct, drag_ == 2, false, false);
    }

    if (dividerY_ >= 0) {
        // 托盘按钮一排与隐藏图标网格之间的细分隔线
        HPEN pen = CreatePen(PS_SOLID, 1, kColBorder);
        if (pen) {
            HGDIOBJ op = SelectObject(mem, pen);
            MoveToEx(mem, Px(kPadX), dividerY_, nullptr);
            LineTo(mem, w - Px(kPadX), dividerY_);
            SelectObject(mem, op);
            DeleteObject(pen);
        }
    }

    if (showHidden_) {
        for (size_t i = 0; i < iconRects_.size() && i < hiddenBmps_.size(); ++i) {
            const RECT& cell = iconRects_[i];
            const bool hot = hk == Hit::Icon && hoveredIndex_ == static_cast<int>(i);
            if (hot) {
                FillRound(mem, cell, Px(6.0f), kColHotBg);
                StrokeRound(mem, cell, Px(6.0f), kColHotBorder, 1);
            }
            HBITMAP b = hiddenBmps_[i];
            if (b) {
                const RECT& dst = cell;
                HDC src = CreateCompatibleDC(mem);
                HGDIOBJ ob = SelectObject(src, b);
                const int inset = Px(3.0f);
                const int dw = dst.right - dst.left - inset * 2;
                const int dh = dst.bottom - dst.top - inset * 2;
                BLENDFUNCTION bf{};
                bf.BlendOp = AC_SRC_OVER;
                bf.SourceConstantAlpha = 255;
                bf.AlphaFormat = AC_SRC_ALPHA;
                SetStretchBltMode(mem, HALFTONE);
                SetBrushOrgEx(mem, 0, 0, nullptr);
                AlphaBlend(mem, dst.left + inset, dst.top + inset, dw, dh, src, 0, 0, hiddenIcons_[i].w,
                           hiddenIcons_[i].h, bf);
                SelectObject(src, ob);
                DeleteDC(src);
            }
        }
    }

    // 托盘按钮（表情、输入法等）：单独一排，只画图标不画名字
    for (size_t i = 0; i < items_.size() && i < rowRects_.size(); ++i) {
        const TrayPanelItem& it = items_[i];
        const RECT& cell = rowRects_[i];
        const bool hot = hk == Hit::Row && hoveredIndex_ == static_cast<int>(i);
        if (hot) {
            FillRound(mem, cell, Px(6.0f), kColHotBg);
            StrokeRound(mem, cell, Px(6.0f), kColHotBorder, 1);
        }
        const int box = Px(24.0f);
        const int ix = cell.left + (RectWidth(cell) - box) / 2;
        const int iy = cell.top + (RectHeight(cell) - box) / 2;
        bool drewIcon = false;
        if (it.glyph.empty()) {
            if (HICON hi = IconFor(it.iconSource)) {
                HDC tmp = CreateCompatibleDC(mem);
                HBITMAP tb = tmp ? CreateCompatibleBitmap(mem, box, box) : nullptr;
                if (tmp && tb) {
                    HGDIOBJ old = SelectObject(tmp, tb);
                    HBRUSH back = CreateSolidBrush(hot ? kColHotBg : kColBg);
                    RECT z{0, 0, box, box};
                    FillRect(tmp, &z, back);
                    DeleteObject(back);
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
            HFONT f = isGlyph ? fontCell_ : fontRow_;
            HGDIOBJ old = f ? SelectObject(mem, f) : nullptr;
            SetTextColor(mem, isGlyph ? RGB(238, 240, 246) : RGB(210, 214, 224));
            RECT cr = cell;
            DrawTextW(mem, text.c_str(), -1, &cr, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
            if (old) SelectObject(mem, old);
        }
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
        case WM_ACTIVATE:
            if (LOWORD(wp) == WA_INACTIVE && visible_) Hide();
            return 0;
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) {
                Hide();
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
            const int x = GET_X_LPARAM(lp);
            const int y = GET_Y_LPARAM(lp);
            if (drag_ == 1 && showAudio_) {
                const int tw = std::max(1, RectWidth(audioTrack_));
                const int pct = std::clamp(static_cast<int>(lround((x - audioTrack_.left) * 100.0 / tw)), 0, 100);
                if (pct != lastSliderValue_) {
                    lastSliderValue_ = pct;
                    quick_.volume = pct / 100.0f;
                    if (pct > 0) quick_.muted = false;
                    InvalidateRect(hwnd, nullptr, FALSE);
                    if (slider_) slider_(kCtlVolume, pct);
                }
                return 0;
            }
            if (drag_ == 2 && showBright_) {
                const int tw = std::max(1, RectWidth(brightTrack_));
                int pct = std::clamp(static_cast<int>(lround((x - brightTrack_.left) * 100.0 / tw)), 0, 100);
                if (pct != lastSliderValue_) {
                    lastSliderValue_ = pct;
                    const int maxV = std::max(1, quick_.brightnessMax);
                    quick_.brightness = static_cast<int>(lround(pct * maxV / 100.0));
                    InvalidateRect(hwnd, nullptr, FALSE);
                    if (slider_) slider_(kCtlBrightness, pct);
                }
                return 0;
            }
            UpdateHover(x, y);
            return 0;
        }
        case WM_MOUSELEAVE:
            tracking_ = false;
            if (hoveredKind_ != 0) {
                hoveredKind_ = 0;
                hoveredIndex_ = -1;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_LBUTTONDOWN: {
            const int x = GET_X_LPARAM(lp);
            const int y = GET_Y_LPARAM(lp);
            const Hit h = HitTest(x, y);
            if (h.kind == Hit::Volume && showAudio_) {
                drag_ = 1;
                lastSliderValue_ = -1;
                SetCapture(hwnd);
                const int tw = std::max(1, RectWidth(audioTrack_));
                const int pct = std::clamp(static_cast<int>(lround((x - audioTrack_.left) * 100.0 / tw)), 0, 100);
                lastSliderValue_ = pct;
                quick_.volume = pct / 100.0f;
                if (pct > 0) quick_.muted = false;
                InvalidateRect(hwnd, nullptr, FALSE);
                if (slider_) slider_(kCtlVolume, pct);
                return 0;
            }
            if (h.kind == Hit::Bright && showBright_) {
                drag_ = 2;
                lastSliderValue_ = -1;
                SetCapture(hwnd);
                const int tw = std::max(1, RectWidth(brightTrack_));
                const int pct = std::clamp(static_cast<int>(lround((x - brightTrack_.left) * 100.0 / tw)), 0, 100);
                lastSliderValue_ = pct;
                const int maxV = std::max(1, quick_.brightnessMax);
                quick_.brightness = static_cast<int>(lround(pct * maxV / 100.0));
                InvalidateRect(hwnd, nullptr, FALSE);
                if (slider_) slider_(kCtlBrightness, pct);
                return 0;
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            if (drag_ != 0) {
                drag_ = 0;
                if (GetCapture() == hwnd) ReleaseCapture();
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            const int x = GET_X_LPARAM(lp);
            const int y = GET_Y_LPARAM(lp);
            const Hit h = HitTest(x, y);
            switch (h.kind) {
                case Hit::Wifi:
                    if (quick_.wifiSupported && toggle_) toggle_(kCtlWifi, !quick_.wifiOn);
                    break;
                case Hit::Bt:
                    if (quick_.btSupported && toggle_) toggle_(kCtlBt, !quick_.btOn);
                    break;
                case Hit::Mute:
                    if (quick_.audioOk && toggle_) toggle_(kCtlMute, !quick_.muted);
                    break;
                case Hit::Icon:
                    if (h.index >= 0 && h.index < static_cast<int>(hiddenIcons_.size())) {
                        log::Line(L"TrayPanel: hidden icon '%ls' [%d]", hiddenIcons_[h.index].name.c_str(), h.index);
                        if (hiddenIconActivate_) hiddenIconActivate_(static_cast<size_t>(h.index), hiddenIcons_[h.index].name);
                    }
                    break;
                case Hit::Row:
                    if (h.index >= 0 && h.index < static_cast<int>(items_.size())) {
                        const std::wstring id = items_[static_cast<size_t>(h.index)].id;
                        const std::wstring name = items_[static_cast<size_t>(h.index)].name;
                        log::Line(L"TrayPanel: activate '%ls' (%ls)", name.c_str(), id.c_str());
                        if (activate_) activate_(id);
                    }
                    break;
                default:
                    break;
            }
            return 0;
        }
        case WM_RBUTTONUP: {
            const int x = GET_X_LPARAM(lp);
            const int y = GET_Y_LPARAM(lp);
            const Hit h = HitTest(x, y);
            if (h.kind == Hit::Icon && h.index >= 0 && h.index < static_cast<int>(hiddenIcons_.size())) {
                // 隐藏托盘图标右键：收起面板，在系统溢出浮层里对该图标发右键（弹出应用菜单，如退出）
                log::Line(L"TrayPanel: hidden icon context menu '%ls' [%d]", hiddenIcons_[h.index].name.c_str(),
                          h.index);
                const std::wstring name = hiddenIcons_[h.index].name;
                const size_t index = static_cast<size_t>(h.index);
                Hide();
                if (hiddenIconContext_) hiddenIconContext_(index, name);
                return 0;
            }
            const int idx = HitRow(x, y);
            if (idx >= 0 && idx < static_cast<int>(items_.size())) {
                const std::wstring id = items_[static_cast<size_t>(idx)].id;
                const std::wstring name = items_[static_cast<size_t>(idx)].name;
                log::Line(L"TrayPanel: context menu '%ls' (%ls)", name.c_str(), id.c_str());
                Hide();
                if (contextMenu_) contextMenu_(id);
            }
            return 0;
        }
        case WM_CAPTURECHANGED:
            if (drag_ != 0) {
                drag_ = 0;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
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
