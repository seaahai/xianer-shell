#include "services/window_focus.h"

#include <dwmapi.h>
#include <shobjidl.h>

#include <cwctype>
#include <string>

namespace xs {
namespace {

bool EndsWithNoCase(const std::wstring& s, const wchar_t* suffix) {
    const size_t n = wcslen(suffix);
    if (s.size() < n) return false;
    return CompareStringOrdinal(s.c_str() + (s.size() - n), static_cast<int>(n), suffix, static_cast<int>(n), TRUE) ==
           CSTR_EQUAL;
}

std::wstring BaseNameOf(const std::wstring& path) {
    const size_t pos = path.find_last_of(L"\\/");
    return pos == std::wstring::npos ? path : path.substr(pos + 1);
}

bool IsCloakedWindow(HWND hwnd) {
    DWORD cloaked = 0;
    return SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0;
}

// 是否是会在任务栏/Alt+Tab 出现的普通顶层窗口（跳过桌面、任务栏、系统外壳窗口与 Xianer 自己的窗口）
bool IsAppWindow(HWND hwnd) {
    if (!hwnd || !IsWindowVisible(hwnd)) return false;
    if (GetWindow(hwnd, GW_OWNER) != nullptr) return false;
    const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((ex & WS_EX_TOOLWINDOW) && !(ex & WS_EX_APPWINDOW)) return false;
    if (GetWindowTextLengthW(hwnd) <= 0) return false;
    if (IsCloakedWindow(hwnd)) return false;
    wchar_t cls[96]{};
    if (GetClassNameW(hwnd, cls, 96) == 0) return false;
    static const wchar_t* kSkip[] = {
        L"Progman", L"WorkerW", L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd", L"Windows.UI.Core.CoreWindow",
        L"ApplicationFrameWindow", L"XianerShell.Dock", L"XianerShell.Host", L"XianerShell.Panel",
        L"XianerShell.Launchpad", L"XianerShell.Mirror",
    };
    for (const wchar_t* s : kSkip) {
        if (_wcsicmp(cls, s) == 0) return false;
    }
    return true;
}

std::wstring ProcessExePath(HWND hwnd) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid || pid == GetCurrentProcessId()) return {};
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return {};
    wchar_t buf[MAX_PATH * 2]{};
    DWORD n = static_cast<DWORD>(std::size(buf));
    std::wstring out;
    if (QueryFullProcessImageNameW(proc, 0, buf, &n)) out.assign(buf, n);
    CloseHandle(proc);
    return out;
}

// 转成用于比较的规范路径（长路径、小写）；失败时退回原串
std::wstring NormalizedPath(const std::wstring& path) {
    std::wstring full = path;
    wchar_t buf[MAX_PATH * 4]{};
    const DWORD n = GetLongPathNameW(path.c_str(), buf, static_cast<DWORD>(std::size(buf)));
    if (n > 0 && n < std::size(buf)) full.assign(buf, n);
    for (auto& ch : full) ch = static_cast<wchar_t>(towlower(ch));
    return full;
}

std::wstring WindowTitle(HWND hwnd) {
    const int len = GetWindowTextLengthW(hwnd);
    if (len <= 0) return {};
    std::wstring title(static_cast<size_t>(len) + 1, L'\0');
    const int n = GetWindowTextW(hwnd, title.data(), len + 1);
    title.resize(n > 0 ? static_cast<size_t>(n) : 0);
    return title;
}

// 目标窗口是否已经是“实际前台”。系统偶尔把前台留给一个 DWM cloaked 的系统幽灵窗口
// （搜索/开始菜单宿主的隐藏窗口，GetForegroundWindow 一直返回它），这时按 Z 序找最上面
// 一个可见、未 cloaked 的普通窗口来判断。
bool IsEffectivelyForeground(HWND target) {
    const HWND fg = GetForegroundWindow();
    if (fg == target) return true;
    if (!fg || !IsCloakedWindow(fg)) return false;
    for (HWND h = GetTopWindow(nullptr); h; h = GetWindow(h, GW_HWNDNEXT)) {
        if (!IsWindowVisible(h) || IsCloakedWindow(h)) continue;
        if (GetWindow(h, GW_OWNER) != nullptr) continue;
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid == GetCurrentProcessId()) continue;  // Dock / 灵动岛 / 面板等自家窗口
        const LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
        if ((ex & WS_EX_TOOLWINDOW) && !(ex & WS_EX_APPWINDOW)) continue;
        if (GetWindowTextLengthW(h) <= 0) continue;
        return h == target;
    }
    return false;
}

