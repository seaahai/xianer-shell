#include "shell/dock_window.h"

#include <cmath>

#include "platform/log.h"

namespace xs {
namespace {

constexpr wchar_t kDockClass[] = L"XianerShell.Dock";
constexpr float kLogicalWidth = 520.0f;
constexpr float kLogicalHeight = 88.0f;
constexpr float kBottomMargin = 24.0f;

}  // namespace

DockWindow::DockWindow(HINSTANCE hinst) : hinst_(hinst) {}

DockWindow::~DockWindow() {
    renderer_.reset();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (hinst_) UnregisterClassW(kDockClass, hinst_);
}

UINT DockWindow::Dpi() const {
    const UINT dpi = hwnd_ ? GetDpiForWindow(hwnd_) : 0;
    return dpi ? dpi : 96;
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
    Layout();
    return true;
}

void DockWindow::Layout() {
    if (!hwnd_ || !renderer_) return;

    const float scale = static_cast<float>(Dpi()) / 96.0f;
    const UINT w = static_cast<UINT>(std::lround(kLogicalWidth * scale));
    const UINT h = static_cast<UINT>(std::lround(kLogicalHeight * scale));
    const int margin = static_cast<int>(std::lround(kBottomMargin * scale));

    RECT wa{};
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0)) {
        wa.left = 0;
        wa.top = 0;
        wa.right = GetSystemMetrics(SM_CXSCREEN);
        wa.bottom = GetSystemMetrics(SM_CYSCREEN);
    }
    const int x = wa.left + ((wa.right - wa.left) - static_cast<int>(w)) / 2;
    const int y = wa.bottom - static_cast<int>(h) - margin;

    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, static_cast<int>(w), static_cast<int>(h), SWP_NOACTIVATE);
    renderer_->Resize(w, h);
}

void DockWindow::Show() {
    if (!hwnd_) return;
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    visible_ = true;
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void DockWindow::Hide() {
    if (!hwnd_) return;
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
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            if (renderer_) renderer_->Render();
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DPICHANGED: {
            const RECT* suggested = reinterpret_cast<const RECT*>(lp);
            if (suggested) {
                const UINT w = static_cast<UINT>(suggested->right - suggested->left);
                const UINT h = static_cast<UINT>(suggested->bottom - suggested->top);
                SetWindowPos(hwnd, nullptr, suggested->left, suggested->top, static_cast<int>(w),
                             static_cast<int>(h), SWP_NOZORDER | SWP_NOACTIVATE);
                if (renderer_) renderer_->Resize(w, h);
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_NCHITTEST:
            // 占位阶段整窗穿透，不挡桌面图标与鼠标；M2 换成按内容区域判定。
            return HTTRANSPARENT;
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_ERASEBKGND:
            return 1;
        case WM_CLOSE:
            return 0;
        default:
            break;
    }
    (void)wp;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace xs
