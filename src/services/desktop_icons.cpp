#include "services/desktop_icons.h"

#include <commctrl.h>

#include <cstdlib>
#include <iterator>

#include "platform/log.h"

namespace xs {
namespace {

DesktopIcons* g_hookOwner = nullptr;

// 跨进程 LVM_HITTEST：命中测试结构要放在 explorer 进程里，才能判断双击点是否落在图标上。
bool HitTestDesktopItem(HWND listView, POINT screenPt) {
    if (!listView || !IsWindow(listView)) return false;
    POINT client = screenPt;
    if (!ScreenToClient(listView, &client)) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(listView, &pid);
    if (pid == 0) return false;
    HANDLE proc = OpenProcess(PROCESS_VM_OPERATION | PROCESS_VM_READ | PROCESS_VM_WRITE, FALSE, pid);
    if (!proc) return false;
    bool hit = false;
    void* remote = VirtualAllocEx(proc, nullptr, sizeof(LVHITTESTINFO), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (remote) {
        LVHITTESTINFO info{};
        info.pt = client;
        SIZE_T done = 0;
        if (WriteProcessMemory(proc, remote, &info, sizeof(info), &done) && done == sizeof(info)) {
            SendMessageW(listView, LVM_HITTEST, 0, reinterpret_cast<LPARAM>(remote));
            done = 0;
            if (ReadProcessMemory(proc, remote, &info, sizeof(info), &done) && done == sizeof(info)) {
                hit = info.iItem >= 0;
            }
        }
        VirtualFreeEx(proc, remote, 0, MEM_RELEASE);
    }
    CloseHandle(proc);
    return hit;
}

bool IsDesktopClass(HWND hwnd) {
    if (!hwnd) return false;
    wchar_t cls[64]{};
    if (GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls))) == 0) return false;
    return wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0 ||
           wcscmp(cls, L"SHELLDLL_DefView") == 0 || wcscmp(cls, L"SysListView32") == 0;
}

}  // namespace

std::wstring DesktopIconsModeName(DesktopIconsMode mode) {
    switch (mode) {
        case DesktopIconsMode::DoubleClick:
            return L"doubleclick";
        case DesktopIconsMode::Hidden:
            return L"hidden";
        default:
            return L"show";
    }
}

DesktopIconsMode DesktopIconsModeFromName(const std::wstring& name) {
    if (name == L"doubleclick") return DesktopIconsMode::DoubleClick;
    if (name == L"hidden") return DesktopIconsMode::Hidden;
    return DesktopIconsMode::Show;
}

HWND FindDesktopIconList() {
    HWND progman = FindWindowW(L"Progman", nullptr);
    HWND defView = progman ? FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr) : nullptr;
    if (!defView) {
        // 启用了壁纸轮播（WorkerW）时 SHELLDLL_DefView 挂在某个 WorkerW 下
        HWND worker = nullptr;
        while ((worker = FindWindowExW(nullptr, worker, L"WorkerW", nullptr)) != nullptr) {
            defView = FindWindowExW(worker, nullptr, L"SHELLDLL_DefView", nullptr);
            if (defView) break;
        }
    }
    return defView ? FindWindowExW(defView, nullptr, L"SysListView32", nullptr) : nullptr;
}

DesktopIcons::DesktopIcons() = default;

DesktopIcons::~DesktopIcons() { RemoveHook(); }

void DesktopIcons::SetListVisible(bool visible) {
    HWND listView = FindDesktopIconList();
    if (!listView) return;
    ShowWindow(listView, visible ? SW_SHOW : SW_HIDE);
}

bool DesktopIcons::InstallHook() {
    if (hookInstalled_) return true;
    g_hookOwner = this;
    hook_ = SetWindowsHookExW(WH_MOUSE_LL, &DesktopIcons::MouseHookProc, GetModuleHandleW(nullptr), 0);
    if (!hook_) {
        g_hookOwner = nullptr;
        log::Line(L"DesktopIcons: SetWindowsHookEx failed: %lu", GetLastError());
        return false;
    }
    hookInstalled_ = true;
    return true;
}

void DesktopIcons::RemoveHook() {
    if (hook_) {
        UnhookWindowsHookEx(hook_);
        hook_ = nullptr;
    }
    hookInstalled_ = false;
    hasLastDown_ = false;
    if (g_hookOwner == this) g_hookOwner = nullptr;
}