// 系统弹层（快速设置 / 任务视图等）在前台时会锁住前台，别的进程切不过去：
// 识别出来先按 Esc 关掉，再继续切换。
bool DismissForegroundShellFlyout() {
    const HWND fg = GetForegroundWindow();
    if (!fg) return false;
    wchar_t cls[96]{};
    if (GetClassNameW(fg, cls, 96) == 0) return false;
    static const wchar_t* kFlyouts[] = {
        L"ControlCenterWindow",     // 快速设置 / 控制中心
        L"MultitaskingViewFrame",   // 任务视图
    };
    bool isFlyout = false;
    for (const wchar_t* s : kFlyouts) {
        if (_wcsicmp(cls, s) == 0) {
            isFlyout = true;
            break;
        }
    }
    if (!isFlyout) return false;
    INPUT in[2]{};
    in[0].type = INPUT_KEYBOARD;
    in[0].ki.wVk = VK_ESCAPE;
    in[1].type = INPUT_KEYBOARD;
    in[1].ki.wVk = VK_ESCAPE;
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
    for (int i = 0; i < 15 && GetForegroundWindow() == fg; ++i) Sleep(20);
    return true;
}

bool SameProcessForeground(HWND target) {
    const HWND now = GetForegroundWindow();
    if (!now) return false;
    DWORD tpid = 0;
    DWORD npid = 0;
    GetWindowThreadProcessId(target, &tpid);
    GetWindowThreadProcessId(now, &npid);
    return tpid != 0 && tpid == npid;
}

// 把目标窗口带到前台：后台进程直接 SetForegroundWindow 会被前台锁拦下，
// 临时附加到当前前台线程（以及目标自身线程）的输入队列绕过；确认前台是否真的换了过去。
bool TrySetForeground(HWND target) {
    if (!IsWindowVisible(target)) ShowWindow(target, SW_SHOW);
    if (IsIconic(target)) {
        ShowWindow(target, SW_RESTORE);
        for (int i = 0; i < 20 && IsIconic(target); ++i) Sleep(10);
    }
    const HWND before = GetForegroundWindow();
    const DWORD fgTid = before ? GetWindowThreadProcessId(before, nullptr) : 0;
    const DWORD targetTid = GetWindowThreadProcessId(target, nullptr);
    const DWORD selfTid = GetCurrentThreadId();
    const bool a1 = (fgTid != 0 && fgTid != selfTid) && AttachThreadInput(selfTid, fgTid, TRUE);
    const bool a2 =
        (targetTid != 0 && targetTid != selfTid && targetTid != fgTid) && AttachThreadInput(selfTid, targetTid, TRUE);
    BringWindowToTop(target);
    SetForegroundWindow(target);
    SwitchToThisWindow(target, TRUE);
    if (a2) AttachThreadInput(selfTid, targetTid, FALSE);
    if (a1) AttachThreadInput(selfTid, fgTid, FALSE);
    for (int i = 0; i < 10; ++i) {
        if (IsEffectivelyForeground(target) || SameProcessForeground(target)) return true;
        Sleep(15);
    }
    return false;
}

// 把目标窗口带到前台：先关闭会锁前台的系统弹层，失败后短暂重试，
// 重试时模拟一次 Alt 键以解除系统的前台锁。
bool BringToForeground(HWND target) {
    if (IsEffectivelyForeground(target)) return true;
    DismissForegroundShellFlyout();
    if (TrySetForeground(target)) return true;
    for (int attempt = 0; attempt < 2; ++attempt) {
        Sleep(80);
        if (IsEffectivelyForeground(target)) return true;
        DismissForegroundShellFlyout();
        if (attempt == 1) {  // 经典做法：模拟一次 Alt 松开，获得设置前台的资格
            INPUT in[2]{};
            in[0].type = INPUT_KEYBOARD;
            in[0].ki.wVk = VK_MENU;
            in[1].type = INPUT_KEYBOARD;
            in[1].ki.wVk = VK_MENU;
            in[1].ki.dwFlags = KEYEVENTF_KEYUP;
            SendInput(2, in, sizeof(INPUT));
            Sleep(30);
        }
        if (TrySetForeground(target)) return true;
    }
    return false;
}

}  // namespace

