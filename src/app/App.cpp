#include "app/App.h"

#include <windows.h>

#include "platform/log.h"

namespace xs {
namespace {

constexpr wchar_t kWindowClass[] = L"XianerShell.Host";
constexpr wchar_t kMutexName[] = L"Local\\XianerShell.SingleInstance.v1";
constexpr UINT kMsgTray = WM_APP + 1;
constexpr UINT kCmdToggleDock = 1002;
constexpr UINT kCmdExit = 1001;

}  // namespace

App::App(HINSTANCE hinst) : hinst_(hinst) {}

App::~App() = default;

int App::Run(int showCmd) {
    (void)showCmd;

    HANDLE mutex = CreateMutexW(nullptr, TRUE, kMutexName);
    if (!mutex) {
        log::Line(L"CreateMutex failed: %lu", GetLastError());
        return 1;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        log::Line(L"Another instance is running, exiting.");
        CloseHandle(mutex);
        return 0;
    }

    int rc = 0;
    if (!CreateHostWindow()) {
        log::Line(L"CreateHostWindow failed: %lu", GetLastError());
        rc = 1;
    } else {
        EnsureTray();
        dock_ = std::make_unique<DockWindow>(hinst_);
        if (dock_->Create()) {
            dock_->Show();
        } else {
            log::Line(L"Dock window unavailable; continuing with tray only.");
            dock_.reset();
        }
        MSG msg{};
        while (true) {
            const BOOL r = GetMessageW(&msg, nullptr, 0, 0);
            if (r <= 0) {
                rc = static_cast<int>(r);
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    Shutdown();
    CloseHandle(mutex);
    return rc;
}

bool App::CreateHostWindow() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &App::WndProc;
    wc.hInstance = hinst_;
    wc.lpszClassName = kWindowClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    icon_ = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hIcon = icon_;
    if (!RegisterClassExW(&wc)) return false;

    hwnd_ = CreateWindowExW(0, kWindowClass, L"Xianer Shell", WS_OVERLAPPEDWINDOW,
                            0, 0, 0, 0, nullptr, nullptr, hinst_, this);
    if (!hwnd_) return false;

    taskbarCreatedMsg_ = RegisterWindowMessageW(L"TaskbarCreated");
    return true;
}

void App::EnsureTray() {
    if (!tray_) tray_ = std::make_unique<TrayIcon>();
    tray_->Add(hwnd_, kMsgTray, icon_, L"Xianer Shell");
}

void App::ShowTrayMenu() {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    if (dock_) {
        AppendMenuW(menu, MF_STRING, kCmdToggleDock, dock_->visible() ? L"隐藏 Dock" : L"显示 Dock");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    }
    AppendMenuW(menu, MF_STRING, kCmdExit, L"退出 Xianer Shell");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_);
    TrackPopupMenuEx(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | TPM_LEFTALIGN, pt.x, pt.y, hwnd_, nullptr);
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

void App::Shutdown() {
    dock_.reset();
    if (tray_) {
        tray_->Remove();
        tray_.reset();
    }
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (hinst_) UnregisterClassW(kWindowClass, hinst_);
}

LRESULT CALLBACK App::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    App* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<App*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->Dispatch(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT App::Dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == taskbarCreatedMsg_ && taskbarCreatedMsg_ != 0) {
        // explorer 重启后托盘图标会消失，重新挂上
        if (tray_) tray_->Remove();
        EnsureTray();
        return 0;
    }

    switch (msg) {
        case kMsgTray:
            if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) {
                ShowTrayMenu();
            } else if (lp == WM_LBUTTONUP) {
                log::Line(L"Tray left click (settings panel lands in M1).");
            }
            return 0;
        case WM_COMMAND:
            if (LOWORD(wp) == kCmdExit) {
                DestroyWindow(hwnd);
                return 0;
            }
            if (LOWORD(wp) == kCmdToggleDock) {
                if (dock_) dock_->Toggle();
                return 0;
            }
            break;
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_QUERYENDSESSION:
            return TRUE;
        case WM_ENDSESSION:
            if (wp) PostQuitMessage(0);
            return 0;
        case WM_DESTROY:
            if (tray_) tray_->Remove();
            PostQuitMessage(0);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int RunApp(HINSTANCE hinst, int showCmd) {
    log::Init();
    log::Line(L"Xianer Shell %ls starting", APP_VERSION_W);
    App app(hinst);
    return app.Run(showCmd);
}

}  // namespace xs