bool DesktopIcons::IsDesktopEmptyPoint(POINT screenPt, HWND* listViewOut) {
    HWND hwnd = WindowFromPoint(screenPt);
    HWND listView = FindDesktopIconList();
    if (listViewOut) *listViewOut = listView;
    if (!hwnd) return false;
    // 点击落在桌面图标列表本身：还要排除点到图标图标（双击图标是打开应用而不是切换隐藏）
    if (listView && (hwnd == listView || IsChild(listView, hwnd))) {
        return !HitTestDesktopItem(listView, screenPt);
    }
    // 图标列表被隐藏后点击会落到桌面容器（Progman / WorkerW / SHELLDLL_DefView）上：也算桌面空白
    return IsDesktopClass(hwnd);
}

LRESULT CALLBACK DesktopIcons::MouseHookProc(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && g_hookOwner && (wp == WM_LBUTTONDOWN || wp == WM_LBUTTONUP || wp == WM_MOUSEMOVE)) {
        g_hookOwner->OnMouseEvent(wp, lp);
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

LRESULT DesktopIcons::OnMouseEvent(WPARAM wp, LPARAM lp) {
    if (wp != WM_LBUTTONDOWN) return 0;
    const auto* ms = reinterpret_cast<const MSLLHOOKSTRUCT*>(lp);
    if (!ms) return 0;
    const ULONGLONG now = GetTickCount64();
    const bool inTime = hasLastDown_ && (now - lastDownTick_) <= static_cast<ULONGLONG>(GetDoubleClickTime());
    const int cx = GetSystemMetrics(SM_CXDOUBLECLK);
    const int cy = GetSystemMetrics(SM_CYDOUBLECLK);
    const bool inPlace = hasLastDown_ && std::abs(ms->pt.x - lastDownPt_.x) <= cx / 2 &&
                         std::abs(ms->pt.y - lastDownPt_.y) <= cy / 2;
    if (inTime && inPlace) {
        hasLastDown_ = false;
        HWND listView = nullptr;
        if (IsDesktopEmptyPoint(ms->pt, &listView)) {
            SetListVisible(hidden_);  // hidden_ = true → 显示；false → 隐藏
            hidden_ = !hidden_;
            log::Line(L"DesktopIcons: double-click toggled -> %ls", hidden_ ? L"hidden" : L"visible");
            if (onToggle_) onToggle_(hidden_);
        }
        return 0;
    }
    lastDownTick_ = now;
    lastDownPt_ = ms->pt;
    hasLastDown_ = true;
    return 0;
}

bool DesktopIcons::SetMode(DesktopIconsMode mode) {
    mode_ = mode;
    if (mode == DesktopIconsMode::Show) {
        RemoveHook();
        hidden_ = false;
        SetListVisible(true);
        log::Line(L"DesktopIcons: mode -> show");
    } else if (mode == DesktopIconsMode::Hidden) {
        RemoveHook();
        hidden_ = true;
        SetListVisible(false);
        log::Line(L"DesktopIcons: mode -> hidden");
    } else {
        // 双击隐藏：进入时先恢复显示，等待用户双击桌面空白处切换
        hidden_ = false;
        SetListVisible(true);
        InstallHook();
        log::Line(L"DesktopIcons: mode -> doubleclick (%ls)", hookInstalled_ ? L"hook ok" : L"hook failed");
    }
    return hidden_;
}

void DesktopIcons::OnExplorerRestarted() {
    // explorer 重启后桌面列表视图重建（默认可见）：按当前模式重新应用
    hidden_ = false;
    if (mode_ == DesktopIconsMode::Hidden) {
        hidden_ = true;
        SetListVisible(false);
    } else if (mode_ == DesktopIconsMode::DoubleClick) {
        if (!hookInstalled_) InstallHook();
        SetListVisible(true);
    }
}

void DesktopIcons::RecoverIfNeeded() {
    if (HWND listView = FindDesktopIconList(); listView && !IsWindowVisible(listView)) {
        ShowWindow(listView, SW_SHOW);
        log::Line(L"DesktopIcons: restored icons left hidden by a previous run");
    }
    hidden_ = false;
}

void DesktopIcons::Shutdown() {
    RemoveHook();
    if (hidden_) {
        SetListVisible(true);
        hidden_ = false;
    }
    mode_ = DesktopIconsMode::Show;
}

}  // namespace xs