std::wstring ResolveShortcutTarget(const std::wstring& path) {
    if (path.empty()) return {};
    if (!EndsWithNoCase(path, L".lnk")) return path;
    IShellLinkW* link = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link));
    if (FAILED(hr) || !link) return {};
    std::wstring result;
    IPersistFile* file = nullptr;
    if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&file))) && file) {
        if (SUCCEEDED(file->Load(path.c_str(), STGM_READ))) {
            wchar_t buf[MAX_PATH * 2]{};
            if (SUCCEEDED(link->GetPath(buf, ARRAYSIZE(buf), nullptr, 0)) && buf[0]) result = buf;
        }
        file->Release();
    }
    link->Release();
    return result;
}

std::wstring LaunchExePath(const std::wstring& target) {
    if (target.empty()) return {};
    if (target.rfind(L"shell:", 0) == 0 || target.rfind(L"ms-", 0) == 0) return {};
    std::wstring resolved = ResolveShortcutTarget(target);
    if (resolved.empty()) resolved = target;
    if (!EndsWithNoCase(resolved, L".exe")) return {};
    return resolved;
}

HWND FindTopLevelWindowForExe(const std::wstring& exePath) {
    if (exePath.empty()) return nullptr;
    const std::wstring wantFull = NormalizedPath(exePath);
    const std::wstring wantBase = BaseNameOf(exePath);
    struct Ctx {
        const std::wstring* full = nullptr;
        const std::wstring* base = nullptr;
        HWND fullBest = nullptr;   // 完整路径匹配、非最小化
        HWND fullAny = nullptr;    // 完整路径匹配（含最小化）
        HWND baseBest = nullptr;   // 仅文件名匹配、非最小化
        HWND baseAny = nullptr;    // 仅文件名匹配（含最小化）
    } ctx;
    ctx.full = &wantFull;
    ctx.base = &wantBase;

    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(lp);
            if (!IsAppWindow(h)) return TRUE;
            const std::wstring full = NormalizedPath(ProcessExePath(h));
            if (full.empty()) return TRUE;
            const bool iconic = IsIconic(h) != FALSE;
            if (full == *c->full) {
                if (!iconic && !c->fullBest) c->fullBest = h;
                if (!c->fullAny) c->fullAny = h;
                return TRUE;
            }
            if (_wcsicmp(BaseNameOf(full).c_str(), c->base->c_str()) == 0) {
                if (!iconic && !c->baseBest) c->baseBest = h;
                if (!c->baseAny) c->baseAny = h;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));

    if (ctx.fullBest) return ctx.fullBest;
    if (ctx.fullAny) return ctx.fullAny;
    if (ctx.baseBest) return ctx.baseBest;
    return ctx.baseAny;
}

HWND FindTopLevelWindowByTitle(const std::wstring& title) {
    if (title.empty()) return nullptr;
    struct Ctx {
        const std::wstring* title = nullptr;
        HWND best = nullptr;
        HWND any = nullptr;
    } ctx;
    ctx.title = &title;
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(lp);
            if (!IsAppWindow(h)) return TRUE;
            if (_wcsicmp(WindowTitle(h).c_str(), c->title->c_str()) != 0) return TRUE;
            if (IsIconic(h) == FALSE && !c->best) c->best = h;
            if (!c->any) c->any = h;
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    return ctx.best ? ctx.best : ctx.any;
}

bool SwitchToTopLevelWindow(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return false;
    if (!IsWindowVisible(hwnd)) ShowWindow(hwnd, SW_SHOW);
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
    return BringToForeground(hwnd);
}

bool ActivateTopLevelWindow(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return false;
    // 先判断是否最小化：SW_RESTORE 会让它变成前台窗口，不能再按“点前台就最小化”处理（否则点了没反应）
    if (IsIconic(hwnd)) return SwitchToTopLevelWindow(hwnd);
    if (IsEffectivelyForeground(hwnd)) {
        ShowWindow(hwnd, SW_MINIMIZE);
        return true;
    }
    return SwitchToTopLevelWindow(hwnd);
}

void SendStartMenuKey() {
    INPUT in[2]{};
    in[0].type = INPUT_KEYBOARD;
    in[0].ki.wVk = VK_LWIN;
    in[1].type = INPUT_KEYBOARD;
    in[1].ki.wVk = VK_LWIN;
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
}

}  // namespace xs
